// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The piano roll's Harmony menu (shared by the standalone and the plugin editor): shift the
// selected notes by scale degrees, copy pitch from the reference (ghost) tracks, align timing to
// them and quantize timing across tracks. Every action is a thin UI wrapper over the one product
// implementation, Utils/HarmonyTools/HarmonyCommands, which the Control API's harmony.* methods
// call too. Message thread only.
#pragma once

#include "../../../Utils/HarmonyTools/HarmonyCommands.h"
#include "../../../Utils/KeyShortcutConfig.h"
#include "PianoRollRenderer.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace OpenTune {

/** A short, non-blocking message over the piano roll that fades out by itself (mouse-transparent). */
class HarmonyHintComponent final : public juce::Component, private juce::Timer
{
public:
    HarmonyHintComponent();
    /** Shows text centred near the top of the parent for a few seconds. */
    void show(const juce::String& text);
    const juce::String& getText() const noexcept { return text_; }
    void paint(juce::Graphics& g) override;

private:
    void timerCallback() override;

    juce::String text_;
    int ticksLeft_ = 0;
};

class HarmonyActions
{
public:
    /** A ghost placement the piano roll draws (role Reference or Editable). */
    struct ReferencePlacement
    {
        HarmonyTools::HarmonyPlacedContent content;
        PlacementRole role = PlacementRole::Reference;
        juce::String trackKey;
    };

    /** What the piano roll provides, read at the time of each action. */
    struct Context
    {
        std::function<ContentEditCommands*()> getCommands;
        /** The edited content with its snapshot and placement projection (invalid when none). */
        std::function<HarmonyTools::HarmonyPlacedContent()> getEditedContent;
        /** Selected note indices of the edited content (empty: none selected). */
        std::function<std::vector<int>()> getSelectedNoteIndices;
        /** The ghost placements currently drawn (never the edited content). */
        std::function<std::vector<ReferencePlacement>()> getReferencePlacements;
        /** The scale Pitch snap uses (nullopt = chromatic). */
        std::function<std::optional<ScaleSnapConfig>()> getScale;
        /** Retune/vibrato of the correction rebuild (the knobs). */
        std::function<NoteGeneratorParams()> getCorrectionParams;
        /** The project grid step in timeline seconds for quantize (0 when unknown). */
        std::function<double()> getGridStepSeconds;
        /** A note commit succeeded: install the committed snapshot. */
        std::function<void(const ContentCommitSnapshot&)> applyCommittedNotes;
        /** A time-grid commit succeeded. */
        std::function<void()> timeGridCommitted;
        /** The cross-track selection (selected notes on Editable placements plus the edited
            content's selected notes); empty when no note of another content is selected. When
            set, every tool acts on exactly this selection, across contents, as one undo step. */
        std::function<MultiContentNoteSelection()> getCrossTrackSelection;
        /** A cross-track pitch commit succeeded: install the committed snapshots and re-select the
            notes of `selection` (made from the `before` snapshots). */
        std::function<void(const MultiContentEditResult& result, const MultiContentNoteSelection& selection,
                           const std::map<ContentKey, ContentCommitSnapshot>& before)>
            applyMultiContentResult;
        /** Spoken feedback for screen readers. */
        std::function<void(const juce::String&)> announce;
    };

    /** Shortcut / menu item identities, relative to the menu's first item id. */
    enum class Item : int
    {
        StepUp = 1, StepDown, ThirdUp, ThirdDown, FifthUp, FifthDown, SixthUp, SixthDown, OctaveUp, OctaveDown,
        CopyUnison = 20, CopyThirdAbove, CopyThirdBelow, CopyFifthAbove, CopyFifthBelow, CopySixthAbove,
        CopySixthBelow, CopyOctaveAbove, CopyOctaveBelow, CopyMatchCents,
        Align25 = 40, Align50, Align75, Align100, AlignEnds,
        QuantizeGrid25 = 50, QuantizeGrid50, QuantizeGrid75, QuantizeGrid100,
        QuantizeReference25 = 60, QuantizeReference50, QuantizeReference75, QuantizeReference100,
        ReferenceAll = 70,
        ReferenceTrackBase = 71,   // + index into the reference tracks listed when the menu was built
        Last = 120
    };

