// SPDX-License-Identifier: AGPL-3.0-or-later
#include "HarmonyCommands.h"

#include "../LocalizationManager.h"
#include "../TimeCoordinate.h"
#include "../TuningConfig.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace OpenTune::HarmonyTools {

ContentTimelineProjection standalonePlacementProjection(double timelineStartSeconds,
                                                        double durationSeconds,
                                                        double clipInSeconds,
                                                        const EditableContentSnapshot& snapshot) noexcept
{
    ContentTimelineProjection projection;
    projection.timelineStartSeconds = timelineStartSeconds;
    projection.timelineDurationSeconds = durationSeconds;
    projection.contentStartSeconds =
        snapshot.timeGrid != nullptr ? snapshot.timeGrid->tauForward(clipInSeconds) : clipInSeconds;
    projection.contentDurationSeconds = durationSeconds;
    return projection;
}

double placementAnchorSourceSeconds(const HarmonyPlacedContent& content) noexcept
{
    if (content.snapshot == nullptr || content.snapshot->timeGrid == nullptr)
        return content.projection.contentStartSeconds;
    return content.snapshot->timeGrid->tauInverse(content.projection.contentStartSeconds);
}

std::vector<std::size_t> resolveHarmonySelection(const std::vector<Note>& notes,
                                                 const std::optional<std::vector<std::size_t>>& selection)
{
    if (selection.has_value() && !selection->empty())
        return *selection;
    std::vector<std::size_t> all(notes.size());
    std::iota(all.begin(), all.end(), std::size_t{0});
    return all;
}

std::vector<TimelineNote> collectReferenceNotes(const std::vector<HarmonyPlacedContent>& references)
{
    std::vector<TimelineNote> notes;
    for (std::size_t i = 0; i < references.size(); ++i) {
        if (!references[i].isValid())
            continue;
        auto contentNotes = collectTimelineNotes(*references[i].snapshot, references[i].projection, i);
        notes.insert(notes.end(), contentNotes.begin(), contentNotes.end());
    }
    return notes;
}

const char* harmonyCommandStatusName(HarmonyCommandStatus status) noexcept
{
    switch (status) {
        case HarmonyCommandStatus::Committed: return "committed";
        case HarmonyCommandStatus::NoChange: return "noChange";
        case HarmonyCommandStatus::NoNotes: return "noNotes";
        case HarmonyCommandStatus::NoReference: return "noReference";
        case HarmonyCommandStatus::Unavailable: return "unavailable";
        case HarmonyCommandStatus::InvalidContent: return "invalidContent";
        case HarmonyCommandStatus::StaleContent: return "staleContent";
        case HarmonyCommandStatus::CommitFailed: return "commitFailed";
    }
    return "unknown";
}

juce::String harmonyToolDescription(HarmonyTool tool)
{
    switch (tool) {
        case HarmonyTool::ShiftByScaleDegree: return LOC_RAW("Shift by scale degree");
        case HarmonyTool::CopyPitchFromReference: return LOC_RAW("Copy pitch from reference");
        case HarmonyTool::AlignTimingToReference: return LOC_RAW("Align timing to reference");
        case HarmonyTool::QuantizeTimingAcrossContents: return LOC_RAW("Quantize timing across tracks");
    }
    return LOC_RAW("Harmony");
}

HarmonySkipCounts countSkipped(const NotePitchShiftPlan& plan) noexcept
{
    HarmonySkipCounts counts;
    for (const auto& skipped : plan.skipped) {
        switch (skipped.reason) {
            case HarmonySkipReason::NoPitch: ++counts.noPitch; break;
            case HarmonySkipReason::NoOverlappingReference: ++counts.noOverlappingReference; break;
            case HarmonySkipReason::InvalidIndex: ++counts.invalidIndex; break;
        }
    }
    return counts;
}

// ---------------------------------------------------------------------------------------------
// Pitch tools
// ---------------------------------------------------------------------------------------------

