// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Harmony tool commands: the one implementation behind the piano roll's Harmony menu
// (Standalone/UI/PianoRoll/HarmonyActions) and the Control API's harmony.* methods
// (Control/Ops/HarmonyOps). Each command reads nothing itself: the caller passes the snapshots it
// read once (message thread) and the placement projections it draws. Each command plans with the
// pure planners of this folder (HarmonyPlans.h, TimingAlign.h) and commits through the product's
// ContentEditCommands as ONE undo step:
//
//   - pitch tools (scale-degree shift, copy pitch): per-note ContentNoteValueEdit::ShiftCents ->
//     planNoteValueEdit -> planNoteCorrectionInRanges over the changed notes' frame bodies ->
//     commitNotesAndSegmentsUndoableInRanges (the same commit a pitch drag or content.editNotes
//     shiftCents makes);
//   - align timing: one TimeGrid edit -> commitTimeGridEdit (the time tool's commit);
//   - quantize timing across contents: one TimeGrid edit per content ->
//     commitTimeGridEditsUndoable (all or nothing, one undo entry).
//
// Cross-track selections (several contents selected at once, MultiContentNoteSelection) use the
// *AcrossContents forms: the pitch tools plan per content exactly as above and commit every
// content's ShiftCents through MultiContentNoteEdit::applyPitchTargets (one undo step); align
// timing commits one TimeGrid edit per content through commitTimeGridEditsUndoable.
//
// dryRun plans the same edit and commits nothing. Message thread only.
#pragma once

#include "HarmonyPlans.h"
#include "TimingAlign.h"
#include "../MultiContentNoteEdit.h"
#include "../../Content/ContentEditCommands.h"
#include "../../Content/EditableContentSnapshot.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace OpenTune {
class TimeGridEditAction;
}

namespace OpenTune::HarmonyTools {

/** One content placed on the timeline: its key, the snapshot the caller read once and the
    placement projection the piano roll draws it with (TimelineContentPlacement::projection). */
struct HarmonyPlacedContent
{
    ContentKey key;
    std::shared_ptr<const EditableContentSnapshot> snapshot;
    ContentTimelineProjection projection;

