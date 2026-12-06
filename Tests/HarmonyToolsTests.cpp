// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Harmony tools: reference matching across placements, copy-pitch plans, TimeGrid align and
// quantize plans, tool availability. The bestReference/aligned block ports Sonaria's
// tests/TimingAlignTests.cpp (https://github.com/narusenia/sonaria, commit 8ab3aa49,
// Copyright (c) 2026 Narusenia and contributors, GNU AGPL v3); Sonaria's moveBoundaries cases
// are re-expressed as TimeGrid plans (shared boundary, gap, adjacent selected notes).

#include "Utils/HarmonyTools/HarmonyPlans.h"
#include "Utils/HarmonyTools/TimingAlign.h"
#include "Utils/PitchUtils.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

using namespace OpenTune;
using namespace OpenTune::HarmonyTools;

namespace {

int failures = 0;

void expect(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

bool near(double a, double b, double tolerance = 1e-9)
{
    return std::abs(a - b) <= tolerance;
}

constexpr float kTuning = 440.0f;

Note note(double start, double end, double midi = 60.0)
{
    Note n;
    n.startTime = start;
    n.endTime = end;
    n.pitch = midi > 0.0 ? PitchUtils::midiToFreq(static_cast<float>(midi), kTuning) : 0.0f;
    return n;
}

/** Content [contentStart, contentStart + duration) placed at timelineStart (output seconds). */
ContentTimelineProjection projection(double timelineStart, double duration, double contentStart = 0.0)
{
    ContentTimelineProjection p;
    p.timelineStartSeconds = timelineStart;
    p.timelineDurationSeconds = duration;
    p.contentStartSeconds = contentStart;
    p.contentDurationSeconds = duration;
    return p;
}

TimeHandle handle(std::uint64_t id, double source, double output, HandleKind kind = HandleKind::InternalOnset)
{
    TimeHandle h;
    h.id = id;
    h.source_seconds = source;
    h.output_seconds = output;
    h.kind = kind;
    return h;
}

std::shared_ptr<const TimeGridSnapshot> identity(double duration = 10.0)
{
    return TimeGridSnapshot::makeIdentity(duration);
}

const TimingBoundaryOutcome* outcomeFor(const TimeGridBoundaryPlan& plan, std::size_t noteIndex,
                                        TimingBoundary boundary)
{
    for (const auto& outcome : plan.boundaries)
        if (outcome.noteIndex == noteIndex && outcome.boundary == boundary)
            return &outcome;
    return nullptr;
}

TimingBoundaryStatus statusOf(const TimeGridBoundaryPlan& plan, std::size_t noteIndex, TimingBoundary boundary)
{
    const auto* outcome = outcomeFor(plan, noteIndex, boundary);
    return outcome != nullptr ? outcome->status : TimingBoundaryStatus::InvalidInput;
}

/** The planned grid keeps the invariants and the 30 ms output spacing around every moved handle. */
bool planIsWellFormed(const TimeGridBoundaryPlan& plan)
{
    if (plan.after == nullptr)
        return true;
    const auto& handles = plan.after->handles();
    juce::String error;
    if (!TimeGridSnapshot::validate(handles, error))
        return false;
    for (const auto& move : plan.moves) {
        for (std::size_t i = 1; i + 1 < handles.size(); ++i) {
            if (handles[i].id != move.handleId)
                continue;
            if (handles[i].output_seconds - handles[i - 1].output_seconds
                    < TimeGridSnapshot::kMinOutputSpacingSeconds - 1e-12
                || handles[i + 1].output_seconds - handles[i].output_seconds
                    < TimeGridSnapshot::kMinOutputSpacingSeconds - 1e-12)
                return false;
        }
    }
    return near(plan.after->totalDurationSeconds(), plan.before->totalDurationSeconds(), 1e-9);
}

double plannedTimeline(const TimeGridBoundaryPlan& plan, const ContentTimelineProjection& p, double source)
{
    const ContentTimelineMapping mapping{plan.after != nullptr ? plan.after.get() : plan.before.get(), p};
    return mapping.sourceToTimeline(source);
}

// ---------------------------------------------------------------------------------------------

void testSonariaMatchingAndStrength()
{
    // Matching: the reference with the largest overlap; none without overlap.
    const std::vector<TimelineSpan> references{{0.0, 1.0}, {1.0, 2.5}, {3.0, 4.0}};
    expect(bestReference(TimelineSpan{0.8, 2.0}, references) == 1, "Sonaria: largest overlap");
    expect(bestReference(TimelineSpan{0.0, 0.6}, references) == 0, "Sonaria: first reference");
    expect(bestReference(TimelineSpan{2.6, 2.9}, references) == -1, "Sonaria: no overlap");
    expect(bestReference(TimelineSpan{2.5, 3.0}, references) == -1, "Sonaria: touching is no overlap");
    expect(bestReference(TimelineSpan{0.0, 1.0}, std::vector<TimelineSpan>{}) == -1, "Sonaria: no references");

    // Strength scales the move of both boundaries.
    const auto half = aligned({1.0, 2.0}, {1.2, 1.8}, 0.5);
    expect(near(half.startSeconds, 1.1) && near(half.endSeconds, 1.9), "Sonaria: half strength");
    const auto full = aligned({1.0, 2.0}, {1.2, 1.8}, 1.0);
    expect(full.startSeconds == 1.2 && full.endSeconds == 1.8, "Sonaria: full strength");
    const auto none = aligned({1.0, 2.0}, {1.2, 1.8}, 0.0);
    expect(none.startSeconds == 1.0 && none.endSeconds == 2.0, "Sonaria: zero strength");
    const auto clamped = aligned({1.0, 2.0}, {1.2, 1.8}, 3.0);
    expect(clamped.startSeconds == 1.2 && clamped.endSeconds == 1.8, "strength is clamped to 1");
}

void testTimelineMappingAndCollection()
{
    // Identity grid, placement at timeline 5 s: source 0.5 -> timeline 5.5.
    const auto grid = identity();
    const ContentTimelineMapping mapping{grid.get(), projection(5.0, 10.0)};
    expect(near(mapping.sourceToTimeline(0.5), 5.5) && near(mapping.timelineToSource(5.5), 0.5),
           "identity grid with timeline offset");

    // A warped grid: source 1.0 plays at output 1.5.
    const auto warped = TimeGridSnapshot::makeFromHandles({handle(1, 0.0, 0.0, HandleKind::ClipStart),
                                                           handle(2, 1.0, 1.5),
                                                           handle(3, 2.0, 2.0, HandleKind::ClipEnd)});
    const ContentTimelineMapping warpedMapping{warped.get(), projection(10.0, 2.0)};
    expect(near(warpedMapping.sourceToTimeline(0.5), 10.75) && near(warpedMapping.sourceToTimeline(1.0), 11.5),
           "warped grid goes through tauForward");
    expect(near(warpedMapping.timelineToSource(11.5), 1.0), "warped grid inverse");
    const ContentTimelineMapping nullGrid{nullptr, projection(1.0, 2.0)};
    expect(near(nullGrid.sourceToTimeline(0.5), 1.5), "null grid is identity");

    // Clip window: content shows [1, 4) of its output time at timeline 2 s.
    const std::vector<Note> notes{note(0.5, 1.5, 60), note(2.0, 3.0, 62), note(5.0, 6.0, 64)};
    const ContentTimelineMapping clipped{grid.get(), projection(2.0, 3.0, 1.0)};
    const auto placed = collectTimelineNotes(notes, clipped, 7);
    expect(placed.size() == 2, "notes outside the clip window are dropped");
    expect(placed.size() == 2 && near(placed[0].span.startSeconds, 2.0) && near(placed[0].span.endSeconds, 2.5)
               && placed[0].noteIndex == 0 && placed[0].contentIndex == 7,
           "a note crossing the window start is clipped");
    expect(placed.size() == 2 && near(placed[1].span.startSeconds, 3.0) && near(placed[1].span.endSeconds, 4.0)
               && placed[1].noteIndex == 1,
           "a note inside the window maps through the projection");
    expect(placed.size() == 2 && std::abs(placed[1].effectivePitchHz - notes[1].getAdjustedPitch()) < 1e-6f,
           "effective pitch is carried");
    expect(collectTimelineNotes(notes, ContentTimelineMapping{grid.get(), ContentTimelineProjection{}}, 0).empty(),
           "an invalid projection gives no notes");

    // Snapshot adapter (any type with notes + timeGrid members, e.g. EditableContentSnapshot).
    struct FakeSnapshot
    {
        std::vector<Note> notes;
        std::shared_ptr<const TimeGridSnapshot> timeGrid;
    } snapshot{notes, warped};
    const auto viaSnapshot = collectTimelineNotes(snapshot, projection(10.0, 2.0), 3);
    // The second note starts at the clip end (source 2.0) and is dropped.
    expect(viaSnapshot.size() == 1 && near(viaSnapshot[0].span.startSeconds, 10.75)
               && near(viaSnapshot[0].span.endSeconds, 11.75) && viaSnapshot[0].contentIndex == 3,
           "snapshot adapter applies grid and projection");
}

void testBestReferenceAcrossPlacements()
{
    const auto grid = identity();
    // Lead A at timeline 2 s, lead B at timeline 5 s; the harmony note sits at timeline 3..4.
    const std::vector<Note> leadA{note(0.5, 1.2, 64), note(1.3, 2.5, 65)};  // timeline 2.5-3.2, 3.3-4.5
    const std::vector<Note> leadB{note(0.0, 0.5, 67)};                      // timeline 5.0-5.5
    auto references = collectTimelineNotes(leadA, ContentTimelineMapping{grid.get(), projection(2.0, 10.0)}, 0);
    const auto fromB = collectTimelineNotes(leadB, ContentTimelineMapping{grid.get(), projection(5.0, 10.0)}, 1);
    references.insert(references.end(), fromB.begin(), fromB.end());

    const ContentTimelineMapping own{grid.get(), projection(0.0, 10.0)};
    const auto harmony = note(3.0, 4.0, 60);
    const int match = bestReference(noteTimelineSpan(harmony, own), references);
    expect(match == 1 && references[1].contentIndex == 0 && references[1].noteIndex == 1,
           "best reference uses timeline overlap across placements");
    const auto late = note(4.8, 5.4, 60);
    const int lateMatch = bestReference(noteTimelineSpan(late, own), references);
    expect(lateMatch == 2 && references[2].contentIndex == 1, "match in the second reference content");

    // voicedOnly skips notes without pitch.
    std::vector<TimelineNote> mixed{{{3.0, 4.0}, 0.0f, 0, 0}, {{3.5, 3.7}, 330.0f, 0, 1}};
    expect(bestReference(TimelineSpan{3.0, 4.0}, mixed) == 0, "any note may match by default");
    expect(bestReference(TimelineSpan{3.0, 4.0}, mixed, true) == 1, "voicedOnly skips unvoiced notes");
}

void testPitchPlans()
{
    const ScaleSnapConfig cMajor{0, ScaleMode::Major};
    const auto grid = identity();
    const ContentTimelineMapping own{grid.get(), projection(0.0, 10.0)};
    // Lead at timeline offset 1 s: E4 at timeline 1.0-2.0, F#4 at 2.5-3.0, E4+20ct at 4-5.
    const std::vector<Note> lead{note(0.0, 1.0, 64), note(1.5, 2.0, 66), note(3.0, 4.0, 64.2)};
    const auto references = collectTimelineNotes(lead, ContentTimelineMapping{grid.get(), projection(1.0, 10.0)}, 0);

    std::vector<Note> harmony{note(1.0, 2.0, 60), note(2.5, 3.0, 62), note(4.0, 5.0, 60.3), note(6.0, 7.0, 60),
                              note(1.2, 1.4, 0.0)};

    // A third above the lead.
    CopyPitchOptions third;
    third.shift = {2, 0};
    const auto plan = planCopyPitchFromReference(harmony, {0, 1, 2, 3, 4, 99, 0}, own, references, cMajor, kTuning, third);
    expect(plan.shifts.size() == 3, "copy pitch: three notes have a reference");
    expect(plan.shifts.size() == 3 && plan.shifts[0].noteIndex == 0 && near(plan.shifts[0].deltaCents, 700.0)
               && !plan.shifts[0].outOfScale && plan.shifts[0].referenceIndex == std::size_t{0},
           "copy pitch: C4 under E4 -> G4 (+700 ct)");
    expect(plan.shifts.size() == 3 && plan.shifts[1].noteIndex == 1 && near(plan.shifts[1].deltaCents, 800.0)
               && plan.shifts[1].outOfScale,
           "copy pitch: off-scale F# lead -> A# (flagged)");
    expect(plan.shifts.size() == 3 && plan.shifts[2].noteIndex == 2 && near(plan.shifts[2].deltaCents, 700.0),
           "copy pitch: whole semitones keep the note's own cents");
    expect(plan.skipped.size() == 3, "copy pitch: three skipped");
    bool noRef = false, noPitch = false, invalid = false;
    for (const auto& s : plan.skipped) {
        noRef = noRef || (s.noteIndex == 3 && s.reason == HarmonySkipReason::NoOverlappingReference);
        noPitch = noPitch || (s.noteIndex == 4 && s.reason == HarmonySkipReason::NoPitch);
        invalid = invalid || (s.noteIndex == 99 && s.reason == HarmonySkipReason::InvalidIndex);
    }
    expect(noRef && noPitch && invalid, "copy pitch: skip reasons");

    // Unison double, matching the lead's cents exactly.
    CopyPitchOptions doubled;
    doubled.matchReferenceCents = true;
    const auto exact = planCopyPitchFromReference(harmony, {2}, own, references, cMajor, kTuning, doubled);
    expect(exact.shifts.size() == 1 && near(exact.shifts[0].deltaCents, 390.0, 0.05),
           "copy pitch: exact cents unison (64.2 - 60.3)");
    CopyPitchOptions octaveDown;
    octaveDown.shift = {0, -1};
    const auto low = planCopyPitchFromReference(harmony, {0}, own, references, cMajor, kTuning, octaveDown);
    expect(low.shifts.size() == 1 && near(low.shifts[0].deltaCents, -800.0), "copy pitch: octave below E4 is E3");

    // Applying the delta as a ShiftCents (pitchOffset += cents / 100) lands on the target.
    Note applied = harmony[0];
    applied.pitchOffset += static_cast<float>(plan.shifts[0].deltaCents / 100.0);
    const auto appliedMidi = effectiveMidiOf(applied, kTuning);
    expect(appliedMidi && std::abs(*appliedMidi - 67.0) < 1e-3, "copy pitch: applied shift is G4");

    // Scale-degree shift plan over selected notes.
    const std::vector<Note> line{note(0.0, 1.0, 64), note(1.0, 2.0, 66), note(2.0, 3.0, 65), note(3.0, 4.0, 0.0)};
    const auto shifted = planScaleDegreeShift(line, {2, 0, 1, 0, 3, 42}, {2, 0}, cMajor, kTuning);
    expect(shifted.shifts.size() == 3 && shifted.shifts[0].noteIndex == 0 && shifted.shifts[1].noteIndex == 1
               && shifted.shifts[2].noteIndex == 2,
           "degree plan: sorted, de-duplicated");
    expect(shifted.shifts.size() == 3 && near(shifted.shifts[0].deltaCents, 300.0)
               && near(shifted.shifts[1].deltaCents, 400.0) && shifted.shifts[1].outOfScale
               && near(shifted.shifts[2].deltaCents, 400.0) && !shifted.shifts[2].outOfScale,
           "degree plan: E->G, F#->A# flagged, F->A");
    expect(shifted.skipped.size() == 2, "degree plan: unvoiced and invalid skipped");
}

void testAvailability()
{
    for (const auto tool : {HarmonyTool::ShiftByScaleDegree, HarmonyTool::CopyPitchFromReference})
        expect(isHarmonyToolAvailable(tool, DomainKind::ARAAudioModification)
                   && isHarmonyToolAvailable(tool, DomainKind::StandaloneClip)
                   && isHarmonyToolAvailable(tool, DomainKind::RegularVST3Capture),
               "pitch tools work everywhere");
    for (const auto tool : {HarmonyTool::AlignTimingToReference, HarmonyTool::QuantizeTimingAcrossContents})
        expect(!isHarmonyToolAvailable(tool, DomainKind::ARAAudioModification)
                   && isHarmonyToolAvailable(tool, DomainKind::StandaloneClip)
                   && isHarmonyToolAvailable(tool, DomainKind::RegularVST3Capture)
                   && isTimingHarmonyTool(tool),
               "timing tools: standalone and capture only");
    static_assert(!isHarmonyToolAvailable(HarmonyTool::AlignTimingToReference, DomainKind::ARAAudioModification),
                  "constexpr availability");
}

// ---------------------------------------------------------------------------------------------
// Align timing

TimingAlignPlan align(const std::vector<Note>& notes, const std::vector<std::size_t>& selected,
                      const std::shared_ptr<const TimeGridSnapshot>& grid, const ContentTimelineProjection& p,
                      const std::vector<TimelineSpan>& referenceSpans, double strength,
                      TimeGridBoundaryOptions gridOptions = {})
{
    std::vector<TimelineNote> references;
    for (std::size_t i = 0; i < referenceSpans.size(); ++i)
        references.push_back({referenceSpans[i], 440.0f, 0, i});
    TimingAlignOptions options;
    options.strength = strength;
    options.grid = gridOptions;
    return planAlignTimingToReference(notes, selected, grid, p, references, options);
}

void testAlignBasics()
{
    const auto grid = identity();
    const auto p = projection(0.0, 10.0);
    const std::vector<Note> notes{note(1.0, 2.0)};

    // Strength 1: exactly on the reference.
    const auto full = align(notes, {0}, grid, p, {{1.2, 1.8}}, 1.0);
    expect(full.grid.hasChanges() && planIsWellFormed(full.grid), "align: full strength plans a valid grid");
    expect(near(plannedTimeline(full.grid, p, 1.0), 1.2) && near(plannedTimeline(full.grid, p, 2.0), 1.8),
           "align: strength 1 is exact");
    expect(statusOf(full.grid, 0, TimingBoundary::Start) == TimingBoundaryStatus::Moved
               && statusOf(full.grid, 0, TimingBoundary::End) == TimingBoundaryStatus::Moved,
           "align: both boundaries moved");
    const auto* start = outcomeFor(full.grid, 0, TimingBoundary::Start);
    expect(start != nullptr && start->insertedHandle && start->handleId != 0 && near(start->plannedTimelineSeconds, 1.2),
           "align: inserted handle reported");
    expect(full.grid.insertedHandleIds.size() == 2 && full.grid.moves.size() == 2, "align: two handles, two moves");
    expect(full.matches.size() == 1 && full.matches[0].first == 0 && full.matches[0].second == 0, "align: match");
    expect(full.grid.before == grid, "align: before is the input grid");

    // Strength 0: no change at all.
    const auto zero = align(notes, {0}, grid, p, {{1.2, 1.8}}, 0.0);
    expect(!zero.grid.hasChanges() && statusOf(zero.grid, 0, TimingBoundary::Start) == TimingBoundaryStatus::Unchanged
               && statusOf(zero.grid, 0, TimingBoundary::End) == TimingBoundaryStatus::Unchanged,
           "align: strength 0 is a no-op");

    // Half strength.
    const auto half = align(notes, {0}, grid, p, {{1.2, 1.8}}, 0.5);
    expect(near(plannedTimeline(half.grid, p, 1.0), 1.1) && near(plannedTimeline(half.grid, p, 2.0), 1.9),
           "align: half strength");

    // No reference overlap.
    const auto lonely = align(notes, {0, 5}, grid, p, {{3.0, 4.0}}, 1.0);
    expect(!lonely.grid.hasChanges() && lonely.notesWithoutReference.size() == 2, "align: no reference, no change");

    // Different timeline offsets: own placement at 5 s, reference spans in timeline seconds.
    const auto shifted = projection(5.0, 10.0);
    const auto offset = align(notes, {0}, grid, shifted, {{6.25, 6.75}}, 1.0);
    expect(near(plannedTimeline(offset.grid, shifted, 1.0), 6.25) && near(plannedTimeline(offset.grid, shifted, 2.0), 6.75),
           "align: timeline offset of the own placement");

    // Ends can be left alone.
    TimingAlignOptions startsOnly;
    startsOnly.alignEnds = false;
    const auto onlyStart = planAlignTimingToReference(notes, {0}, grid, p, {{{1.2, 1.8}, 440.0f, 0, 0}}, startsOnly);
    expect(near(plannedTimeline(onlyStart.grid, p, 1.0), 1.2) && near(plannedTimeline(onlyStart.grid, p, 2.0), 2.0)
               && outcomeFor(onlyStart.grid, 0, TimingBoundary::End) == nullptr,
           "align: starts only");

    // Invalid inputs.
    const auto noGrid = planTimeGridBoundaryTargets(notes, nullptr, p, {{0, 1.2, std::nullopt}});
    expect(!noGrid.hasChanges() && statusOf(noGrid, 0, TimingBoundary::Start) == TimingBoundaryStatus::InvalidInput,
           "planner: no grid");
    const auto badIndex = planTimeGridBoundaryTargets(notes, grid, p, {{4, 1.2, std::nullopt}});
    expect(!badIndex.hasChanges() && statusOf(badIndex, 4, TimingBoundary::Start) == TimingBoundaryStatus::InvalidInput,
           "planner: bad note index");
}

void testAlignKeepsNeighbours()
{
    const auto grid = identity();
    const auto p = projection(0.0, 10.0);

    // Gaps on both sides: unselected neighbours do not move at all.
    {
        const std::vector<Note> notes{note(0.5, 0.9), note(1.2, 2.0), note(2.5, 3.0)};
        const auto plan = align(notes, {1}, grid, p, {{1.0, 2.2}}, 1.0);
        expect(plan.grid.hasChanges() && planIsWellFormed(plan.grid), "neighbours: valid plan");
        expect(near(plannedTimeline(plan.grid, p, 1.2), 1.0) && near(plannedTimeline(plan.grid, p, 2.0), 2.2),
               "neighbours: selected note aligned");
        expect(near(plannedTimeline(plan.grid, p, 0.5), 0.5) && near(plannedTimeline(plan.grid, p, 0.9), 0.9)
                   && near(plannedTimeline(plan.grid, p, 2.5), 2.5) && near(plannedTimeline(plan.grid, p, 3.0), 3.0),
               "neighbours: unselected notes unchanged");
        expect(plan.grid.after != nullptr && plan.grid.after->handles().size() == 6,
               "neighbours: two moved handles + two pins, unneeded pins removed");
    }

    // A shared boundary with an unselected previous note moves that note's end, not its start
    // (Sonaria: "a shared boundary moves the unselected neighbour with it").
    {
        const std::vector<Note> notes{note(0.5, 1.0), note(1.0, 2.0)};
        const auto plan = align(notes, {1}, grid, p, {{0.9, 2.0}}, 1.0);
        expect(near(plannedTimeline(plan.grid, p, 1.0), 0.9), "shared start: moved");
        expect(near(plannedTimeline(plan.grid, p, 0.5), 0.5), "shared start: neighbour onset kept");
        expect(statusOf(plan.grid, 1, TimingBoundary::End) == TimingBoundaryStatus::Unchanged, "shared start: end unchanged");
    }

    // A shared boundary with the next unselected note's onset is protected.
    {
        const std::vector<Note> notes{note(1.0, 2.0), note(2.0, 3.0)};
        const auto plan = align(notes, {0}, grid, p, {{1.0, 2.3}}, 1.0);
        expect(statusOf(plan.grid, 0, TimingBoundary::End) == TimingBoundaryStatus::Protected && !plan.grid.hasChanges(),
               "shared end: next onset protected");
    }

    // Two adjacent selected notes: the later note's start decides the shared boundary.
    {
        const std::vector<Note> notes{note(0.5, 1.0), note(1.0, 1.5)};
        const auto plan = align(notes, {0, 1}, grid, p, {{0.5, 1.1}, {1.1, 1.5}}, 1.0);
        expect(statusOf(plan.grid, 1, TimingBoundary::Start) == TimingBoundaryStatus::Moved
                   && statusOf(plan.grid, 0, TimingBoundary::End) == TimingBoundaryStatus::SharedHandle,
               "adjacent selected: start wins");
        expect(near(plannedTimeline(plan.grid, p, 1.0), 1.1) && near(plannedTimeline(plan.grid, p, 0.5), 0.5)
                   && near(plannedTimeline(plan.grid, p, 1.5), 1.5),
               "adjacent selected: boundary at 1.1, outer boundaries kept");
    }

    // A note shorter than the 150 ms handle spacing: only the start moves.
    {
        const std::vector<Note> notes{note(1.0, 1.1)};
        const auto plan = align(notes, {0}, grid, p, {{1.05, 1.2}}, 1.0);
        expect(statusOf(plan.grid, 0, TimingBoundary::Start) == TimingBoundaryStatus::Moved
                   && statusOf(plan.grid, 0, TimingBoundary::End) == TimingBoundaryStatus::SharedHandle
                   && near(plannedTimeline(plan.grid, p, 1.0), 1.05),
               "short note: start only");
    }

    // Clamping by a protecting pin: the start stops 30 ms after the previous note's end.
    {
        const std::vector<Note> notes{note(0.3, 0.6), note(1.0, 2.0)};
        const auto plan = align(notes, {1}, grid, p, {{0.5, 2.0}}, 1.0);
        expect(statusOf(plan.grid, 1, TimingBoundary::Start) == TimingBoundaryStatus::Clamped
                   && near(plannedTimeline(plan.grid, p, 1.0), 0.6 + TimeGridSnapshot::kMinOutputSpacingSeconds),
               "clamp: limited by the neighbour pin");
        expect(near(plannedTimeline(plan.grid, p, 0.3), 0.3) && near(plannedTimeline(plan.grid, p, 0.6), 0.6)
                   && planIsWellFormed(plan.grid),
               "clamp: neighbour unchanged");
    }

    // Clip start: a note starting within 150 ms of ClipStart has no room for a handle.
    {
        const std::vector<Note> notes{note(0.1, 1.0)};
        const auto plan = align(notes, {0}, grid, p, {{0.2, 1.0}}, 1.0);
        expect(statusOf(plan.grid, 0, TimingBoundary::Start) == TimingBoundaryStatus::NoHandleRoom
                   && !plan.grid.hasChanges(),
               "clip start: no room");
    }
}

void testAlignAnchorAndReuse()
{
    // Standalone clip with clipIn 1.0: the projection starts at tauForward(1.0); that must stay.
    {
        const auto grid = identity();
        const auto p = projection(0.0, 5.0, 1.0);  // source 1.5 -> timeline 0.5
        TimeGridBoundaryOptions options;
        options.anchorSourceSeconds = 1.0;
        const std::vector<Note> notes{note(1.5, 2.5)};
        const auto plan = align(notes, {0}, grid, p, {{0.4, 1.5}}, 1.0, options);
        expect(plan.grid.hasChanges() && near(plan.grid.after->tauForward(1.0), 1.0),
               "anchor: clipIn output unchanged");
        expect(near(plannedTimeline(plan.grid, p, 1.5), 0.4), "anchor: note aligned");

        TimeGridBoundaryOptions tight;
        tight.anchorSourceSeconds = 1.4;  // no pin fits next to the 1.5 handle
        const auto blocked = align(notes, {0}, grid, projection(0.0, 5.0, 1.4), {{0.0, 1.1}}, 1.0, tight);
        expect(statusOf(blocked.grid, 0, TimingBoundary::Start) == TimingBoundaryStatus::Protected,
               "anchor: a move that would shift the clip is refused");
        expect(blocked.grid.after == nullptr || near(blocked.grid.after->tauForward(1.4), 1.4),
               "anchor: clipIn never moves");
    }

    // An existing analysis handle 50 ms from the note start is reused and moved by the delta.
    {
        const auto grid = TimeGridSnapshot::makeFromHandles({handle(1, 0.0, 0.0, HandleKind::ClipStart),
                                                             handle(2, 1.05, 1.05),
                                                             handle(3, 10.0, 10.0, HandleKind::ClipEnd)});
        const auto p = projection(0.0, 10.0);
        const std::vector<Note> notes{note(1.0, 2.0)};
        const auto plan = align(notes, {0}, grid, p, {{1.2, 2.0}}, 1.0);
        const auto* start = outcomeFor(plan.grid, 0, TimingBoundary::Start);
        expect(start != nullptr && start->status == TimingBoundaryStatus::Moved && start->reusedNearbyHandle
                   && start->handleId == 2,
               "reuse: nearby handle reused");
        expect(plan.grid.hasChanges() && near(plan.grid.after->tauForward(1.05), 1.25)
                   && std::abs(plannedTimeline(plan.grid, p, 1.0) - 1.2) < 0.02,
               "reuse: handle moved by the delta, boundary close to the target");

        TimeGridBoundaryOptions noReuse;
        noReuse.reuseNearbyHandleWithinSeconds = 0.0;
        const auto refused = align(notes, {0}, grid, p, {{1.2, 2.0}}, 1.0, noReuse);
        expect(statusOf(refused.grid, 0, TimingBoundary::Start) == TimingBoundaryStatus::NoHandleRoom,
               "reuse: disabled");
    }

    // A seeded grid with a handle at every note start: every start lands exactly.
    {
        std::vector<TimeHandle> handles{handle(1, 0.0, 0.0, HandleKind::ClipStart)};
        std::vector<Note> notes;
        std::vector<TimelineSpan> references;
        for (int i = 1; i <= 8; ++i) {
            const double start = 0.5 * i;
            handles.push_back(handle(static_cast<std::uint64_t>(i + 1), start, start));
            notes.push_back(note(start, start + 0.5));
            references.push_back({start + 0.1, start + 0.6});
        }
        handles.push_back(handle(100, 10.0, 10.0, HandleKind::ClipEnd));
        const auto grid = TimeGridSnapshot::makeFromHandles(handles);
        const auto p = projection(0.0, 10.0);
        std::vector<std::size_t> all{0, 1, 2, 3, 4, 5, 6, 7};
        const auto plan = align(notes, all, grid, p, references, 1.0);
        bool exact = plan.grid.hasChanges() && planIsWellFormed(plan.grid);
        for (std::size_t i = 0; i < notes.size(); ++i)
            exact = exact && near(plannedTimeline(plan.grid, p, notes[i].startTime), references[i].startSeconds);
        expect(exact, "seeded grid: legato line shifted by 100 ms, every start exact");
        expect(plan.grid.insertedHandleIds.size() == 1, "seeded grid: only the last end needs a new handle");
    }
}

// ---------------------------------------------------------------------------------------------
// Quantize

void testQuantize()
{
    // Snap rules.
    const auto grid025 = TimingQuantizeGrid::secondsGrid(0.25);
    expect(near(*quantizeTimelineSeconds(1.03, grid025), 1.0) && near(*quantizeTimelineSeconds(1.2, grid025), 1.25),
           "seconds grid: nearest line");
    expect(near(*quantizeTimelineSeconds(1.03, TimingQuantizeGrid::secondsGrid(0.25, 0.1)), 1.1), "seconds grid: origin");
    expect(!quantizeTimelineSeconds(1.0, TimingQuantizeGrid::secondsGrid(0.0)), "seconds grid: step 0 is invalid");
    expect(!quantizeTimelineSeconds(1.12, TimingQuantizeGrid::secondsGrid(0.25, 0.0, 0.1)), "seconds grid: max distance");
    const auto leadStarts = TimingQuantizeGrid::referenceStarts({2.2, 1.1}, 0.15);
    expect(near(*quantizeTimelineSeconds(1.03, leadStarts), 1.1) && !quantizeTimelineSeconds(2.04, leadStarts),
           "reference starts: nearest within max distance");
    expect(!quantizeTimelineSeconds(1.0, TimingQuantizeGrid::referenceStarts({})), "reference starts: empty");
    const std::vector<TimelineNote> lead{{{2.0, 2.5}, 0.0f, 0, 0}, {{1.0, 1.5}, 0.0f, 0, 1}, {{2.0, 2.2}, 0.0f, 1, 0}};
    const auto starts = referenceStartsOf(lead);
    expect(starts.size() == 2 && starts[0] == 1.0 && starts[1] == 2.0, "referenceStartsOf: sorted, unique");

    // Two contents at different timeline offsets, one grid edit each.
    const std::vector<Note> notesA{note(1.03, 1.9), note(2.04, 2.9)};
    const std::vector<Note> notesB{note(0.48, 1.3)};
    TimingQuantizeContent a;
    a.notes = &notesA;
    a.timeGrid = identity();
    a.projection = projection(0.0, 10.0);
    a.selectedNoteIndices = {0, 1};
    TimingQuantizeContent b;
    b.notes = &notesB;
    b.timeGrid = identity();
    b.projection = projection(10.0, 10.0);
    b.selectedNoteIndices = {0};
    TimingQuantizeContent missing;
    missing.timeGrid = identity();

    const auto plans = planQuantizeTimingAcrossContents({a, b, missing}, grid025, 1.0);
    expect(plans.size() == 3, "quantize: one plan per content");
    expect(plans.size() == 3 && plans[0].hasChanges() && planIsWellFormed(plans[0])
               && near(plannedTimeline(plans[0], a.projection, 1.03), 1.0)
               && near(plannedTimeline(plans[0], a.projection, 2.04), 2.0),
           "quantize: content A starts on the grid");
    expect(plans.size() == 3 && plans[1].hasChanges() && near(plannedTimeline(plans[1], b.projection, 0.48), 10.5),
           "quantize: content B (timeline offset 10 s) on the grid");
    expect(plans.size() == 3 && !plans[2].hasChanges() && plans[2].before == missing.timeGrid,
           "quantize: a content without notes plans nothing");
    expect(plans.size() == 3 && statusOf(plans[0], 0, TimingBoundary::Start) == TimingBoundaryStatus::Moved
               && outcomeFor(plans[0], 0, TimingBoundary::End) == nullptr,
           "quantize: starts only");

    const auto halfway = planQuantizeTimingAcrossContents({a}, grid025, 0.5);
    expect(near(plannedTimeline(halfway[0], a.projection, 1.03), 1.015), "quantize: strength 0.5");
    const auto none = planQuantizeTimingAcrossContents({a}, grid025, 0.0);
    expect(!none[0].hasChanges(), "quantize: strength 0 is a no-op");

    // Quantize to the lead's note starts.
    const auto toLead = planQuantizeTimingAcrossContents({a}, leadStarts, 1.0);
    expect(near(plannedTimeline(toLead[0], a.projection, 1.03), 1.1)
               && near(plannedTimeline(toLead[0], a.projection, 2.04), 2.04),
           "quantize: to lead starts, far starts untouched");

    // Already on the grid: nothing to commit.
    const std::vector<Note> onGrid{note(1.0, 1.5), note(2.0, 2.5)};
    TimingQuantizeContent c = a;
    c.notes = &onGrid;
    expect(!planQuantizeTimingAcrossContents({c}, grid025, 1.0)[0].hasChanges(), "quantize: already quantized");
}

} // namespace

int main()
{
    testSonariaMatchingAndStrength();
    testTimelineMappingAndCollection();
    testBestReferenceAcrossPlacements();
    testPitchPlans();
    testAvailability();
    testAlignBasics();
    testAlignKeepsNeighbours();
    testAlignAnchorAndReuse();
    testQuantize();
    if (failures != 0) {
        std::fprintf(stderr, "HarmonyToolsTests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("HarmonyToolsTests passed\n");
    return 0;
}
