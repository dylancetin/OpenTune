// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

/**
 * Multi-content note editing (Melodyne-style editing across tracks).
 *
 * A plain C++ service with no UI types. It runs a fixed set of note operations
 * over a selection that spans several contents (several clips, tracks or ARA
 * modifications) and commits them as ONE undo step through the product command
 * ContentEditCommands::commitMultiContentUndoable().
 *
 * Rules
 * - Planning reuses the existing single-content planners, per key, so a one-key
 *   operation plans exactly what the single-content path plans:
 *     transpose / pitch offset / drift / pitch targets  ContentEditCommands::planNoteValueEdit()
 *                                                       + noteFrameRanges() + planNoteCorrectionInRanges()
 *                                                       (the piano-roll value gesture and content.editNotes)
 *     retune speed / vibrato depth / vibrato rate       planSelectedNoteParameterEdit()
 *     delete                                            planSelectedNoteDelete()
 *     snap to scale                                     ContentEditCommands::planAutoSnap() with targets
 * - No stable note IDs: a selection addresses notes as (ContentKey, indices) valid
 *   for one notesRevision. Every operation checks the revision of every key; any
 *   mismatch fails the whole operation with StaleRevision and nothing is committed.
 *   The commit re-checks the revisions, so the operation is all or nothing.
 * - A content reachable from two tracks (shared duplicate) is ONE key: the
 *   selection unions indices per key, so it is edited once.
 * - Results carry, per committed key, the indices of the affected notes in the
 *   committed snapshot, so the UI can re-select after its own commit.
 *
 * Threading: message thread only (it reads snapshots and commits through the
 * content owner). Previews are pure: they read snapshots and never commit.
 */

#include "AudioEditingScheme.h"
#include "Note.h"
#include "NoteGeneratorTypes.h"
#include "Content/ContentEditCommands.h"
#include "Content/ContentKey.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace OpenTune {

struct EditableContentSnapshot;

// ---- Selection ----------------------------------------------------------------------------------------

/** Note selection across contents: per key, sorted unique note indices valid at
    expectedNotesRevision, plus a primary key (the content single-content tools use). */
class MultiContentNoteSelection
{
public:
    struct Entry {
        uint64_t expectedNotesRevision = 0;
        std::vector<int> noteIndices; // sorted, unique, non-negative
    };

    /** Unions indices into key's entry (negative indices are dropped). An entry with a
        different revision is replaced: its indices belong to an older note list. */
    void add(ContentKey key, uint64_t expectedNotesRevision, const std::vector<int>& noteIndices);
    /** Adds the note when absent, removes it when present (Ctrl-click). */
    void toggle(ContentKey key, uint64_t expectedNotesRevision, int noteIndex);
    void remove(ContentKey key);
    void clear();
    /** Drops key's entry when its revision differs from currentNotesRevision. Returns true when dropped. */
    bool dropIfStale(ContentKey key, uint64_t currentNotesRevision);

    /** The primary key; when unset or not selected, the first selected key (invalid when empty). */
    ContentKey primaryKey() const;
    void setPrimaryKey(ContentKey key) { primaryKey_ = key; }

    bool empty() const noexcept { return entries_.empty(); }
    std::size_t keyCount() const noexcept { return entries_.size(); }
    std::size_t noteCount() const noexcept;
    bool spansMultipleContents() const noexcept { return entries_.size() > 1; }
    bool contains(ContentKey key, int noteIndex) const;
    const Entry* find(ContentKey key) const;
    const std::map<ContentKey, Entry>& entries() const noexcept { return entries_; }

private:
    std::map<ContentKey, Entry> entries_;
    ContentKey primaryKey_;
};

// ---- Operations -------------------------------------------------------------------------------------

enum class MultiContentEditStatus {
    Applied,          // committed as one undo entry
    Ready,            // plan only: ready to commit
    NoChange,         // nothing to change (also: all selected notes already have the value)
    NoTarget,         // empty selection
    StaleRevision,    // failedKey's notesRevision differs from the selection's
    InvalidSelection, // failedKey: an index outside its notes, or conflicting targets
    MissingContent,   // failedKey cannot be read
    Unsupported,      // failedKey cannot take this operation (e.g. no pitch curve, no key to snap to)
    CommitFailed      // planning or the commit failed on failedKey; nothing changed
};