    bool isValid() const noexcept
    {
        return key.isValid() && snapshot != nullptr && projection.isValid();
    }
};

/** The projection of a standalone placement, exactly as the piano roll builds it
    (makePianoRollProjection in Standalone/PluginEditor.cpp): the window starts at
    tauForward(clipIn) of the content's grid. */
ContentTimelineProjection standalonePlacementProjection(double timelineStartSeconds,
                                                        double durationSeconds,
                                                        double clipInSeconds,
                                                        const EditableContentSnapshot& snapshot) noexcept;

/** The source point that pins a placement in time (TimeGridBoundaryOptions::anchorSourceSeconds):
    tauInverse(projection.contentStartSeconds), i.e. clipIn for a standalone placement and 0 for a
    Capture segment. */
double placementAnchorSourceSeconds(const HarmonyPlacedContent& content) noexcept;

/** The note positions (indices into snapshot notes) a command works on: the selection, or every
    note when there is no selection (nullopt or empty), as AUTO / Pitch snap treat "nothing
    selected". Out-of-range indices are kept (the planners report them as skipped). */
std::vector<std::size_t> resolveHarmonySelection(const std::vector<Note>& notes,
                                                 const std::optional<std::vector<std::size_t>>& selection);

/** Every note of the references on the timeline (TimelineNote::contentIndex = position in
    `references`). Invalid entries contribute no notes. */
std::vector<TimelineNote> collectReferenceNotes(const std::vector<HarmonyPlacedContent>& references);

enum class HarmonyCommandStatus : std::uint8_t
{
    Committed,       // one undo step was pushed (dryRun: would be)
    NoChange,        // the plan changes nothing (every shift 0 / every note skipped / no boundary moved)
    NoNotes,         // the content has no notes to work on
    NoReference,     // the tool needs reference notes and none were given
    Unavailable,     // isHarmonyToolAvailable() is false for the content's domain
    InvalidContent,  // invalid key, missing snapshot, or invalid projection
    StaleContent,    // a content changed after it was read (multi-content commit refused)
    CommitFailed     // the content owner refused the commit
};

/** Stable lower-camel name of a status (wire and logs). */
const char* harmonyCommandStatusName(HarmonyCommandStatus status) noexcept;

/** The undo description of a tool, shared by the piano roll and the Control API (LOC_RAW, in the
    language of the window, read on the message thread at the time of the edit). */
juce::String harmonyToolDescription(HarmonyTool tool);

// ---------------------------------------------------------------------------------------------
// Pitch tools
// ---------------------------------------------------------------------------------------------

struct HarmonyPitchCommandOptions
{
    /** Retune/vibrato used to rebuild the correction of the changed notes (UI: the knobs;
        Control API: productNoteGenerationDefaults), as for a pitch drag. */
    NoteGeneratorParams correctionParams;
    /** The undo entry's description. */
    juce::String description;
    bool dryRun = false;
};

struct HarmonyPitchCommandResult
{
    HarmonyCommandStatus status = HarmonyCommandStatus::NoChange;
    /** The planned per-note shifts and the skipped notes (always filled when planned). */
    NotePitchShiftPlan plan;
    /** The notes after the edit as planned (equal to the snapshot's notes when nothing changes). */
    std::vector<Note> plannedNotes;
    /** Positions whose pitch changes, ascending. */
    std::vector<std::size_t> changedNoteIndices;
    /** Planned shifts flagged out of scale (the pitch they were computed from was not a scale tone). */
    std::size_t outOfScaleCount = 0;
    /** Committed (not dryRun): the committed snapshot and the owner-pushed undo action. */
    ContentEditCommitResult commit;

    bool committed() const noexcept { return status == HarmonyCommandStatus::Committed; }
};

/** Commits a per-note ShiftCents plan on one content as one undoable correction (the commit step
    shared by the two pitch tools). */
HarmonyPitchCommandResult commitNotePitchShiftPlan(ContentEditCommands& commands,
                                                   ContentKey key,
                                                   const EditableContentSnapshot& snapshot,
                                                   NotePitchShiftPlan plan,
                                                   const HarmonyPitchCommandOptions& options);

/**
 * "Shift up/down a scale step / third / fifth / octave": moves each selected note (all notes
 * without a selection) by scale steps in `scale` (harmonyScaleOrChromatic of the content's scale
 * as Pitch snap uses it) with whole semitones, keeping its cents and in-note movement.
 */
HarmonyPitchCommandResult shiftNotesByScaleSteps(ContentEditCommands& commands,
                                                 ContentKey key,
                                                 const EditableContentSnapshot& snapshot,
                                                 const std::optional<std::vector<std::size_t>>& selection,
                                                 ScaleStepShift shift,
                                                 const ScaleSnapConfig& scale,
                                                 const HarmonyPitchCommandOptions& options);

/**
 * "Copy pitch from the reference": for each selected note of `target` the voiced reference note
 * with the largest timeline overlap (any of `references`) gives the pitch; it is shifted by
 * copy.shift scale steps (0 = double) and the note moves there (whole semitones, or exactly with
 * copy.matchReferenceCents). Notes without an overlapping reference are skipped and listed in
 * plan.skipped (reason NoOverlappingReference). NoReference when `references` has no notes.
 */
HarmonyPitchCommandResult copyPitchFromReference(ContentEditCommands& commands,
                                                 const HarmonyPlacedContent& target,
                                                 const std::optional<std::vector<std::size_t>>& selection,
                                                 const std::vector<HarmonyPlacedContent>& references,
                                                 const ScaleSnapConfig& scale,
                                                 const CopyPitchOptions& copy,
                                                 const HarmonyPitchCommandOptions& options);

/** Counts of plan.skipped by reason. */
struct HarmonySkipCounts
{
    std::size_t noPitch = 0;
    std::size_t noOverlappingReference = 0;
    std::size_t invalidIndex = 0;
};
HarmonySkipCounts countSkipped(const NotePitchShiftPlan& plan) noexcept;

// ---------------------------------------------------------------------------------------------
// Timing tools (standalone and Capture only)
// ---------------------------------------------------------------------------------------------

struct HarmonyTimingCommandOptions
{
    juce::String description;
    bool dryRun = false;
};

struct HarmonyAlignCommandResult
{
    HarmonyCommandStatus status = HarmonyCommandStatus::NoChange;
    TimingAlignPlan plan;
    /** Committed (not dryRun): the owner-pushed action (non-owning). */
    TimeGridEditAction* undoAction = nullptr;

