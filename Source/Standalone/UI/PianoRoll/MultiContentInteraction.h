// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

/**
 * Multi-content (cross-track) note selection and editing in the piano roll.
 *
 * A separate path next to the single-content PianoRollToolHandler: it takes over
 * only when it must, so with no Editable placements the piano roll behaves exactly
 * as before.
 *
 * Selection model
 * - The primary key is the edited content (PianoRollComponent::editedContentKey_).
 *   Its selected notes stay in InteractionState::noteSelection, the source of truth
 *   every single-content tool reads.
 * - This class holds the selection of the OTHER keys: notes on Editable placements
 *   (one entry per ContentKey, so content shared by two tracks is one key).
 * - "Multi-content mode" = at least one other key has selected notes. The full
 *   selection handed to MultiContentNoteEdit is the other keys plus the primary key
 *   (at the revision of the piano roll's cached notes).
 * - An entry is dropped when its key's notesRevision changes from outside (undo,
 *   another editor, the Control API), when its placement stops being Editable, or
 *   when its key becomes the primary key. After our own commits the affected notes
 *   are re-selected with the committed indices.
 *
 * What spans keys (each one undo step through MultiContentNoteEdit, wrapped in a
 * ContentEditBatchScope): vertical drag of selected notes (Select tool, OpenDyne
 * Pitch tool; same snapping and Alt bypass as the single-content drag), Up/Down
 * transposition (and the accessibility variants Ctrl/Ctrl+Shift/Alt+Up/Down and R),
 * Delete, AUTO/SNAP (snap the selected notes to the scale), and the parameter knobs.
 * Select All selects on the active and every Editable placement; Escape or a click
 * on empty space clears.
 *
 * Every other action is single-content: it first narrows the selection to the
 * primary key (drops the other keys, so what stays highlighted is what it edits)
 * and then runs unchanged. That covers the draw, hand-draw, line-anchor, eraser,
 * scissors, EQ, time, volume, modulation and drift tools, note resizing, keyboard
 * navigation/split/merge/resize, copy/cut/paste/duplicate and Note Split.
 *
 * Threading: message thread only.
 */

#include "Content/ContentKey.h"
#include "Utils/MultiContentNoteEdit.h"
#include "Utils/AudioEditingScheme.h"
#include "NotePitchStep.h"
#include "PianoRollRenderer.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace OpenTune {

class PianoRollComponent;

class MultiContentInteraction
{
public:
    explicit MultiContentInteraction(PianoRollComponent& owner);

    /** Selection of the non-primary keys (empty when not in multi-content mode). */
    const MultiContentNoteSelection& otherKeys() const noexcept { return others_; }
    /** True when notes of at least one non-primary key are selected. */
    bool active() const noexcept { return !others_.empty(); }
    /** The whole selection: the other keys plus the primary key's selected notes. */
    MultiContentNoteSelection fullSelection() const;

    /** Drops stale entries (revision changed, placement no longer Editable, key became
        primary). Returns true when something was dropped. Never runs during a drag. */
    bool validate();
    /** Drops every other key (narrow to the primary key), notifying the parameter target. */
    void narrowToPrimary();
    /** Drops every other key without notifications (content/placement resets). */
    void reset();
    /** The placements changed (a track was hidden, un-flagged Editable or deleted): a drag over
        a content that is no longer Editable is cancelled (it would edit a content the user can no
        longer see as editable), then stale keys are dropped. */
    void placementsChanged();

    // ── Mouse (the component calls these around its tool handler) ──
    /** Before the tool handler. True: the press belongs to this class (no tool). */
    bool mouseDown(const juce::MouseEvent& e);
    /** After the tool handler's mouseDown (marquee arming, resize narrowing). */
    void afterToolMouseDown(const juce::MouseEvent& e);
    /** True when the drag belongs to this class. */
    bool mouseDrag(const juce::MouseEvent& e);
    /** After the tool handler's mouseDrag (live marquee on the Editable placements). */
    void afterToolMouseDrag(const juce::MouseEvent& e);
    /** True when the release belongs to this class. */
    bool mouseUp(const juce::MouseEvent& e);
    /** Before the tool handler's mouseUp of a press it owns (final marquee, empty click). */
    void beforeToolMouseUp(const juce::MouseEvent& e);
    /** Double-click on an Editable note: activate its track. True when consumed. */
    bool mouseDoubleClick(const juce::MouseEvent& e);
    /** Cursor feedback over Editable notes. True when the cursor was set. */
    bool mouseMove(const juce::MouseEvent& e);
    /** Cancels a drag in progress (tool change, focus loss). */
    void cancelDrag();
    bool isDragging() const noexcept { return drag_.has_value(); }

