// SPDX-License-Identifier: AGPL-3.0-or-later
#include "RoutedContentEditCommands.h"

#include "../Utils/PianoRollEditAction.h"
#include <algorithm>

namespace OpenTune {

void RoutedContentEditCommands::registerDelegate(Owner owner, std::shared_ptr<ContentEditCommands> delegate)
{
    if (owner == nullptr || delegate == nullptr || delegate.get() == this)
        return;
    for (auto& entry : delegates_) {
        if (entry.first == owner) {
            entry.second = std::move(delegate);
            return;
        }
    }
    delegates_.emplace_back(owner, std::move(delegate));
}

void RoutedContentEditCommands::unregisterDelegate(Owner owner)
{
    delegates_.erase(std::remove_if(delegates_.begin(), delegates_.end(),
                                    [owner](const auto& entry) { return entry.first == owner; }),
                     delegates_.end());
}

bool RoutedContentEditCommands::replaceContentNotesForFullMutation(ContentKey key, std::vector<Note> notes)
{
    auto* target = delegate();
    return target != nullptr && target->replaceContentNotesForFullMutation(key, std::move(notes));
}

ContentCommitSnapshot RoutedContentEditCommands::commitNoteTopologyPatch(ContentKey key, ContentNoteRangePatch patch)
{
    auto* target = delegate();
    return target != nullptr ? target->commitNoteTopologyPatch(key, std::move(patch)) : nullptr;
}

ContentCommitSnapshot RoutedContentEditCommands::commitNotesAndSegments(
    ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
    ContentEditRangeFrames write, std::vector<NoteRangeSeconds> noteRanges, std::vector<int> joinAt)
{
    auto* target = delegate();
    return target != nullptr
        ? target->commitNotesAndSegments(key, std::move(notes), std::move(segments), write,
                                         std::move(noteRanges), std::move(joinAt))
        : nullptr;
}

ContentCommitSnapshot RoutedContentEditCommands::commitNotesAndSegmentsInRanges(
    ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
    const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
    std::vector<int> joinAt)
{
    auto* target = delegate();
    return target != nullptr
        ? target->commitNotesAndSegmentsInRanges(key, std::move(notes), std::move(segments), writes,
                                                 std::move(noteRanges), std::move(joinAt))
        : nullptr;
}

ContentCommitSnapshot RoutedContentEditCommands::commitNotesAndSegmentsWithOriginalF0(
    ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
    ContentEditRangeFrames write, std::vector<NoteRangeSeconds> noteRanges,
    std::vector<float> originalF0InRange, std::optional<std::vector<F0FrameRange>> erasedRanges,
    std::vector<int> joinAt)
{
    auto* target = delegate();
    return target != nullptr
        ? target->commitNotesAndSegmentsWithOriginalF0(key, std::move(notes), std::move(segments), write,
                                                       std::move(noteRanges), std::move(originalF0InRange),
                                                       std::move(erasedRanges), std::move(joinAt))
        : nullptr;
}

ContentEditCommitResult RoutedContentEditCommands::commitNotesAndSegmentsUndoable(
    ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
    ContentEditRangeFrames write, std::vector<NoteRangeSeconds> noteRanges, std::vector<int> joinAt,
    const juce::String& description)
{
    auto* target = delegate();
    return target != nullptr
        ? target->commitNotesAndSegmentsUndoable(key, std::move(notes), std::move(segments), write,
                                                 std::move(noteRanges), std::move(joinAt), description)
        : ContentEditCommitResult{};
}

ContentEditCommitResult RoutedContentEditCommands::commitNotesAndSegmentsUndoableInRanges(
    ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
    const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
    const juce::String& description, std::vector<int> joinAt)
{
    auto* target = delegate();
    return target != nullptr
        ? target->commitNotesAndSegmentsUndoableInRanges(key, std::move(notes), std::move(segments), writes,
                                                         std::move(noteRanges), description, std::move(joinAt))
        : ContentEditCommitResult{};
}

ContentEditCommitResult RoutedContentEditCommands::commitNotesAndSegmentsWithUndoInRanges(
    ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
    const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
    const juce::String& description, std::vector<int> joinAt)
{
    auto* target = delegate();
    return target != nullptr
        ? target->commitNotesAndSegmentsWithUndoInRanges(key, std::move(notes), std::move(segments), writes,
                                                         std::move(noteRanges), description, std::move(joinAt))
        : ContentEditCommitResult{};
}

std::unique_ptr<PianoRollEditAction> RoutedContentEditCommands::createPianoRollEditAction(
    ContentKey key, const std::vector<Note>& beforeNotes,
    const std::vector<PitchCorrectionSegment>& beforeSegments, ContentCommitSnapshot after,
    const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
    const juce::String& description) const
{
    auto* target = delegate();
    return target != nullptr
        ? target->createPianoRollEditAction(key, beforeNotes, beforeSegments, std::move(after), writes,
                                            std::move(noteRanges), description)
        : nullptr;
}

ContentAutoSnapPlan RoutedContentEditCommands::planAutoSnap(
    const EditableContentSnapshot& snapshot, const std::optional<std::vector<std::size_t>>& targets,
    const ScaleSnapConfig& scaleSnap, const NoteGeneratorParams& params) const
{
    auto* target = delegate();
    return target != nullptr ? target->planAutoSnap(snapshot, targets, scaleSnap, params) : ContentAutoSnapPlan{};
}

bool RoutedContentEditCommands::setTimeGrid(ContentKey key, std::shared_ptr<const TimeGridSnapshot> grid)
{
    auto* target = delegate();
    return target != nullptr && target->setTimeGrid(key, std::move(grid));
}

TimeGridEditAction* RoutedContentEditCommands::commitTimeGridEdit(
    ContentKey key, std::shared_ptr<const TimeGridSnapshot> before,
    std::shared_ptr<const TimeGridSnapshot> after, const juce::String& description)
{
    auto* target = delegate();
    return target != nullptr
        ? target->commitTimeGridEdit(key, std::move(before), std::move(after), description)
        : nullptr;
}

ContentTimeGridMultiCommitResult RoutedContentEditCommands::commitTimeGridEditsUndoable(
    std::vector<ContentTimeGridEditEntry> entries, const juce::String& description)
{
    auto* target = delegate();
    if (target == nullptr) {
        ContentTimeGridMultiCommitResult result;
        result.status = ContentTimeGridMultiCommitResult::Status::InvalidRequest;
        return result;
    }
    return target->commitTimeGridEditsUndoable(std::move(entries), description);
}

std::optional<ContentDetectedKeyEditResult> RoutedContentEditCommands::setDetectedKey(
    ContentKey key, const DetectedKey& detectedKey)
{
    auto* target = delegate();
    return target != nullptr ? target->setDetectedKey(key, detectedKey) : std::nullopt;
}

bool RoutedContentEditCommands::applyPitchShiftState(ContentKey key, const PitchShiftEditState& state)
{
    auto* target = delegate();
    return target != nullptr && target->applyPitchShiftState(key, state);
}

PitchShiftEditAction* RoutedContentEditCommands::commitPitchShiftEdit(ContentKey key,
                                                                      const PitchShiftSettings& newSettings)
{
    auto* target = delegate();
    return target != nullptr ? target->commitPitchShiftEdit(key, newSettings) : nullptr;
}

ContentAutoTuneRangesCommitResult RoutedContentEditCommands::commitAutoTuneRangesUndoable(
    ContentKey key, const std::vector<F0FrameRange>& ranges, const NoteGeneratorParams& params,
    const std::optional<ScaleSnapConfig>& scaleSnap, const juce::String& description)
{
    auto* target = delegate();
    if (target == nullptr) {
        ContentAutoTuneRangesCommitResult result;
        result.status = ContentAutoTuneRangesCommitResult::Status::CommitFailed;
        return result;
    }
    return target->commitAutoTuneRangesUndoable(key, ranges, params, scaleSnap, description);
}

bool RoutedContentEditCommands::generateNotesOnly(ContentKey key, const NoteGeneratorParams& params)
{
    auto* target = delegate();
    return target != nullptr && target->generateNotesOnly(key, params);
}

bool RoutedContentEditCommands::commitGeneratedNotesOnly(ContentKey key, ContentNoteRangePatch patch)
{
    auto* target = delegate();
    return target != nullptr && target->commitGeneratedNotesOnly(key, std::move(patch));
}

bool RoutedContentEditCommands::ensureTimeToolAnchorSeed(ContentKey key)
{
    auto* target = delegate();
    return target != nullptr && target->ensureTimeToolAnchorSeed(key);
}

ContentCommitSnapshot RoutedContentEditCommands::commitVolumeEnvelope(ContentKey key, AutomationLane envelope)
{
    auto* target = delegate();
    return target != nullptr ? target->commitVolumeEnvelope(key, std::move(envelope)) : nullptr;
}

void RoutedContentEditCommands::republishPlaybackSource(ContentKey key)
{
    if (auto* target = delegate())
        target->republishPlaybackSource(key);
}

ContentCommitSnapshot RoutedContentEditCommands::readContentSnapshot(ContentKey key) const
{
    auto* target = delegate();
    return target != nullptr ? target->readContentSnapshot(key) : nullptr;
}

ContentMultiCommitResult RoutedContentEditCommands::commitMultiContentUndoable(
    std::vector<ContentMultiCommitEntry> entries, const juce::String& description)
{
    auto* target = delegate();
    if (target == nullptr) {
        ContentMultiCommitResult result;
        result.status = entries.empty() ? ContentMultiCommitResult::Status::NothingToCommit
                                        : ContentMultiCommitResult::Status::MissingContent;
        if (!entries.empty())
            result.failedKey = entries.front().key;
        return result;
    }
    return target->commitMultiContentUndoable(std::move(entries), description);
}

void RoutedContentEditCommands::beginContentEditBatch()
{
    std::shared_ptr<ContentEditCommands> target =
        delegates_.empty() ? nullptr : delegates_.front().second;
    if (target != nullptr)
        target->beginContentEditBatch();
    openBatches_.push_back(std::move(target));
}

void RoutedContentEditCommands::endContentEditBatch()
{
    if (openBatches_.empty())
        return;
    auto target = std::move(openBatches_.back());
    openBatches_.pop_back();
    if (target != nullptr)
        target->endContentEditBatch();
}

} // namespace OpenTune
