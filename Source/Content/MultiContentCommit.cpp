// SPDX-License-Identifier: AGPL-3.0-or-later
#include "MultiContentCommit.h"

#include "ContentPatchGeometry.h"
#include "EditableContentSnapshot.h"
#include "../Utils/PianoRollEditAction.h"
#include "../Utils/UndoManager.h"

#include <algorithm>
#include <memory>
#include <set>
#include <utility>

namespace OpenTune {

namespace {

// Restores one content from its before snapshot over the entry's own W and N, the
// same replay a PianoRollEditAction::undo() of that entry would make. Used only
// when the entry committed but its action could not be built.
void restoreEntryFromBefore(ContentEditCommands& commands,
                            const ContentMultiCommitEntry& entry,
                            const EditableContentSnapshot& before)
{
    std::vector<PitchCorrectionSegment> beforeSegments;
    std::vector<int> beforeJoinAt;
    if (before.pitchCurve != nullptr && !entry.writes.empty()) {
        const auto& all = before.pitchCurve->getCorrectionSegments();
        std::vector<F0FrameRange> frameWrites;
        frameWrites.reserve(entry.writes.size());
        for (const auto& write : entry.writes) {
            frameWrites.push_back({write.startFrame, write.endFrameExclusive});
            for (auto piece : clipSegmentsToFrameRange(all, write.startFrame, write.endFrameExclusive))
                beforeSegments.push_back(std::move(piece));
        }
        beforeJoinAt = collectManualJoinBoundaries(all, frameWrites);
    }
    std::vector<Note> beforeNotes;
    for (const auto& note : before.notes)
        if (std::any_of(entry.noteRanges.begin(), entry.noteRanges.end(), [&note](const NoteRangeSeconds& range) {
                return note.startTime < range.endSeconds && note.endTime > range.startSeconds;
            }))
            beforeNotes.push_back(note);
    commands.commitNotesAndSegmentsInRanges(entry.key, std::move(beforeNotes), std::move(beforeSegments),
                                            entry.writes, entry.noteRanges, std::move(beforeJoinAt));
}

} // namespace

ContentMultiCommitResult runMultiContentCommit(
    ContentEditCommands& commands,
    UndoManager& undoManager,
    std::vector<ContentMultiCommitEntry> entries,
    const juce::String& description,
    const std::function<void(ContentKey)>& notifyEditCompleted)
{
    using Status = ContentMultiCommitResult::Status;
    ContentMultiCommitResult result;

    // W and N both empty: the entry has nothing to commit (as commitNotesAndSegmentsInRanges()).
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [](const ContentMultiCommitEntry& entry) {
                                     return entry.writes.empty() && entry.noteRanges.empty();
                                 }),
                  entries.end());
    if (entries.empty()) {
        result.status = Status::NothingToCommit;
        return result;
    }

    const auto fail = [&result, &entries](Status status, std::size_t index) {
        result.status = status;
        result.failedIndex = index;
        result.failedKey = entries[index].key;
        result.snapshots.clear();
        return result;
    };

    // An undo/redo in progress refuses the push; refuse before anything is applied.
    if (undoManager.isPerformingUndoRedo())
        return fail(Status::InvalidRequest, 0);

    std::set<ContentKey> seen;
    for (std::size_t i = 0; i < entries.size(); ++i)
        if (!entries[i].key.isValid() || !seen.insert(entries[i].key).second)
            return fail(Status::InvalidRequest, i);

    // Every precondition is checked before the first commit: a stale or missing
    // content leaves every content untouched.
    std::vector<ContentCommitSnapshot> befores;
    befores.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        auto before = commands.readContentSnapshot(entries[i].key);
        if (before == nullptr || (!entries[i].writes.empty() && before->pitchCurve == nullptr))
            return fail(Status::MissingContent, i);
        if (entries[i].expectedNotesRevision && before->notesRevision != *entries[i].expectedNotesRevision)
            return fail(Status::StaleRevision, i);
        befores.push_back(std::move(before));
    }

    std::vector<std::unique_ptr<UndoAction>> actions;
    actions.reserve(entries.size());
    std::vector<std::pair<ContentKey, ContentCommitSnapshot>> snapshots;
    snapshots.reserve(entries.size());
    const auto rollback = [&actions]() {
        for (auto it = actions.rbegin(); it != actions.rend(); ++it)
            (*it)->undo();
        actions.clear();
    };

    {
        ContentEditBatchScope batch(commands);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            auto& entry = entries[i];
            const auto& before = *befores[i];
            auto committed = commands.commitNotesAndSegmentsInRanges(
                entry.key, entry.notes, entry.segments, entry.writes, entry.noteRanges, entry.joinAt);
            if (committed == nullptr) {
                rollback();
                return fail(Status::CommitFailed, i);
            }
            auto action = commands.createPianoRollEditAction(
                entry.key, before.notes,
                before.pitchCurve != nullptr ? before.pitchCurve->getCorrectionSegments()
                                             : std::vector<PitchCorrectionSegment>{},
                committed, entry.writes, entry.noteRanges, description);
            if (action == nullptr) {
                restoreEntryFromBefore(commands, entry, before);
                rollback();
                return fail(Status::CommitFailed, i);
            }
            actions.push_back(std::move(action));
            snapshots.emplace_back(entry.key, std::move(committed));
        }
    }

    // One entry for the whole edit: N == 1 stores the action itself, N > 1 one CompositeUndoAction.
    // addActions() discards the redo history once.
    result.undoEntryId = undoManager.addActions(std::move(actions));
    jassert(result.undoEntryId != 0);
    result.status = Status::Committed;
    result.snapshots = std::move(snapshots);
    if (notifyEditCompleted)
        for (const auto& [key, snapshot] : result.snapshots)
            notifyEditCompleted(key);
    return result;
}

} // namespace OpenTune