HarmonyPitchCommandResult commitNotePitchShiftPlan(ContentEditCommands& commands,
                                                   ContentKey key,
                                                   const EditableContentSnapshot& snapshot,
                                                   NotePitchShiftPlan plan,
                                                   const HarmonyPitchCommandOptions& options)
{
    HarmonyPitchCommandResult result;
    result.plannedNotes = snapshot.notes;
    ContentNoteValueEditRequest request;
    for (const auto& shift : plan.shifts) {
        if (shift.outOfScale)
            ++result.outOfScaleCount;
        ContentNoteValueEdit edit;
        edit.kind = ContentNoteValueEdit::Kind::ShiftCents;
        edit.position = shift.noteIndex;
        edit.deltaCents = shift.deltaCents;
        request.edits.push_back(edit);
    }
    result.plan = std::move(plan);
    if (!key.isValid()) {
        result.status = HarmonyCommandStatus::InvalidContent;
        return result;
    }

    auto valuePlan = commands.planNoteValueEdit(snapshot.notes, request);
    std::sort(valuePlan.changedPositions.begin(), valuePlan.changedPositions.end());
    valuePlan.changedPositions.erase(
        std::unique(valuePlan.changedPositions.begin(), valuePlan.changedPositions.end()),
        valuePlan.changedPositions.end());
    if (valuePlan.changedPositions.empty()) {
        result.status = HarmonyCommandStatus::NoChange;
        return result;
    }
    result.plannedNotes = valuePlan.notes;
    result.changedNoteIndices = valuePlan.changedPositions;

    // N = the changed notes' spans (a pitch edit never moves a note in time).
    std::vector<NoteRangeSeconds> noteRanges;
    noteRanges.reserve(valuePlan.changedPositions.size());
    for (const auto position : valuePlan.changedPositions)
        noteRanges.push_back({snapshot.notes[position].startTime, snapshot.notes[position].endTime});

    // W = each changed note's own frame body; the correction is rebuilt per range as a pitch drag does.
    std::vector<F0FrameRange> frameRanges;
    if (snapshot.pitchCurve != nullptr)
        frameRanges = ContentEditCommands::noteFrameRanges(*snapshot.pitchCurve, valuePlan.notes,
                                                           valuePlan.changedPositions);

    std::vector<PitchCorrectionSegment> segments;
    std::vector<ContentEditRangeFrames> writes;
    std::vector<int> joinAt;
    if (!frameRanges.empty()) {
        auto correction = ContentEditCommands::planNoteCorrectionInRanges(
            snapshot, valuePlan.notes, frameRanges, noteRanges, options.correctionParams);
        if (!correction) {
            result.status = HarmonyCommandStatus::CommitFailed;
            return result;
        }
        segments = std::move(correction->segments);
        for (const auto& write : correction->writes)
            writes.push_back({write.startFrame, write.endFrameExclusive});
        noteRanges = std::move(correction->noteRanges);
        joinAt = std::move(correction->joinAt);
    }
    // Notes without frames (no curve, or frame-empty short notes) commit as a pure note edit over N.

    if (options.dryRun) {
        result.status = HarmonyCommandStatus::Committed;
        return result;
    }
    result.commit = commands.commitNotesAndSegmentsUndoableInRanges(
        key, valuePlan.notes, std::move(segments), writes, std::move(noteRanges), options.description,
        std::move(joinAt));
    result.status = result.commit.snapshot != nullptr ? HarmonyCommandStatus::Committed
                                                      : HarmonyCommandStatus::CommitFailed;
    return result;
}

