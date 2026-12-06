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

// ---------------------------------------------------------------------------------------------
// Cross-track selections
// ---------------------------------------------------------------------------------------------

namespace {

std::size_t indexOfKey(const std::vector<HarmonyPitchTarget>& targets, ContentKey key) noexcept
{
    for (std::size_t i = 0; i < targets.size(); ++i)
        if (targets[i].content.key == key)
            return i;
    return 0;
}

/** Validates the targets: valid content, unique keys. False sets status/failedIndex. */
bool checkPitchTargets(const std::vector<HarmonyPitchTarget>& targets, HarmonyMultiPitchCommandResult& result)
{
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto& content = targets[i].content;
        bool duplicate = false;
        for (std::size_t j = 0; j < i; ++j)
            duplicate = duplicate || targets[j].content.key == content.key;
        if (!content.key.isValid() || content.snapshot == nullptr || duplicate) {
            result.status = HarmonyCommandStatus::InvalidContent;
            result.failedIndex = i;
            return false;
        }
    }
    return true;
}

/** Commits every target's plan (ShiftCents per note) as one MultiContentNoteEdit pitch-target edit. */
HarmonyMultiPitchCommandResult commitPitchPlansAcrossContents(ContentEditCommands& commands,
                                                              const std::vector<HarmonyPitchTarget>& targets,
                                                              std::vector<NotePitchShiftPlan> plans,
                                                              const HarmonyPitchCommandOptions& options)
{
    HarmonyMultiPitchCommandResult result;
    std::vector<MultiContentPitchTarget> pitchTargets;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto& snapshot = *targets[i].content.snapshot;
        HarmonyMultiPitchCommandResult::Content content;
        content.key = targets[i].content.key;
        for (const auto& shift : plans[i].shifts) {
            if (shift.outOfScale)
                ++content.outOfScaleCount;
            if (std::abs(shift.deltaCents) < 1.0e-9 || shift.noteIndex >= snapshot.notes.size())
                continue;
            MultiContentPitchTarget target;
            target.key = content.key;
            target.noteIndex = static_cast<int>(shift.noteIndex);
            target.expectedNotesRevision = snapshot.notesRevision;
            target.kind = MultiContentPitchTarget::Kind::ShiftCents;
            target.value = shift.deltaCents;
            pitchTargets.push_back(target);
        }
        const auto skipped = countSkipped(plans[i]);
        result.skipped.noPitch += skipped.noPitch;
        result.skipped.noOverlappingReference += skipped.noOverlappingReference;
        result.skipped.invalidIndex += skipped.invalidIndex;
        result.outOfScaleCount += content.outOfScaleCount;
        content.plan = std::move(plans[i]);
        result.contents.push_back(std::move(content));
    }
    if (pitchTargets.empty()) {
        result.status = HarmonyCommandStatus::NoChange;
        return result;
    }

    MultiContentNoteEdit edit(commands);
    const auto plan = edit.planPitchTargets(pitchTargets, options.correctionParams);
    using Status = MultiContentEditStatus;
    const auto failWith = [&](HarmonyCommandStatus status, ContentKey key) {
        result.status = status;
        result.failedIndex = indexOfKey(targets, key);
        return result;
    };
    switch (plan.status) {
        case Status::Ready: break;
        case Status::NoChange:
        case Status::NoTarget: result.status = HarmonyCommandStatus::NoChange; return result;
        case Status::StaleRevision: return failWith(HarmonyCommandStatus::StaleContent, plan.failedKey);
        case Status::InvalidSelection:
        case Status::MissingContent: return failWith(HarmonyCommandStatus::InvalidContent, plan.failedKey);
        case Status::Applied:
        case Status::Unsupported:
        case Status::CommitFailed: return failWith(HarmonyCommandStatus::CommitFailed, plan.failedKey);
    }

    // Changed notes per key, from the plan (a pitch edit never moves or reorders notes).
    for (const auto& keyPlan : plan.keys) {
        auto& content = result.contents[indexOfKey(targets, keyPlan.key)];
        if (!keyPlan.changed || keyPlan.before == nullptr)
            continue;
        const auto& before = keyPlan.before->notes;
        for (std::size_t n = 0; n < before.size() && n < keyPlan.afterNotes.size(); ++n)
            if (std::abs(before[n].pitch - keyPlan.afterNotes[n].pitch) > 1.0e-6f
                || std::abs(before[n].pitchOffset - keyPlan.afterNotes[n].pitchOffset) > 1.0e-6f)
                content.changedNoteIndices.push_back(n);
        if (!content.changedNoteIndices.empty())
            ++result.changedContentCount;
        result.changedNoteCount += content.changedNoteIndices.size();
    }
    if (result.changedNoteCount == 0) {
        result.status = HarmonyCommandStatus::NoChange;
        return result;
    }
    if (options.dryRun) {
        result.status = HarmonyCommandStatus::Committed;
        return result;
    }
    result.commit = edit.commit(plan, options.description);
    switch (result.commit.status) {
        case Status::Applied: result.status = HarmonyCommandStatus::Committed; break;
        case Status::NoChange:
        case Status::NoTarget: result.status = HarmonyCommandStatus::NoChange; break;
        case Status::StaleRevision: return failWith(HarmonyCommandStatus::StaleContent, result.commit.failedKey);
        case Status::InvalidSelection:
        case Status::MissingContent: return failWith(HarmonyCommandStatus::InvalidContent, result.commit.failedKey);
        case Status::Ready:
        case Status::Unsupported:
        case Status::CommitFailed: return failWith(HarmonyCommandStatus::CommitFailed, result.commit.failedKey);
    }
    return result;
}

} // namespace