    bool committed() const noexcept { return status == HarmonyCommandStatus::Committed; }
};

/**
 * "Align timing to the reference" (VocAlign-like): each selected note of `target` moves its start
 * (and with alignEnds its end) strength x toward the best-overlap reference note, as one TimeGrid
 * edit (protects unselected notes and the placement anchor; see TimingAlign.h). Unavailable for
 * ARA contents (isHarmonyToolAvailable).
 */
HarmonyAlignCommandResult alignTimingToReference(ContentEditCommands& commands,
                                                 const HarmonyPlacedContent& target,
                                                 const std::optional<std::vector<std::size_t>>& selection,
                                                 const std::vector<HarmonyPlacedContent>& references,
                                                 double strength,
                                                 bool alignEnds,
                                                 const HarmonyTimingCommandOptions& options);

/** One content to quantize, with its own selection (nullopt / empty = all notes). */
struct HarmonyQuantizeTarget
{
    HarmonyPlacedContent content;
    std::optional<std::vector<std::size_t>> selection;
};

struct HarmonyQuantizeCommandResult
{
    HarmonyCommandStatus status = HarmonyCommandStatus::NoChange;
    /** One plan per target, same order (empty plans for targets that change nothing). */
    std::vector<TimeGridBoundaryPlan> plans;
    std::size_t changedContentCount = 0;
    /** The target that made the command Unavailable / InvalidContent / StaleContent / CommitFailed. */
    std::size_t failedIndex = 0;
    /** Committed (not dryRun): the multi-content commit (its undoEntryId names the one entry). */
    ContentTimeGridMultiCommitResult commit;

    bool committed() const noexcept { return status == HarmonyCommandStatus::Committed; }
};

/**
 * "Quantize timing across tracks": the selected note starts of every target move strength x toward
 * their snap point in `grid` (timeline seconds), one TimeGrid edit per content, committed all or
 * nothing as ONE undo step. Every target must allow timing tools (standalone/Capture) and keys
 * must be unique.
 */
HarmonyQuantizeCommandResult quantizeTimingAcrossContents(ContentEditCommands& commands,
                                                          const std::vector<HarmonyQuantizeTarget>& targets,
                                                          const TimingQuantizeGrid& grid,
                                                          double strength,
                                                          const HarmonyTimingCommandOptions& options);

// ---------------------------------------------------------------------------------------------
// Cross-track selections (several contents, one undo step)
// ---------------------------------------------------------------------------------------------

/** One content of a cross-track pitch command: the placed content (its projection matters for copy
    pitch only), its selected notes (an empty selection is skipped, never "all notes") and the
    scale its own single-content command would use. */
struct HarmonyPitchTarget
{
    HarmonyPlacedContent content;
    std::vector<std::size_t> selection;
    ScaleSnapConfig scale;
};

struct HarmonyMultiPitchCommandResult
{
    struct Content
    {
        ContentKey key;
        NotePitchShiftPlan plan;
        /** Positions whose pitch changes, ascending. */
        std::vector<std::size_t> changedNoteIndices;
        std::size_t outOfScaleCount = 0;
    };
    HarmonyCommandStatus status = HarmonyCommandStatus::NoChange;
    /** One entry per target, same order. */
    std::vector<Content> contents;
    std::size_t changedNoteCount = 0;
    std::size_t changedContentCount = 0;
    std::size_t outOfScaleCount = 0;
    HarmonySkipCounts skipped;
    /** The target that made the command InvalidContent / StaleContent / CommitFailed. */
    std::size_t failedIndex = 0;
    /** Committed (not dryRun): the multi-content commit (keys carry the committed snapshots). */
    MultiContentEditResult commit;

