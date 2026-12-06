// SPDX-License-Identifier: AGPL-3.0-or-later
//
// aligned() ported from Sonaria's timingalign::aligned (https://github.com/narusenia/sonaria,
// commit 8ab3aa49), Copyright (c) 2026 Narusenia and contributors, GNU AGPL v3.
// The TimeGrid planner is OpenTune's own. See TimingAlign.h and NOTICE.txt.
#include "TimingAlign.h"

#include "../TimeCoordinate.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace OpenTune::HarmonyTools {

namespace {

/** Two source times closer than this are the same point (handle reuse, protection brackets). */
constexpr double kSameSourceEpsilonSeconds = 1.0e-9;
/** A requested output time this close to the current one is no change (round-trip noise). */
constexpr double kNoChangeEpsilonSeconds = 1.0e-9;

struct WorkHandle
{
    TimeHandle handle;
    double outputBefore = 0.0;  // output in `before` (inserted handles: tauForward at insertion)
    bool original = true;
    bool mover = false;
    double target = 0.0;        // requested output (mover only)
};

struct Request
{
    std::size_t outcome = 0;
    double source = 0.0;
    double targetOutput = 0.0;
    double currentOutput = 0.0;
};

std::vector<WorkHandle>::iterator findById(std::vector<WorkHandle>& work, std::uint64_t id)
{
    return std::find_if(work.begin(), work.end(),
                        [id](const WorkHandle& w) { return w.handle.id == id; });
}

/** Index of the first handle with source > seconds. */
std::size_t upperIndex(const std::vector<WorkHandle>& work, double seconds)
{
    const auto it = std::upper_bound(work.begin(), work.end(), seconds,
                                     [](double s, const WorkHandle& w) { return s < w.handle.source_seconds; });
    return static_cast<std::size_t>(it - work.begin());
}

/** A handle at (almost) exactly `seconds`, or -1. */
int exactIndex(const std::vector<WorkHandle>& work, double seconds)
{
    const std::size_t upper = upperIndex(work, seconds);
    for (std::size_t i = upper > 0 ? upper - 1 : 0; i < work.size() && i <= upper; ++i)
        if (std::abs(work[i].handle.source_seconds - seconds) <= kSameSourceEpsilonSeconds)
            return static_cast<int>(i);
    return -1;
}

/** The nearest handle closer than the minimum source spacing to `seconds`, or -1 (a new handle fits). */
int nearestConflict(const std::vector<WorkHandle>& work, double seconds)
{
    int best = -1;
    double bestDistance = std::numeric_limits<double>::infinity();
    const std::size_t upper = upperIndex(work, seconds);
    // Sources are >= 150 ms apart, so only the two neighbours can conflict.
    for (std::size_t i = upper > 0 ? upper - 1 : 0; i < work.size() && i <= upper; ++i) {
        const double s = work[i].handle.source_seconds;
        if (TimeGridSnapshot::hasMinimumSourceSpacing(std::min(s, seconds), std::max(s, seconds)))
            continue;
        const double distance = std::abs(s - seconds);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = static_cast<int>(i);
        }
    }
    return best;
}

std::uint64_t maxHandleId(const std::vector<WorkHandle>& work)
{
    std::uint64_t id = 0;
    for (const auto& w : work)
        id = std::max(id, w.handle.id);
    return id;
}

/** Inserts a fixed handle at `source` with its current output; returns its id. */
std::uint64_t insertHandle(std::vector<WorkHandle>& work, double source, double output)
{
    WorkHandle inserted;
    inserted.handle.id = maxHandleId(work) + 1;
    inserted.handle.source_seconds = source;
    inserted.handle.output_seconds = output;
    inserted.handle.kind = HandleKind::UserAdded;
    inserted.handle.confidence = Confidence::Default;
    inserted.outputBefore = output;
    inserted.original = false;
    work.insert(work.begin() + static_cast<std::ptrdiff_t>(upperIndex(work, source)), inserted);
    return inserted.handle.id;
}

bool insideClip(double source, double total)
{
    return source > 0.0 && source < total;
}

/** Bit-exact equality (a handle output either changed or it did not). */
bool sameValue(double a, double b)
{
    return !(a < b) && !(b < a);
}

} // namespace

TimelineSpan aligned(TimelineSpan own, TimelineSpan reference, double strength) noexcept
{
    strength = std::clamp(strength, 0.0, 1.0);
    return {own.startSeconds + strength * (reference.startSeconds - own.startSeconds),
            own.endSeconds + strength * (reference.endSeconds - own.endSeconds)};
}