HarmonyMultiPitchCommandResult shiftNotesByScaleStepsAcrossContents(ContentEditCommands& commands,
                                                                    const std::vector<HarmonyPitchTarget>& targets,
                                                                    ScaleStepShift shift,
                                                                    const HarmonyPitchCommandOptions& options)
{
    HarmonyMultiPitchCommandResult result;
    if (!checkPitchTargets(targets, result))
        return result;
    const float tuningHz = TuningConfig::currentTuningHz();
    std::vector<NotePitchShiftPlan> plans;
    bool anyNotes = false;
    for (const auto& target : targets) {
        anyNotes = anyNotes || (!target.selection.empty() && !target.content.snapshot->notes.empty());
        plans.push_back(target.selection.empty()
                            ? NotePitchShiftPlan{}
                            : planScaleDegreeShift(target.content.snapshot->notes, target.selection, shift,
                                                   target.scale, tuningHz));
    }
    if (!anyNotes) {
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }
    return commitPitchPlansAcrossContents(commands, targets, std::move(plans), options);
}

HarmonyMultiPitchCommandResult copyPitchFromReferenceAcrossContents(
    ContentEditCommands& commands,
    const std::vector<HarmonyPitchTarget>& targets,
    const std::vector<HarmonyPlacedContent>& references,
    const CopyPitchOptions& copy,
    const HarmonyPitchCommandOptions& options)
{
    HarmonyMultiPitchCommandResult result;
    if (!checkPitchTargets(targets, result))
        return result;
    for (std::size_t i = 0; i < targets.size(); ++i)
        if (!targets[i].content.projection.isValid()) {
            result.status = HarmonyCommandStatus::InvalidContent;
            result.failedIndex = i;
            return result;
        }
    bool anyNotes = false;
    for (const auto& target : targets)
        anyNotes = anyNotes || (!target.selection.empty() && !target.content.snapshot->notes.empty());
    if (!anyNotes) {
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }
    const auto referenceNotes = collectReferenceNotes(references);
    if (referenceNotes.empty()) {
        result.status = HarmonyCommandStatus::NoReference;
        return result;
    }
    const float tuningHz = TuningConfig::currentTuningHz();
    std::vector<NotePitchShiftPlan> plans;
    for (const auto& target : targets) {
        const auto& snapshot = *target.content.snapshot;
        plans.push_back(target.selection.empty()
                            ? NotePitchShiftPlan{}
                            : planCopyPitchFromReference(snapshot.notes, target.selection,
                                                         makeContentTimelineMapping(snapshot, target.content.projection),
                                                         referenceNotes, target.scale, tuningHz, copy));
    }
    return commitPitchPlansAcrossContents(commands, targets, std::move(plans), options);
}

