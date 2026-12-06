// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Timing harmony tools (phase 3b): align selected notes to reference notes (VocAlign-like) and
// quantize note starts across contents. Both are planned as TimeGrid edits, OpenTune's only
// timing model; they are available in the standalone app and in Capture mode only (ARA accepts
// only an identity TimeGrid; see HarmonyPlans.h isHarmonyToolAvailable).
//
// aligned() is ported from Sonaria's timingalign::aligned
// (https://github.com/narusenia/sonaria, commit 8ab3aa49, Source/Audio/TimingAlign.h),
// Copyright (c) 2026 Narusenia and contributors, GNU AGPL v3. Sonaria's moveBoundaries works on
// a note-boundary timing model OpenTune does not have; the TimeGrid planner below replaces it.
// See NOTICE.txt.
//
// ---------------------------------------------------------------------------------------------
// How a note boundary moves in a TimeGrid
// ---------------------------------------------------------------------------------------------
// Notes are stored in SOURCE seconds and never change here. The TimeGrid maps source -> output
// seconds piecewise-linearly between handles (TimeHandle: fixed source_seconds, editable
// output_seconds). To move a note start (or end) the planner puts a handle at the note's source
// time - an existing handle at exactly that time, a newly inserted UserAdded handle, or, when
// another handle is closer than the 150 ms minimum source spacing, that nearby existing handle -
// and sets its output time so the boundary lands on the requested timeline time.
//
// Rules (all enforced, never faked):
//  - Handles keep the TimeGridSnapshot invariants (strictly increasing source and output,
//    >= kMinSourceSpacingSeconds (150 ms) source spacing, fixed end points). Moved handles also
//    keep >= kMinOutputSpacingSeconds (30 ms) output distance to their neighbours, as the time
//    tool does; a target beyond that is clamped (status Clamped).
//  - Starts are placed before ends. A boundary whose handle slot is already taken by another
//    requested boundary is skipped (SharedHandle): for two adjacent selected notes, the later
//    note's START decides the shared boundary, and a note shorter than 150 ms cannot have its end
//    moved independently of its start.
//  - A reused nearby handle (|handle source - boundary source| < reuseNearbyHandleWithinSeconds,
//    default 150 ms) is moved by the boundary's requested delta. The boundary then lands close
//    to, but not exactly on, its target (reusedNearbyHandle = true): the audio onset that handle
//    marks moves by the full delta instead.
//  - Unselected notes stay where they are: once the boundary handles are placed, the onset (start)
//    of every unselected note and the anchor point (see anchorSourceSeconds) are protected. If a moved handle would
//    change their output time, a fixed "pin" handle (at its current output, so nothing audible
//    changes) is inserted at that point; if no pin fits (another handle within 150 ms), the
//    handles that would move it are not moved (status Protected). Unselected note ENDS are
//    protected the same way but softly: when no pin fits, the end follows the moved boundary
//    (a shared or near boundary with a selected note stretches the neighbour's tail). Boundaries
//    of selected notes that are not moved (not requested, e.g. ends when only starts quantize,
//    or unchanged) are protected softly too, so moving a start does not stretch the clip beyond
//    the note's own end.
//  - Pins and inserted handles that end up unneeded (nothing next to them moves) are removed.
//    Inserting a handle at its current output never changes the mapping. Kept handles are
//    HandleKind::UserAdded, so the time tool shows them like double-click anchors. The grid does
//    not need to be seeded first (an identity grid works); seeded onset handles are reused.
//
// Limitations of the TimeGrid model (documented, not worked around):
//  - A note's start and end can be moved independently only when they are >= 150 ms apart in
//    source time and the note's neighbours leave room; otherwise only the start moves.
//  - The end of note i and the start of note i+1 at the same source time are one handle; they
//    cannot separate (no gaps can be created inside legato, no overlaps can be created).
//  - Material between two handles is stretched linearly; there is no per-note consonant
//    preservation beyond what the render's time stretch does.
//  - Each content is planned on its own grid; one call returns one edit per content.
// ---------------------------------------------------------------------------------------------
#pragma once

#include "ReferenceNoteMatch.h"
#include "../TimeGrid.h"
#include "../TimeGridEdit.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace OpenTune::HarmonyTools {

/** Start and end moved by strength (0..1, clamped) x (reference - own). Timeline seconds. */
TimelineSpan aligned(TimelineSpan own, TimelineSpan reference, double strength) noexcept;