    HarmonyActions(Context context, juce::Component& host);
    ~HarmonyActions();

    /** Adds the "Harmony" submenu. Item ids are firstItemId + Item values (reserve 128 ids). */
    void addHarmonySubmenu(juce::PopupMenu& menu, int firstItemId, const KeyShortcutConfig::KeyShortcutSettings* shortcuts = nullptr);
    /** The Harmony menu itself (the submenu's content). */
    juce::PopupMenu buildMenu(int firstItemId, const KeyShortcutConfig::KeyShortcutSettings* shortcuts = nullptr);
    /** Runs a menu item; false when itemId is not one of this menu's. */
    bool performMenuItem(int itemId, int firstItemId);

    /** "Shift up/down": by scale steps (and octaves) in the content's scale. */
    void shiftByScaleSteps(HarmonyTools::ScaleStepShift shift);
    void copyPitchFromReference(HarmonyTools::ScaleStepShift shift);
    void alignTimingToReference(double strength);
    void quantizeTiming(bool toReferenceStarts, double strength);

    bool matchExactCents() const noexcept { return matchExactCents_; }
    bool alignNoteEnds() const noexcept { return alignEnds_; }
    /** The chosen reference track (empty = every visible ghost track). */
    const juce::String& referenceTrackKey() const noexcept { return referenceTrackKey_; }

    /** The last hint shown (tests and accessibility). */
    juce::String lastHint() const;

private:
    /** The contents of a cross-track selection, read once. */
    struct CrossTrack
    {
        MultiContentNoteSelection selection;
        std::vector<HarmonyTools::HarmonyPitchTarget> targets; // selection key order
        std::map<ContentKey, ContentCommitSnapshot> before;
        bool stale = false; // a selected content changed or lost its placement since it was selected
    };
    /** nullopt when there is no cross-track selection (the single-content path applies). */
    std::optional<CrossTrack> crossTrack(const HarmonyTools::HarmonyPlacedContent& edited,
                                         const std::vector<ReferencePlacement>& ghosts) const;
    ScaleSnapConfig scaleFor(ContentKey key, const EditableContentSnapshot& snapshot, ContentKey editedKey) const;
    /** chosenReferences() without the contents of the cross-track selection. */
    std::vector<HarmonyTools::HarmonyPlacedContent> referencesOutside(const std::vector<ReferencePlacement>& ghosts,
                                                                      const CrossTrack& crossTrack) const;
    void alignCrossTrack(ContentEditCommands& commands, const CrossTrack& crossTrack,
                         const std::vector<HarmonyTools::HarmonyPlacedContent>& references, double strength,
                         const HarmonyTools::HarmonyTimingCommandOptions& options);
    void finishCrossTrackPitch(const HarmonyTools::HarmonyMultiPitchCommandResult& result, const CrossTrack& crossTrack,
                               bool copy);
    std::vector<HarmonyTools::HarmonyPlacedContent> chosenReferences(const std::vector<ReferencePlacement>& ghosts) const;
    std::optional<std::vector<std::size_t>> selection() const;
    void hint(const juce::String& text);
    juce::String pitchOutcome(const HarmonyTools::HarmonyPitchCommandResult& result, bool copy) const;

    Context context_;
    juce::Component& host_;
    std::unique_ptr<HarmonyHintComponent> hint_;
    bool matchExactCents_ = false;
    bool alignEnds_ = false;
    juce::String referenceTrackKey_;
    /** The reference tracks listed when the menu was last built (ReferenceTrackBase + index). */
    std::vector<juce::String> menuReferenceTracks_;
};

} // namespace OpenTune