HarmonyMultiAlignCommandResult alignTimingToReferenceAcrossContents(
    ContentEditCommands& commands,
    const std::vector<HarmonyQuantizeTarget>& targets,
    const std::vector<HarmonyPlacedContent>& references,
    double strength,
    bool alignEnds,
    const HarmonyTimingCommandOptions& options)
{
    HarmonyMultiAlignCommandResult result;
    if (targets.empty()) {
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto& target = targets[i].content;
        result.failedIndex = i;
        if (!target.isValid()) {
            result.status = HarmonyCommandStatus::InvalidContent;
            return result;
        }
        if (!isHarmonyToolAvailable(HarmonyTool::AlignTimingToReference, target.key.domainKind)) {
            result.status = HarmonyCommandStatus::Unavailable;
            return result;
        }
        for (std::size_t j = 0; j < i; ++j)
            if (targets[j].content.key == target.key) {
                result.status = HarmonyCommandStatus::InvalidContent;
                return result;
            }
    }
    result.failedIndex = 0;
    if (std::none_of(targets.begin(), targets.end(),
                     [](const HarmonyQuantizeTarget& target) { return !target.content.snapshot->notes.empty(); })) {
        result.status = HarmonyCommandStatus::NoNotes;
        return result;
    }
    const auto referenceNotes = collectReferenceNotes(references);
    if (referenceNotes.empty()) {
        result.status = HarmonyCommandStatus::NoReference;
        return result;
    }

    std::vector<ContentTimeGridEditEntry> entries;
    std::vector<std::size_t> entryTargets;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto& target = targets[i].content;
        const auto& snapshot = *target.snapshot;
        TimingAlignOptions align;
        align.strength = strength;
        align.alignEnds = alignEnds;
        align.grid.anchorSourceSeconds = placementAnchorSourceSeconds(target);
        auto plan = snapshot.notes.empty()
            ? TimingAlignPlan{}
            : planAlignTimingToReference(snapshot.notes, resolveHarmonySelection(snapshot.notes, targets[i].selection),
                                         snapshot.timeGrid, target.projection, referenceNotes, align);
        result.notesWithoutReference += plan.notesWithoutReference.size();
        if (plan.grid.hasChanges()) {
            entries.push_back({target.key, plan.grid.before, plan.grid.after});
            entryTargets.push_back(i);
        }
        result.plans.push_back(std::move(plan));
    }
    result.changedContentCount = entries.size();
    if (entries.empty()) {
        result.status = HarmonyCommandStatus::NoChange;
        return result;
    }
    if (options.dryRun) {
        result.status = HarmonyCommandStatus::Committed;
        return result;
    }
    result.commit = commands.commitTimeGridEditsUndoable(std::move(entries), options.description);
    using CommitStatus = ContentTimeGridMultiCommitResult::Status;
    switch (result.commit.status) {
        case CommitStatus::Committed: result.status = HarmonyCommandStatus::Committed; break;
        case CommitStatus::NothingToCommit: result.status = HarmonyCommandStatus::NoChange; break;
        case CommitStatus::StaleGrid: result.status = HarmonyCommandStatus::StaleContent; break;
        case CommitStatus::InvalidRequest:
        case CommitStatus::CommitFailed: result.status = HarmonyCommandStatus::CommitFailed; break;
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
