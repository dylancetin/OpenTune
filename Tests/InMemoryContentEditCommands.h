// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// A working in-memory ContentEditCommands for command-level tests: contents are
// immutable snapshots in a shared store (several command objects may share one
// store, as ARA processors share the document), commits merge exactly like the
// processor commit core (W replaces segments, N replaces notes), undo actions are
// real PianoRollEditActions and the multi-content commit is the product's
// runMultiContentCommit(). Failures can be injected per key; every commit,
// notification and batch boundary is recorded.

#include "ContentEditCommandsStub.h"
#include "Content/ContentPatchGeometry.h"
#include "Content/EditableContentSnapshot.h"
#include "Content/MultiContentCommit.h"
#include "Utils/PianoRollEditAction.h"
#include "Utils/TimeGridEditAction.h"
#include "Utils/UndoManager.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace OpenTune::TestSupport {

struct InMemoryContentStore
{
    std::map<ContentKey, ContentCommitSnapshot> contents;
    std::vector<ContentKey> commitLog;   // every successful content commit, in order
    std::set<ContentKey> failCommitsFor; // commits to these keys fail
    std::vector<ContentKey> notified;    // edit-completed notifications
    int batchBegins = 0;
    int batchEnds = 0;
    int batchDepth = 0;
    std::vector<int> commitBatchDepths;  // batch depth seen by each commit

    void put(ContentKey key, EditableContentSnapshot snapshot)
    {
        contents[key] = std::make_shared<const EditableContentSnapshot>(std::move(snapshot));
    }
    ContentCommitSnapshot get(ContentKey key) const
    {
        const auto it = contents.find(key);
        return it != contents.end() ? it->second : nullptr;
    }
};