HarmonyPitchCommandResult shiftNotesByScaleSteps(ContentEditCommands& commands,
                                                 ContentKey key,
                                                 const EditableContentSnapshot& snapshot,
                                                 const std::optional<std::vector<std::size_t>>& selection,
                                                 ScaleStepShift shift,
                                                 const ScaleSnapConfig& scale,
                                                 const HarmonyPitchCommandOptions& options)
{
    if (snapshot.notes.empty()) {
        HarmonyPitchCommandResult result;
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }
    auto plan = planScaleDegreeShift(snapshot.notes, resolveHarmonySelection(snapshot.notes, selection), shift,
                                     scale, TuningConfig::currentTuningHz());
    return commitNotePitchShiftPlan(commands, key, snapshot, std::move(plan), options);
}

HarmonyPitchCommandResult copyPitchFromReference(ContentEditCommands& commands,
                                                 const HarmonyPlacedContent& target,
                                                 const std::optional<std::vector<std::size_t>>& selection,
                                                 const std::vector<HarmonyPlacedContent>& references,
                                                 const ScaleSnapConfig& scale,
                                                 const CopyPitchOptions& copy,
                                                 const HarmonyPitchCommandOptions& options)
{
    HarmonyPitchCommandResult result;
    if (!target.isValid()) {
        result.status = HarmonyCommandStatus::InvalidContent;
        return result;
    }
    result.plannedNotes = target.snapshot->notes;
    if (target.snapshot->notes.empty()) {
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }
    const auto referenceNotes = collectReferenceNotes(references);
    if (referenceNotes.empty()) {
        result.status = HarmonyCommandStatus::NoReference;
        return result;
    }
    const auto& snapshot = *target.snapshot;
    auto plan = planCopyPitchFromReference(snapshot.notes, resolveHarmonySelection(snapshot.notes, selection),
                                           makeContentTimelineMapping(snapshot, target.projection),
                                           referenceNotes, scale, TuningConfig::currentTuningHz(), copy);
    return commitNotePitchShiftPlan(commands, target.key, snapshot, std::move(plan), options);
}

// ---------------------------------------------------------------------------------------------
// Timing tools
// ---------------------------------------------------------------------------------------------

HarmonyAlignCommandResult alignTimingToReference(ContentEditCommands& commands,
                                                 const HarmonyPlacedContent& target,
                                                 const std::optional<std::vector<std::size_t>>& selection,
                                                 const std::vector<HarmonyPlacedContent>& references,
                                                 double strength,
                                                 bool alignEnds,
                                                 const HarmonyTimingCommandOptions& options)
{
    HarmonyAlignCommandResult result;
    if (!target.isValid()) {
        result.status = HarmonyCommandStatus::InvalidContent;
        return result;
    }
    if (!isHarmonyToolAvailable(HarmonyTool::AlignTimingToReference, target.key.domainKind)) {
        result.status = HarmonyCommandStatus::Unavailable;
        return result;
    }
    const auto& snapshot = *target.snapshot;
    if (snapshot.notes.empty()) {
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }
    const auto referenceNotes = collectReferenceNotes(references);
    if (referenceNotes.empty()) {
        result.status = HarmonyCommandStatus::NoReference;
        return result;
    }
    TimingAlignOptions align;
    align.strength = strength;
    align.alignEnds = alignEnds;
    align.grid.anchorSourceSeconds = placementAnchorSourceSeconds(target);
    result.plan = planAlignTimingToReference(snapshot.notes, resolveHarmonySelection(snapshot.notes, selection),
                                             snapshot.timeGrid, target.projection, referenceNotes, align);
    if (!result.plan.grid.hasChanges()) {
        result.status = HarmonyCommandStatus::NoChange;
        return result;
    }
    if (options.dryRun) {
        result.status = HarmonyCommandStatus::Committed;
        return result;
    }
    result.undoAction = commands.commitTimeGridEdit(target.key, result.plan.grid.before, result.plan.grid.after,
                                                    options.description);
    result.status = result.undoAction != nullptr ? HarmonyCommandStatus::Committed
                                                 : HarmonyCommandStatus::CommitFailed;
    return result;
}