/** One operation over a MultiContentNoteSelection. Build it with the factories. */
struct MultiContentNoteOp {
    enum class Kind {
        ShiftCents,     // value: cents, added to every note's pitch offset (drag, arrow keys)
        SetPitchOffset, // value: semitones, the note's new pitch offset
        Delete,
        SetParameter,   // parameter + value, as the parameter knobs (planSelectedNoteParameterEdit)
        SetDrift,       // value: pitch drift scale
        SnapToScale     // scale, or each content's own detected key when unset
    };
    Kind kind = Kind::ShiftCents;
    double value = 0.0;
    AudioEditingScheme::ParameterId parameter = AudioEditingScheme::ParameterId::RetuneSpeed;
    std::optional<ScaleSnapConfig> scale;

    static MultiContentNoteOp shiftCents(double cents) { return {Kind::ShiftCents, cents, {}, {}}; }
    static MultiContentNoteOp shiftSemitones(double semitones) { return shiftCents(semitones * 100.0); }
    static MultiContentNoteOp setPitchOffset(double semitones) { return {Kind::SetPitchOffset, semitones, {}, {}}; }
    static MultiContentNoteOp deleteNotes() { return {Kind::Delete, 0.0, {}, {}}; }
    static MultiContentNoteOp setParameter(AudioEditingScheme::ParameterId id, float value)
    {
        return {Kind::SetParameter, static_cast<double>(value), id, {}};
    }
    static MultiContentNoteOp setDrift(double driftScale) { return {Kind::SetDrift, driftScale, {}, {}}; }
    static MultiContentNoteOp snapToScale(std::optional<ScaleSnapConfig> scale = std::nullopt)
    {
        return {Kind::SnapToScale, 0.0, {}, scale};
    }
};

/** Generic per-note pitch target (harmony tools: "a third above the lead", ...). */
struct MultiContentPitchTarget {
    enum class Kind {
        TargetMidi,    // value: absolute MIDI pitch; sets the note's pitch and clears its offset
        ShiftCents,    // value: cents added to the note's pitch offset
        SetPitchOffset // value: the note's new pitch offset in semitones
    };
    ContentKey key;
    int noteIndex = -1;
    uint64_t expectedNotesRevision = 0;
    Kind kind = Kind::TargetMidi;
    double value = 0.0;
};

/** One key's part of a plan. */
struct MultiContentKeyPlan {
    ContentKey key;
    uint64_t expectedNotesRevision = 0;
    ContentCommitSnapshot before;
    bool changed = false;
    std::vector<Note> afterNotes;     // the whole note list after the edit
    std::vector<int> affectedIndices; // indices into afterNotes of the edited notes (empty for delete)
    ContentMultiCommitEntry commit;   // filled when the plan was made with curves
};

struct MultiContentEditPlan {
    MultiContentEditStatus status = MultiContentEditStatus::NoTarget;
    ContentKey failedKey;
    bool curvesPlanned = false;          // false: notes-only (preview) plan, cannot be committed
    std::vector<MultiContentKeyPlan> keys; // every selected key, in key order

    bool ready() const noexcept { return status == MultiContentEditStatus::Ready; }
};

struct MultiContentEditResult {
    struct Key {
        ContentKey key;
        ContentCommitSnapshot snapshot; // committed snapshot
        std::vector<int> noteIndices;   // affected notes in snapshot->notes (re-select these)
    };
    MultiContentEditStatus status = MultiContentEditStatus::NoTarget;
    ContentKey failedKey;
    std::uint64_t undoEntryId = 0; // the single UndoManager entry
    std::vector<Key> keys;         // committed (changed) keys, in key order

    bool applied() const noexcept { return status == MultiContentEditStatus::Applied; }
};

/** Drag preview: per key the notes after the edit; curves are not rebuilt (baked on commit). */
struct MultiContentPreview {
    struct Key {
        ContentKey key;
        ContentCommitSnapshot base; // the snapshot the preview was made from
        std::vector<Note> notes;    // the whole note list after the edit
        std::vector<int> noteIndices;
        bool changed = false;
    };
    MultiContentEditStatus status = MultiContentEditStatus::NoTarget;
    ContentKey failedKey;
    std::vector<Key> keys;