/** Requested timeline times for one note's boundaries. nullopt leaves that boundary alone. */
struct TimingBoundaryTarget
{
    std::size_t noteIndex = 0;
    std::optional<double> startTimelineSeconds;
    std::optional<double> endTimelineSeconds;
};

struct TimeGridBoundaryOptions
{
    /** A source point whose output time must not change. Standalone: the placement's
        clipInSeconds (its projection's contentStartSeconds is tauForward(clipIn), so moving it
        would shift the whole clip). Capture: 0 (ClipStart, always fixed). Source seconds. */
    double anchorSourceSeconds = 0.0;
    /** Protect unselected notes (notes without a target): see the header comment. When false,
        only the anchor and the selected notes' unmoved boundaries are protected. */
    bool protectUnselectedNotes = true;
    /** An existing handle closer than this (source seconds) to a boundary is reused when no new
        handle fits. 0 disables reuse. */
    double reuseNearbyHandleWithinSeconds = TimeGridSnapshot::kMinSourceSpacingSeconds;
};

enum class TimingBoundary : std::uint8_t { Start, End };

enum class TimingBoundaryStatus : std::uint8_t
{
    Moved,          // the boundary's handle moved to the requested output time
    Clamped,        // moved, but limited by the 30 ms output spacing to a neighbour
    Unchanged,      // the request equals the current time, or the clamp left no room to move
    SharedHandle,   // the handle slot belongs to another requested boundary (see header)
    NoHandleRoom,   // no handle fits (too close to a clip end point or to a handle not reusable)
    Protected,      // moving it would move an unselected note's onset or the anchor
    InvalidInput    // bad note index, non-finite time, a time outside the clip, or no valid
                    // grid/projection
};

/** What happened to one requested boundary. */
struct TimingBoundaryOutcome
{
    std::size_t noteIndex = 0;
    TimingBoundary boundary = TimingBoundary::Start;
    TimingBoundaryStatus status = TimingBoundaryStatus::InvalidInput;
    std::uint64_t handleId = 0;          // 0 when no handle was assigned
    bool insertedHandle = false;         // the handle is new in the planned grid
    bool reusedNearbyHandle = false;     // an existing handle at a different source time was reused
    double requestedTimelineSeconds = 0.0;
    /** The timeline time of the boundary in the planned grid (also for skipped boundaries). */
    double plannedTimelineSeconds = 0.0;
};

/**
 * One TimeGrid edit for one content, in the form ContentEditCommands::commitTimeGridEdit(key,
 * before, after, description) (and OpenTuneAudioProcessor::applyTimeGridEdit) consumes: commit
 * `before` -> `after` as one undo step. after == nullptr means there is nothing to commit.
 */
struct TimeGridBoundaryPlan
{
    std::shared_ptr<const TimeGridSnapshot> before;
    std::shared_ptr<const TimeGridSnapshot> after;
    /** Handles of `after` whose output differs from `before` (inserted handles report their new
        output), in grid order. For display/reporting; `after` already contains them. */
    std::vector<TimeGridHandleMove> moves;
    /** Handles that `after` adds (moved boundary handles and protecting pins). */
    std::vector<std::uint64_t> insertedHandleIds;
    /** One entry per requested boundary, in request order (starts then ends per target). */
    std::vector<TimingBoundaryOutcome> boundaries;

    bool hasChanges() const noexcept { return after != nullptr; }
};

/**
 * The core planner: moves the requested boundaries of `notes` (one content's
 * EditableContentSnapshot::notes, source seconds) to timeline times through `grid`
 * (the content's current snapshot->timeGrid) and the placement `projection`.
 * Pure; never commits. An empty/invalid grid or projection gives a plan without changes.
 */
TimeGridBoundaryPlan planTimeGridBoundaryTargets(const std::vector<Note>& notes,
                                                 const std::shared_ptr<const TimeGridSnapshot>& grid,
                                                 const ContentTimelineProjection& projection,
                                                 const std::vector<TimingBoundaryTarget>& targets,
                                                 const TimeGridBoundaryOptions& options = {});

// ---------------------------------------------------------------------------------------------
// Align timing to reference
// ---------------------------------------------------------------------------------------------