TimeGridBoundaryPlan planTimeGridBoundaryTargets(const std::vector<Note>& notes,
                                                 const std::shared_ptr<const TimeGridSnapshot>& grid,
                                                 const ContentTimelineProjection& projection,
                                                 const std::vector<TimingBoundaryTarget>& targets,
                                                 const TimeGridBoundaryOptions& options)
{
    TimeGridBoundaryPlan plan;
    plan.before = grid;

    // Outcomes in request order: per target its start, then its end.
    std::vector<Request> starts;
    std::vector<Request> ends;
    std::set<std::size_t> selectedNotes;
    const bool gridUsable = grid != nullptr && !grid->empty() && projection.isValid();
    const ContentTimelineMapping mapping{grid.get(), projection};
    const double total = gridUsable ? grid->totalDurationSeconds() : 0.0;

    const auto addRequest = [&](const TimingBoundaryTarget& target, TimingBoundary boundary,
                                double requestedTimeline) {
        TimingBoundaryOutcome outcome;
        outcome.noteIndex = target.noteIndex;
        outcome.boundary = boundary;
        outcome.requestedTimelineSeconds = requestedTimeline;
        outcome.status = TimingBoundaryStatus::InvalidInput;
        const std::size_t index = plan.boundaries.size();
        plan.boundaries.push_back(outcome);

        if (!gridUsable || target.noteIndex >= notes.size() || !std::isfinite(requestedTimeline))
            return;
        const auto& note = notes[target.noteIndex];
        const double source = boundary == TimingBoundary::Start ? note.startTime : note.endTime;
        if (!std::isfinite(source) || source < 0.0 || source > total)
            return;
        Request request;
        request.outcome = index;
        request.source = source;
        request.currentOutput = grid->tauForward(source);
        request.targetOutput = mapping.timelineToOutput(requestedTimeline);
        if (!std::isfinite(request.targetOutput))
            return;
        (boundary == TimingBoundary::Start ? starts : ends).push_back(request);
    };

    for (const auto& target : targets) {
        selectedNotes.insert(target.noteIndex);
        if (target.startTimelineSeconds)
            addRequest(target, TimingBoundary::Start, *target.startTimelineSeconds);
        if (target.endTimelineSeconds)
            addRequest(target, TimingBoundary::End, *target.endTimelineSeconds);
    }

    const auto finishPlannedTimes = [&](const TimeGridSnapshot* plannedGrid) {
        const ContentTimelineMapping planned{plannedGrid, projection};
        for (auto& outcome : plan.boundaries) {
            if (outcome.noteIndex >= notes.size() || !projection.isValid()) {
                outcome.plannedTimelineSeconds = outcome.requestedTimelineSeconds;
                continue;
            }
            const auto& note = notes[outcome.noteIndex];
            outcome.plannedTimelineSeconds = planned.sourceToTimeline(
                outcome.boundary == TimingBoundary::Start ? note.startTime : note.endTime);
        }
    };

    if (!gridUsable) {
        finishPlannedTimes(grid.get());
        return plan;
    }

    std::vector<WorkHandle> work;
    work.reserve(grid->handles().size() + 2 * (starts.size() + ends.size()) + 4);
    for (const auto& handle : grid->handles()) {
        WorkHandle w;
        w.handle = handle;
        w.outputBefore = handle.output_seconds;
        work.push_back(w);
    }

    // 1. Give each requested boundary a handle: starts first, each group in source order.
    const auto bySource = [](const Request& a, const Request& b) { return a.source < b.source; };
    std::stable_sort(starts.begin(), starts.end(), bySource);
    std::stable_sort(ends.begin(), ends.end(), bySource);

    const auto claim = [&](const Request& request) {
        auto& outcome = plan.boundaries[request.outcome];
        if (std::abs(request.targetOutput - request.currentOutput) <= kNoChangeEpsilonSeconds) {
            outcome.status = TimingBoundaryStatus::Unchanged;
            return;
        }
        const int exact = exactIndex(work, request.source);
        if (exact >= 0) {
            auto& w = work[static_cast<std::size_t>(exact)];
            if (w.handle.isEndpoint()) {
                outcome.status = TimingBoundaryStatus::NoHandleRoom;
                return;
            }
            if (w.mover) {
                outcome.status = TimingBoundaryStatus::SharedHandle;
                return;
            }
            w.mover = true;
            w.target = request.targetOutput;
            outcome.handleId = w.handle.id;
            outcome.insertedHandle = !w.original;
            outcome.status = TimingBoundaryStatus::Moved;  // refined after clamping
            return;
        }

        const int conflict = nearestConflict(work, request.source);
        if (conflict < 0) {
            if (!insideClip(request.source, total)) {
                outcome.status = TimingBoundaryStatus::NoHandleRoom;
                return;
            }
            const auto id = insertHandle(work, request.source, request.currentOutput);
            auto it = findById(work, id);
            it->mover = true;
            it->target = request.targetOutput;
            outcome.handleId = id;
            outcome.insertedHandle = true;
            outcome.status = TimingBoundaryStatus::Moved;
            return;
        }

        auto& w = work[static_cast<std::size_t>(conflict)];
        if (w.handle.isEndpoint()) {
            outcome.status = TimingBoundaryStatus::NoHandleRoom;
            return;
        }
        if (w.mover) {
            outcome.status = TimingBoundaryStatus::SharedHandle;
            return;
        }
        if (!w.original) {
            outcome.status = TimingBoundaryStatus::NoHandleRoom;
            return;
        }
        if (!(std::abs(w.handle.source_seconds - request.source) < options.reuseNearbyHandleWithinSeconds)) {
            outcome.status = TimingBoundaryStatus::NoHandleRoom;
            return;
        }
        // The nearby handle moves by the boundary's delta.
        w.mover = true;
        w.target = w.handle.output_seconds + (request.targetOutput - request.currentOutput);
        outcome.handleId = w.handle.id;
        outcome.reusedNearbyHandle = true;
        outcome.status = TimingBoundaryStatus::Moved;
    };
    for (const auto& request : starts)
        claim(request);
    for (const auto& request : ends)
        claim(request);

    const auto demote = [&](WorkHandle& w, TimingBoundaryStatus status) {
        w.mover = false;
        for (auto& outcome : plan.boundaries)
            if (outcome.handleId == w.handle.id
                && (outcome.status == TimingBoundaryStatus::Moved
                    || outcome.status == TimingBoundaryStatus::Clamped))
                outcome.status = status;
    };

    // 2. Protect the anchor and unselected notes: a fixed pin where a mover would shift them.
    struct ProtectedPoint
    {
        double source = 0.0;
        bool hard = true;
    };
    // Hard: the anchor and unselected onsets. Soft: unselected ends, and every boundary of a
    // selected note (a boundary that is not moved - not requested, unchanged or skipped - stays
    // where it is when a pin fits; a moved boundary sits on its own handle and needs no pin).
    std::vector<ProtectedPoint> protectedPoints;
    protectedPoints.push_back({options.anchorSourceSeconds, true});
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const bool selected = selectedNotes.count(i) != 0;
        if (!selected && !options.protectUnselectedNotes)
            continue;
        protectedPoints.push_back({notes[i].startTime, !selected});
        protectedPoints.push_back({notes[i].endTime, false});
    }
    std::stable_sort(protectedPoints.begin(), protectedPoints.end(),
                     [](const ProtectedPoint& a, const ProtectedPoint& b) { return a.source < b.source; });

    for (const auto& point : protectedPoints) {
        if (!std::isfinite(point.source) || point.source < 0.0 || point.source > total)
            continue;
        // The handles whose outputs decide the point's output: the handle at it, or the segment.
        std::vector<std::size_t> bracket;
        const int exact = exactIndex(work, point.source);
        if (exact >= 0) {
            bracket.push_back(static_cast<std::size_t>(exact));
        } else {
            const std::size_t upper = upperIndex(work, point.source);
            if (upper == 0 || upper >= work.size())
                continue;
            bracket.push_back(upper - 1);
            bracket.push_back(upper);
        }
        const bool disturbed = std::any_of(bracket.begin(), bracket.end(),
                                           [&](std::size_t i) { return work[i].mover; });
        if (!disturbed)
            continue;
        if (exact < 0 && insideClip(point.source, total) && nearestConflict(work, point.source) < 0) {
            insertHandle(work, point.source, grid->tauForward(point.source));
            continue;
        }
        if (point.hard) {
            for (const auto i : bracket)
                if (work[i].mover)
                    demote(work[i], TimingBoundaryStatus::Protected);
        }
    }

    // 3. Clamp each run of movers between its fixed neighbours (30 ms output spacing, order kept).
    const double spacing = TimeGridSnapshot::kMinOutputSpacingSeconds;
    std::vector<double> outputs(work.size());
    for (std::size_t i = 0; i < work.size(); ++i)
        outputs[i] = work[i].handle.output_seconds;
    for (std::size_t i = 1; i + 1 < work.size();) {
        if (!work[i].mover) {
            ++i;
            continue;
        }
        const std::size_t first = i;
        std::size_t last = i;
        while (last + 1 < work.size() - 1 && work[last + 1].mover)
            ++last;
        const std::size_t left = first - 1;
        const std::size_t right = last + 1;
        const double leftOut = work[left].handle.output_seconds;
        const double rightOut = work[right].handle.output_seconds;
        if (rightOut - leftOut < spacing * static_cast<double>(right - left)) {
            for (std::size_t k = first; k <= last; ++k)
                demote(work[k], TimingBoundaryStatus::Unchanged);
        } else {
            double previous = leftOut;
            for (std::size_t k = first; k <= last; ++k) {
                const double lower = leftOut + spacing * static_cast<double>(k - left);
                const double upper = rightOut - spacing * static_cast<double>(right - k);
                const double t = std::max(std::clamp(work[k].target, lower, upper), previous + spacing);
                outputs[k] = t;
                previous = t;
            }
        }
        i = last + 1;
    }

    // Statuses from the clamped outputs.
    for (auto& outcome : plan.boundaries) {
        if (outcome.status != TimingBoundaryStatus::Moved)
            continue;
        const auto it = findById(work, outcome.handleId);
        const auto index = static_cast<std::size_t>(it - work.begin());
        if (!it->mover || sameValue(outputs[index], it->outputBefore))
            outcome.status = TimingBoundaryStatus::Unchanged;
        else if (std::abs(outputs[index] - it->target) > kNoChangeEpsilonSeconds)
            outcome.status = TimingBoundaryStatus::Clamped;
    }

    // 4. Drop inserted handles that nothing next to them moves (the mapping stays the same).
    for (std::size_t i = 0; i < work.size(); ++i)
        work[i].handle.output_seconds = outputs[i];
    const auto moved = [](const WorkHandle& w) { return !sameValue(w.handle.output_seconds, w.outputBefore); };
    for (std::size_t i = 1; i + 1 < work.size();) {
        if (!work[i].original && !moved(work[i]) && !moved(work[i - 1]) && !moved(work[i + 1])) {
            work.erase(work.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }

    const bool anyMoved = std::any_of(work.begin(), work.end(), moved);
    if (anyMoved) {
        std::vector<TimeHandle> handles;
        handles.reserve(work.size());
        for (const auto& w : work)
            handles.push_back(w.handle);
        plan.after = TimeGridSnapshot::makeFromHandles(std::move(handles));
    }
    if (anyMoved && plan.after == nullptr) {
        // Not expected: every step keeps the invariants. Report instead of committing.
        for (auto& outcome : plan.boundaries)
            if (outcome.status == TimingBoundaryStatus::Moved || outcome.status == TimingBoundaryStatus::Clamped)
                outcome.status = TimingBoundaryStatus::NoHandleRoom;
    }
    if (plan.after != nullptr) {
        for (const auto& w : work) {
            if (moved(w))
                plan.moves.push_back({w.handle.id, w.handle.output_seconds});
            if (!w.original)
                plan.insertedHandleIds.push_back(w.handle.id);
        }
    }
    // Outcomes name only handles that exist in the planned grid (or in `before` without a plan).
    for (auto& outcome : plan.boundaries) {
        const bool kept = plan.after != nullptr
            ? std::find(plan.insertedHandleIds.begin(), plan.insertedHandleIds.end(), outcome.handleId)
                  != plan.insertedHandleIds.end()
            : false;
        if (outcome.insertedHandle && !kept) {
            outcome.handleId = 0;
            outcome.insertedHandle = false;
        }
    }

    finishPlannedTimes(plan.after != nullptr ? plan.after.get() : grid.get());
    return plan;
}

namespace {

std::vector<std::size_t> uniqueIndices(std::vector<std::size_t> indices)
{
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    return indices;
}

} // namespace

TimingAlignPlan planAlignTimingToReference(const std::vector<Note>& notes,
                                           const std::vector<std::size_t>& selectedNoteIndices,
                                           const std::shared_ptr<const TimeGridSnapshot>& grid,
                                           const ContentTimelineProjection& projection,
                                           const std::vector<TimelineNote>& references,
                                           const TimingAlignOptions& options)
{
    TimingAlignPlan result;
    const ContentTimelineMapping mapping{grid.get(), projection};
    std::vector<TimingBoundaryTarget> targets;
    for (const auto index : uniqueIndices(selectedNoteIndices)) {
        if (index >= notes.size()) {
            result.notesWithoutReference.push_back(index);
            continue;
        }
        const auto own = noteTimelineSpan(notes[index], mapping);
        const int match = bestReference(own, references);
        if (match < 0) {
            result.notesWithoutReference.push_back(index);
            continue;
        }
        const auto& reference = references[static_cast<std::size_t>(match)];
        const auto moved = aligned(own, reference.span, options.strength);
        TimingBoundaryTarget target;
        target.noteIndex = index;
        target.startTimelineSeconds = moved.startSeconds;
        if (options.alignEnds)
            target.endTimelineSeconds = moved.endSeconds;
        targets.push_back(target);
        result.matches.emplace_back(index, static_cast<std::size_t>(match));
    }
    result.grid = planTimeGridBoundaryTargets(notes, grid, projection, targets, options.grid);
    return result;
}

TimingQuantizeGrid TimingQuantizeGrid::secondsGrid(double stepSeconds, double originSeconds,
                                                   double maxDistanceSeconds)
{
    TimingQuantizeGrid grid;
    grid.kind = Kind::SecondsGrid;
    grid.stepSeconds = stepSeconds;
    grid.originSeconds = originSeconds;
    grid.maxDistanceSeconds = maxDistanceSeconds;
    return grid;
}

TimingQuantizeGrid TimingQuantizeGrid::referenceStarts(std::vector<double> startsSeconds,
                                                       double maxDistanceSeconds)
{
    TimingQuantizeGrid grid;
    grid.kind = Kind::ReferenceStarts;
    grid.referenceStartsSeconds = std::move(startsSeconds);
    grid.maxDistanceSeconds = maxDistanceSeconds;
    return grid;
}

std::vector<double> referenceStartsOf(const std::vector<TimelineNote>& notes)
{
    std::vector<double> starts;
    starts.reserve(notes.size());
    for (const auto& note : notes)
        starts.push_back(note.span.startSeconds);
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    return starts;
}

std::optional<double> quantizeTimelineSeconds(double timelineSeconds, const TimingQuantizeGrid& grid)
{
    if (!std::isfinite(timelineSeconds))
        return std::nullopt;
    std::optional<double> snapped;
    if (grid.kind == TimingQuantizeGrid::Kind::SecondsGrid) {
        if (!(grid.stepSeconds > 0.0) || !std::isfinite(grid.stepSeconds) || !std::isfinite(grid.originSeconds))
            return std::nullopt;
        snapped = TimeCoordinate::stepsToSeconds(
            TimeCoordinate::stepIndexNearest(timelineSeconds, grid.stepSeconds, grid.originSeconds),
            grid.stepSeconds, grid.originSeconds);
    } else {
        double bestDistance = std::numeric_limits<double>::infinity();
        for (const double start : grid.referenceStartsSeconds) {
            if (!std::isfinite(start))
                continue;
            const double distance = std::abs(start - timelineSeconds);
            if (distance < bestDistance || (sameValue(distance, bestDistance) && snapped && start < *snapped)) {
                bestDistance = distance;
                snapped = start;
            }
        }
    }
    if (snapped && grid.maxDistanceSeconds > 0.0
        && std::abs(*snapped - timelineSeconds) > grid.maxDistanceSeconds)
        return std::nullopt;
    return snapped;
}

std::vector<TimeGridBoundaryPlan> planQuantizeTimingAcrossContents(
    const std::vector<TimingQuantizeContent>& contents,
    const TimingQuantizeGrid& quantizeGrid,
    double strength)
{
    strength = std::clamp(strength, 0.0, 1.0);
    std::vector<TimeGridBoundaryPlan> plans;
    plans.reserve(contents.size());
    for (const auto& content : contents) {
        if (content.notes == nullptr) {
            TimeGridBoundaryPlan empty;
            empty.before = content.timeGrid;
            plans.push_back(std::move(empty));
            continue;
        }
        const auto& notes = *content.notes;
        const ContentTimelineMapping mapping{content.timeGrid.get(), content.projection};
        std::vector<TimingBoundaryTarget> targets;
        for (const auto index : uniqueIndices(content.selectedNoteIndices)) {
            if (index >= notes.size())
                continue;
            const double start = mapping.sourceToTimeline(notes[index].startTime);
            const auto snapped = quantizeTimelineSeconds(start, quantizeGrid);
            if (!snapped)
                continue;
            TimingBoundaryTarget target;
            target.noteIndex = index;
            target.startTimelineSeconds = start + strength * (*snapped - start);
            targets.push_back(target);
        }
        plans.push_back(planTimeGridBoundaryTargets(notes, content.timeGrid, content.projection,
                                                    targets, content.grid));
    }
    return plans;
}

} // namespace OpenTune::HarmonyTools