    bool committed() const noexcept { return status == HarmonyCommandStatus::Committed; }
};

/** shiftNotesByScaleSteps over several contents, each in its own scale, as ONE undo step. Each
    target's snapshot must still be current (its notesRevision is the expected revision). */
HarmonyMultiPitchCommandResult shiftNotesByScaleStepsAcrossContents(ContentEditCommands& commands,
                                                                    const std::vector<HarmonyPitchTarget>& targets,
                                                                    ScaleStepShift shift,
                                                                    const HarmonyPitchCommandOptions& options);

/** copyPitchFromReference over several contents as ONE undo step. `references` must not contain
    any target (a selected note is never its own reference). */
HarmonyMultiPitchCommandResult copyPitchFromReferenceAcrossContents(
    ContentEditCommands& commands,
    const std::vector<HarmonyPitchTarget>& targets,
    const std::vector<HarmonyPlacedContent>& references,
    const CopyPitchOptions& copy,
    const HarmonyPitchCommandOptions& options);

struct HarmonyMultiAlignCommandResult
{
    HarmonyCommandStatus status = HarmonyCommandStatus::NoChange;
    /** One plan per target, same order. */
    std::vector<TimingAlignPlan> plans;
    std::size_t changedContentCount = 0;
    std::size_t notesWithoutReference = 0;
    std::size_t failedIndex = 0;
    ContentTimeGridMultiCommitResult commit;

    bool committed() const noexcept { return status == HarmonyCommandStatus::Committed; }
};

/** alignTimingToReference over several contents (each with its selection; empty = all notes, as
    the single form), one TimeGrid edit per content, committed all or nothing as ONE undo step. */
HarmonyMultiAlignCommandResult alignTimingToReferenceAcrossContents(
    ContentEditCommands& commands,
    const std::vector<HarmonyQuantizeTarget>& targets,
    const std::vector<HarmonyPlacedContent>& references,
    double strength,
    bool alignEnds,
    const HarmonyTimingCommandOptions& options);

/** The project grid divisions a quantize can snap to (SnapSettings::Mode Beat / Bar / Second). */
enum class HarmonyGridDivision : std::uint8_t { Sixteenth, Bar, Second };

/** Step of a grid division in seconds at `bpm`, as SnapUtils computes it
    (TimeCoordinate::sixteenthNoteSecondsFor / wholeNoteSecondsFor / 1 s). 0 for bpm <= 0. */
double harmonyGridStepSeconds(HarmonyGridDivision division, double bpm) noexcept;

/** The division of the project snap setting (SnapSettings): Bar / Second when snap is active in
    that mode, otherwise 1/16 - also when snap is off, whatever mode it remembers. A template so
    this header does not pull in AppPreferences.h. */
template <typename Snap>
HarmonyGridDivision harmonyGridDivisionForSnap(const Snap& snap) noexcept
{
    if (snap.isActive() && snap.mode == Snap::Mode::Bar)
        return HarmonyGridDivision::Bar;
    if (snap.isActive() && snap.mode == Snap::Mode::Second)
        return HarmonyGridDivision::Second;
    return HarmonyGridDivision::Sixteenth;
}

} // namespace OpenTune::HarmonyTools