HarmonyQuantizeCommandResult quantizeTimingAcrossContents(ContentEditCommands& commands,
                                                          const std::vector<HarmonyQuantizeTarget>& targets,
                                                          const TimingQuantizeGrid& grid,
                                                          double strength,
                                                          const HarmonyTimingCommandOptions& options)
{
    HarmonyQuantizeCommandResult result;
    if (targets.empty()) {
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }
    std::vector<TimingQuantizeContent> contents;
    contents.reserve(targets.size());
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto& target = targets[i].content;
        result.failedIndex = i;
        if (!target.isValid()) {
            result.status = HarmonyCommandStatus::InvalidContent;
            return result;
        }
        if (!isHarmonyToolAvailable(HarmonyTool::QuantizeTimingAcrossContents, target.key.domainKind)) {
            result.status = HarmonyCommandStatus::Unavailable;
            return result;
        }
        for (std::size_t j = 0; j < i; ++j)
            if (targets[j].content.key == target.key) {
                result.status = HarmonyCommandStatus::InvalidContent;
                return result;
            }
        TimingQuantizeContent content;
        content.notes = &target.snapshot->notes;
        content.timeGrid = target.snapshot->timeGrid;
        content.projection = target.projection;
        content.selectedNoteIndices = resolveHarmonySelection(target.snapshot->notes, targets[i].selection);
        content.grid.anchorSourceSeconds = placementAnchorSourceSeconds(target);
        contents.push_back(std::move(content));
    }
    result.failedIndex = 0;
    const bool anyNotes = std::any_of(targets.begin(), targets.end(), [](const HarmonyQuantizeTarget& target) {
        return !target.content.snapshot->notes.empty();
    });
    if (!anyNotes) {
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }

    result.plans = planQuantizeTimingAcrossContents(contents, grid, strength);
    std::vector<ContentTimeGridEditEntry> entries;
    for (std::size_t i = 0; i < result.plans.size(); ++i)
        if (result.plans[i].hasChanges())
            entries.push_back({targets[i].content.key, result.plans[i].before, result.plans[i].after});
    result.changedContentCount = entries.size();
    if (entries.empty()) {
        result.status = HarmonyCommandStatus::NoChange;
        return result;
    }
    if (options.dryRun) {
        result.status = HarmonyCommandStatus::Committed;
        return result;
    }
    // Entry order follows target order; map a failing entry back to its target.
    std::vector<std::size_t> entryTargets;
    for (std::size_t i = 0; i < result.plans.size(); ++i)
        if (result.plans[i].hasChanges())
            entryTargets.push_back(i);
    result.commit = commands.commitTimeGridEditsUndoable(std::move(entries), options.description);
    using CommitStatus = ContentTimeGridMultiCommitResult::Status;
    switch (result.commit.status) {
        case CommitStatus::Committed:
            result.status = HarmonyCommandStatus::Committed;
            break;
        case CommitStatus::NothingToCommit:
            result.status = HarmonyCommandStatus::NoChange;
            break;
        case CommitStatus::StaleGrid:
            result.status = HarmonyCommandStatus::StaleContent;
            break;
        case CommitStatus::InvalidRequest:
        case CommitStatus::CommitFailed:
            result.status = HarmonyCommandStatus::CommitFailed;
            break;
    }
    if (!result.committed() && result.commit.failedIndex < entryTargets.size())
        result.failedIndex = entryTargets[result.commit.failedIndex];
    return result;
}

double harmonyGridStepSeconds(HarmonyGridDivision division, double bpm) noexcept
{
    if (!(bpm > 0.0))
        return 0.0;
    switch (division) {
        case HarmonyGridDivision::Sixteenth: return TimeCoordinate::sixteenthNoteSecondsFor(bpm);
        case HarmonyGridDivision::Bar: return TimeCoordinate::wholeNoteSecondsFor(bpm);
        case HarmonyGridDivision::Second: return 1.0;
    }
    return 0.0;
}

} // namespace OpenTune::HarmonyTools