struct TimingAlignOptions
{
    /** 0 = no change, 1 = boundaries on the reference's (where the grid allows). Clamped to 0..1. */
    double strength = 1.0;
    /** Also align note ends (where the model allows; see the header comment). */
    bool alignEnds = true;
    TimeGridBoundaryOptions grid;
};

struct TimingAlignPlan
{
    TimeGridBoundaryPlan grid;
    /** Selected notes with no overlapping reference note (left unchanged). */
    std::vector<std::size_t> notesWithoutReference;
    /** For each aligned note: its index and the matched entry of `references`. */
    std::vector<std::pair<std::size_t, std::size_t>> matches;
};

/**
 * VocAlign-like align: each selected note (index into `notes`) is matched with the reference
 * note it overlaps most on the timeline (bestReference), then its start (and end) moves
 * strength x (reference - own) toward it. `references` are the notes of the reference contents
 * on the same timeline (collectTimelineNotes of each reference placement). Duplicate indices
 * count once; out-of-range indices are listed in notesWithoutReference. Strength 0 (or targets
 * equal to the current times) plans no change.
 */
TimingAlignPlan planAlignTimingToReference(const std::vector<Note>& notes,
                                           const std::vector<std::size_t>& selectedNoteIndices,
                                           const std::shared_ptr<const TimeGridSnapshot>& grid,
                                           const ContentTimelineProjection& projection,
                                           const std::vector<TimelineNote>& references,
                                           const TimingAlignOptions& options = {});

// ---------------------------------------------------------------------------------------------
// Quantize timing across contents
// ---------------------------------------------------------------------------------------------

/**
 * Where note starts snap to, in TIMELINE seconds.
 * - SecondsGrid: originSeconds + k * stepSeconds, nearest k (TimeCoordinate::stepIndexNearest,
 *   the rule SnapUtils::snapTime uses). For the project's snap grid pass stepSeconds =
 *   TimeCoordinate::sixteenthNoteSecondsFor(bpm) (Beat), wholeNoteSecondsFor(bpm) (Bar) or 1.0
 *   (Second), origin 0, as SnapUtils does.
 * - ReferenceStarts: the nearest of referenceStartsSeconds (e.g. the lead's note starts:
 *   referenceStartsOf(collectTimelineNotes(lead...))).
 * maxDistanceSeconds > 0: starts farther than that from their snap point are left alone.
 */
struct TimingQuantizeGrid
{
    enum class Kind : std::uint8_t { SecondsGrid, ReferenceStarts };
    Kind kind = Kind::SecondsGrid;
    double stepSeconds = 0.0;
    double originSeconds = 0.0;
    std::vector<double> referenceStartsSeconds;  // any order
    double maxDistanceSeconds = 0.0;

    static TimingQuantizeGrid secondsGrid(double stepSeconds, double originSeconds = 0.0,
                                          double maxDistanceSeconds = 0.0);
    static TimingQuantizeGrid referenceStarts(std::vector<double> startsSeconds,
                                              double maxDistanceSeconds = 0.0);
};

/** The start times of timeline notes, sorted and de-duplicated. */
std::vector<double> referenceStartsOf(const std::vector<TimelineNote>& notes);

/** The snap point of a timeline time, or nullopt (empty/invalid grid, or beyond maxDistance). */
std::optional<double> quantizeTimelineSeconds(double timelineSeconds, const TimingQuantizeGrid& grid);

/** One content to quantize. `notes` must outlive the call (nullptr: the content is skipped). */
struct TimingQuantizeContent
{
    const std::vector<Note>* notes = nullptr;          // EditableContentSnapshot::notes
    std::shared_ptr<const TimeGridSnapshot> timeGrid;  // EditableContentSnapshot::timeGrid
    ContentTimelineProjection projection;              // the placement's projection
    std::vector<std::size_t> selectedNoteIndices;      // notes whose starts snap
    TimeGridBoundaryOptions grid;                      // set grid.anchorSourceSeconds per placement
};

/**
 * Moves each selected note start strength x (snap point - start) toward its snap point (ends
 * are not requested; they stay unless they share a handle, see the header comment). Returns one
 * plan per input content, same order; commit the plans that hasChanges() (grouped into one undo
 * step by the multi-content command).
 */
std::vector<TimeGridBoundaryPlan> planQuantizeTimingAcrossContents(
    const std::vector<TimingQuantizeContent>& contents,
    const TimingQuantizeGrid& quantizeGrid,
    double strength = 1.0);

} // namespace OpenTune::HarmonyTools