    // ── Keyboard ──
    /** Before the component's own shortcut handling. True when consumed. */
    bool keyPressed(const juce::KeyPress& key);

    // ── Operations over the whole selection ──
    MultiContentEditResult deleteSelected();
    MultiContentEditResult transposeByKeyboard(const NotePitchStep::KeyStep& step);
    MultiContentEditResult snapToScale();
    AudioEditingScheme::ParameterEditResult editParameter(AudioEditingScheme::ParameterId id, float value);
    /** Parameter readout for the panel: values of the first note, flags when they differ. */
    struct ParameterReadout {
        float retuneSpeedPercent = 0.0f;
        float vibratoDepth = 0.0f;
        float vibratoRate = 0.0f;
        bool retuneSpeedMixed = false;
        bool vibratoDepthMixed = false;
        bool vibratoRateMixed = false;
        std::size_t noteCount = 0;
        std::size_t contentCount = 0;
    };
    std::optional<ParameterReadout> parameterReadout() const;
    MultiContentCapabilities capabilities() const;
    /** Adopts a multi-content commit made elsewhere (the Harmony menu): installs the committed
        snapshots and re-selects the notes of `selection` (made from the `before` snapshots). */
    void adoptCommittedResult(const MultiContentEditResult& result, const MultiContentNoteSelection& selection,
                              const std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>>& before)
    {
        if (result.applied())
            adoptResult(result, &selection, before);
    }

    // ── Drawing ──
    /** Notes-only drag preview of key, or nullptr. */
    std::shared_ptr<const EditableContentSnapshot> previewSnapshotFor(ContentKey key) const;
    /** Selected-note highlights of the other keys, one pass per Editable placement.
        shared: the render items of this paint pass when built (nullptr: built here). */
    void drawSelectionHighlights(juce::Graphics& g, const PianoRollRenderer::ContentRenderItems* shared);

    // ── Hit testing ──
    struct NoteHit {
        const TimelineContentPlacement* placement = nullptr;
        ContentKey key;
        int noteIndex = -1;
        uint64_t notesRevision = 0;
        bool valid() const noexcept { return placement != nullptr && noteIndex >= 0; }
    };
    /** The topmost note of an Editable (non-primary) placement under position. */
    NoteHit hitTestEditableNote(juce::Point<int> position) const;
    /** Notes of every Editable placement inside the marquee rectangle (component coordinates). */
    MultiContentNoteSelection editableNotesInRect(juce::Rectangle<int> area) const;
    /** Selects every note of every Editable placement (Select All). */
    void selectAllEditable();

private:
    struct Drag {
        juce::Point<int> start;
        ContentKey anchorKey;
        int anchorIndex = -1;
        MultiContentNoteSelection selection;
        std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>> base;
        std::vector<MultiContentPitchTarget> lastTargets;
        bool moved = false;
        float lastAuditionHz = 0.0f;
    };

    bool toolSupportsMultiContent() const noexcept;
    bool pressInNoteArea(const juce::MouseEvent& e) const noexcept;
    int primaryNoteIndexAt(juce::Point<int> position) const;
    std::vector<const TimelineContentPlacement*> editablePlacements() const;

    void beginDrag(ContentKey key, int noteIndex, const juce::MouseEvent& e);
    std::vector<MultiContentPitchTarget> dragTargets(const juce::MouseEvent& e) const;
    void updateDragPreview(const std::vector<MultiContentPitchTarget>& targets);
    void clearPreview();
    void finishDrag(const juce::MouseEvent& e);

    /** Adopts a result: primary cache sync, re-selection, redraw, notifications.
        keep: the selection before the edit (re-selected by note time in each committed
        key, before = the snapshots it was made from); nullptr deselects (delete). */
    void adoptResult(const MultiContentEditResult& result, const MultiContentNoteSelection* keep,
                     const std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>>& before);
    std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>> snapshotsOf(
        const MultiContentNoteSelection& selection) const;
    void afterFailedEdit();
    void selectionWillChange();
    void selectionDidChange();
    void announce(const juce::String& text);
    juce::String describeResult(const MultiContentEditResult& result, const char* action) const;

    PianoRollComponent& owner_;
    MultiContentNoteSelection others_;
    std::optional<Drag> drag_;
    std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>> preview_;
    // Marquee armed by an empty-space press of the Select/Pitch tool.
    bool marqueeArmed_ = false;
    juce::Point<int> marqueeOrigin_;
    // Press consumed by this class (selection click or drag): drag/up skip the tool.
    bool ownsPress_ = false;
};

} // namespace OpenTune