class InMemoryContentEditCommands final : public ContentEditCommandsStub,
                                          public std::enable_shared_from_this<InMemoryContentEditCommands>
{
public:
    InMemoryContentEditCommands(std::shared_ptr<InMemoryContentStore> store, UndoManager& undoManager)
        : store_(std::move(store)), undoManager_(undoManager)
    {
    }

    // The commands undo actions capture (ARA: the document router). Unset: this object.
    void setActionCommands(std::shared_ptr<ContentEditCommands> commands) { actionCommands_ = std::move(commands); }

    // planAutoSnap() records its inputs and returns this plan (the real planner lives in the processor).
    struct AutoSnapCall {
        std::optional<std::vector<std::size_t>> targets;
        ScaleSnapConfig scale;
    };
    mutable std::vector<AutoSnapCall> autoSnapCalls;
    ContentAutoSnapPlan nextAutoSnapPlan;

    ContentCommitSnapshot readContentSnapshot(ContentKey key) const override { return store_->get(key); }

    ContentCommitSnapshot commitNotesAndSegmentsInRanges(
        ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
        const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
        std::vector<int> joinAt) override
    {
        const auto snap = store_->get(key);
        if (snap == nullptr || store_->failCommitsFor.count(key) != 0)
            return nullptr;
        const bool writeCurve = !writes.empty();
        const bool writeNotes = !noteRanges.empty();
        if ((!writeCurve && !writeNotes) || (writeCurve && snap->pitchCurve == nullptr))
            return nullptr;

        auto next = std::make_shared<EditableContentSnapshot>(*snap);
        if (writeCurve) {
            auto merged = snap->pitchCurve->getCorrectionSegments();
            for (const auto& write : writes)
                merged = replaceSegmentsInFrameRange(
                    merged, clipSegmentsToFrameRange(segments, write.startFrame, write.endFrameExclusive),
                    write.startFrame, write.endFrameExclusive);
            merged = joinCorrectionSegmentsAtBoundaries(std::move(merged), joinAt);
            auto curve = PitchCurve::fromSnapshot(snap->pitchCurve);
            curve->replaceCorrectionSegments(merged);
            next->pitchCurve = curve->getSnapshot();
            ++next->pitchRevision;
        }
        if (writeNotes) {
            const auto inN = [&noteRanges](const Note& note) {
                return std::any_of(noteRanges.begin(), noteRanges.end(), [&note](const NoteRangeSeconds& range) {
                    return note.endTime > range.startSeconds && note.startTime < range.endSeconds;
                });
            };
            std::vector<Note> merged;
            for (const auto& note : snap->notes)
                if (!inN(note))
                    merged.push_back(note);
            for (const auto& note : notes)
                if (inN(note))
                    merged.push_back(note);
            next->notes = sortStoredNotes(std::move(merged));
            ++next->notesRevision;
        }
        ++next->contentRevision;
        store_->contents[key] = next;
        store_->commitLog.push_back(key);
        store_->commitBatchDepths.push_back(store_->batchDepth);
        return next;
    }

    // Same construction as ProcessorContentCommands::createPianoRollEditAction().
    std::unique_ptr<PianoRollEditAction> createPianoRollEditAction(
        ContentKey key, const std::vector<Note>& beforeNotes,
        const std::vector<PitchCorrectionSegment>& beforeSegments, ContentCommitSnapshot after,
        const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
        const juce::String& description) const override
    {
        if (after == nullptr || (!writes.empty() && after->pitchCurve == nullptr))
            return {};
        const auto afterSegments = after->pitchCurve != nullptr ? after->pitchCurve->getCorrectionSegments()
                                                                : std::vector<PitchCorrectionSegment>{};
        std::vector<F0FrameRange> frameWrites;
        for (const auto& write : writes)
            frameWrites.push_back({write.startFrame, write.endFrameExclusive});
        std::shared_ptr<ContentEditCommands> commands = actionCommands_;
        if (commands == nullptr)
            commands = std::const_pointer_cast<InMemoryContentEditCommands>(shared_from_this());
        return std::make_unique<PianoRollEditAction>(
            commands, key, description, notesInRanges(beforeNotes, noteRanges),
            notesInRanges(after->notes, noteRanges), segmentsInRanges(beforeSegments, writes),
            segmentsInRanges(afterSegments, writes), writes, noteRanges, noteRanges,
            collectManualJoinBoundaries(beforeSegments, frameWrites),
            collectManualJoinBoundaries(afterSegments, frameWrites));
    }

    ContentAutoSnapPlan planAutoSnap(const EditableContentSnapshot& snapshot,
                                     const std::optional<std::vector<std::size_t>>& targets,
                                     const ScaleSnapConfig& scaleSnap,
                                     const NoteGeneratorParams&) const override
    {
        autoSnapCalls.push_back({targets, scaleSnap});
        auto plan = nextAutoSnapPlan;
        if (plan.notes.empty())
            plan.notes = snapshot.notes;
        return plan;
    }

    ContentMultiCommitResult commitMultiContentUndoable(std::vector<ContentMultiCommitEntry> entries,
                                                        const juce::String& description) override
    {
        auto store = store_;
        return runMultiContentCommit(*this, undoManager_, std::move(entries), description,
                                     [store](ContentKey key) { store->notified.push_back(key); });
    }

    bool setTimeGrid(ContentKey key, std::shared_ptr<const TimeGridSnapshot> grid) override
    {
        const auto snap = store_->get(key);
        if (snap == nullptr || grid == nullptr)
            return false;
        auto next = std::make_shared<EditableContentSnapshot>(*snap);
        next->timeGrid = std::move(grid);
        ++next->timeGridRevision;
        store_->contents[key] = next;
        return true;
    }

    // All or nothing, one undo entry of TimeGridEditActions (as the processor's commit).
    ContentTimeGridMultiCommitResult commitTimeGridEditsUndoable(std::vector<ContentTimeGridEditEntry> entries,
                                                                 const juce::String& description) override
    {
        ContentTimeGridMultiCommitResult result;
        if (entries.empty())
            return result;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto snap = store_->get(entries[i].key);
            if (snap == nullptr || entries[i].after == nullptr || snap->timeGrid != entries[i].before) {
                result.status = snap == nullptr || entries[i].after == nullptr
                    ? ContentTimeGridMultiCommitResult::Status::InvalidRequest
                    : ContentTimeGridMultiCommitResult::Status::StaleGrid;
                result.failedIndex = i;
                return result;
            }
        }
        std::shared_ptr<ContentEditCommands> commands = actionCommands_;
        if (commands == nullptr)
            commands = shared_from_this();
        std::vector<std::unique_ptr<UndoAction>> actions;
        for (auto& entry : entries) {
            setTimeGrid(entry.key, entry.after);
            actions.push_back(
                std::make_unique<TimeGridEditAction>(commands, entry.key, description, entry.before, entry.after));
        }
        result.undoEntryId = undoManager_.addActions(std::move(actions));
        result.status = ContentTimeGridMultiCommitResult::Status::Committed;
        return result;
    }

    void beginContentEditBatch() override
    {
        ++store_->batchBegins;
        ++store_->batchDepth;
    }
    void endContentEditBatch() override
    {
        ++store_->batchEnds;
        --store_->batchDepth;
    }

private:
    static std::vector<Note> notesInRanges(const std::vector<Note>& notes, const std::vector<NoteRangeSeconds>& ranges)
    {
        std::vector<Note> result;
        for (const auto& note : notes)
            if (std::any_of(ranges.begin(), ranges.end(), [&note](const NoteRangeSeconds& range) {
                    return note.startTime < range.endSeconds && note.endTime > range.startSeconds;
                }))
                result.push_back(note);
        return result;
    }

    static std::vector<PitchCorrectionSegment> segmentsInRanges(const std::vector<PitchCorrectionSegment>& segments,
                                                                const std::vector<ContentEditRangeFrames>& ranges)
    {
        std::vector<PitchCorrectionSegment> result;
        for (const auto& range : ranges)
            for (auto piece : clipSegmentsToFrameRange(segments, range.startFrame, range.endFrameExclusive))
                result.push_back(std::move(piece));
        return result;
    }

    std::shared_ptr<InMemoryContentStore> store_;
    UndoManager& undoManager_;
    std::shared_ptr<ContentEditCommands> actionCommands_;
};

} // namespace OpenTune::TestSupport