    const Key* find(ContentKey key) const;
    /** A snapshot equal to base with the preview notes (one copy; call when drawing needs a snapshot). */
    static std::shared_ptr<const EditableContentSnapshot> makeSnapshot(const Key& key);
};

// ---- Queries ----------------------------------------------------------------------------------------

/** A value shared by every selected note, or "mixed". */
struct MultiContentMixedValue {
    std::optional<float> value; // set when every note has the same value
    bool mixed = false;

    bool hasValue() const noexcept { return value.has_value() && !mixed; }
    void accumulate(float next) noexcept;
};

/** Stored note fields aggregated over a selection (the single-note readouts, extended). */
struct MultiContentParameterSummary {
    std::size_t contentCount = 0;
    std::size_t noteCount = 0;
    MultiContentMixedValue retuneSpeed;     // stored Note::retuneSpeed (0..1; < 0 follows the default)
    MultiContentMixedValue vibratoDepth;
    MultiContentMixedValue vibratoRate;
    MultiContentMixedValue pitchDriftScale;
    MultiContentMixedValue pitchOffset;     // semitones
};

/** Which operations a selection can take. Single-content tools (draw, hand-draw F0,
    line anchors, eraser, scissors, EQ, time tool, resize) are never multi-content. */
struct MultiContentCapabilities {
    MultiContentEditStatus status = MultiContentEditStatus::NoTarget; // Ready when the selection is usable
    ContentKey failedKey;
    bool spansMultipleContents = false;
    bool transpose = false;     // ShiftCents, SetPitchOffset, SetDrift, pitch targets
    bool deleteNotes = false;
    bool setParameters = false; // SetParameter
    bool snapToScale = false;   // SnapToScale with an explicit scale
    bool snapToOwnKey = false;  // SnapToScale without a scale (every content has a detected key)
};

// ---- Service ----------------------------------------------------------------------------------------

class MultiContentNoteEdit
{
public:
    explicit MultiContentNoteEdit(ContentEditCommands& commands) noexcept : commands_(commands) {}

    /** Plans op for every selected key (curves included). params are the correction
        defaults for notes whose stored parameters follow the default (< 0). */
    MultiContentEditPlan plan(const MultiContentNoteSelection& selection,
                              const MultiContentNoteOp& op,
                              const NoteGeneratorParams& params) const;
    MultiContentEditPlan planPitchTargets(const std::vector<MultiContentPitchTarget>& targets,
                                          const NoteGeneratorParams& params) const;

    /** Notes-only preview of op; nothing is committed and no curve is rebuilt.
        SnapToScale previews through planAutoSnap() and is not cheap. */
    MultiContentPreview preview(const MultiContentNoteSelection& selection, const MultiContentNoteOp& op) const;
    MultiContentPreview previewPitchTargets(const std::vector<MultiContentPitchTarget>& targets) const;

    /** Commits a Ready plan as one undo entry. */
    MultiContentEditResult commit(const MultiContentEditPlan& plan, const juce::String& description);

    /** plan() + commit(). */
    MultiContentEditResult apply(const MultiContentNoteSelection& selection,
                                 const MultiContentNoteOp& op,
                                 const NoteGeneratorParams& params,
                                 const juce::String& description);
    MultiContentEditResult applyPitchTargets(const std::vector<MultiContentPitchTarget>& targets,
                                             const NoteGeneratorParams& params,
                                             const juce::String& description);

    MultiContentParameterSummary summarizeParameters(const MultiContentNoteSelection& selection) const;
    MultiContentCapabilities capabilities(const MultiContentNoteSelection& selection) const;

    /** Indices in committedNotes of the notes plannedNotes[plannedIndices] (matched by start and end time). */
    static std::vector<int> reselect(const std::vector<Note>& committedNotes,
                                     const std::vector<Note>& plannedNotes,
                                     const std::vector<int>& plannedIndices);

private:
    MultiContentEditPlan planImpl(const MultiContentNoteSelection& selection,
                                  const MultiContentNoteOp& op,
                                  const NoteGeneratorParams& params,
                                  bool withCurves) const;
    MultiContentEditPlan planPitchTargetsImpl(const std::vector<MultiContentPitchTarget>& targets,
                                              const NoteGeneratorParams& params,
                                              bool withCurves) const;

    ContentEditCommands& commands_;
};

} // namespace OpenTune
