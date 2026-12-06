// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "ContentEditCommands.h"
#include <memory>
#include <utility>
#include <vector>

namespace OpenTune {

/**
 * Document-scoped ContentEditCommands: forwards every call to one live delegate
 * registered by its owner, and holds no reference to any particular owner.
 *
 * ARA undo is document-scoped (OpenTuneDocumentController owns the UndoManager).
 * Undo actions on ARA keys capture this object instead of a processor's
 * commands, so an action stays valid after the plugin instance that issued it is
 * destroyed: every bound processor registers its commands on bind and
 * unregisters them in its destructor, and the router forwards to whichever
 * delegate is still registered. For ARA keys the processor commit path writes only
 * document-owned state (DocumentController content, render service), so every
 * delegate gives the same result.
 *
 * With no delegate registered, every call fails cleanly (null / false / empty
 * result) and changes nothing. Message thread only.
 */
class RoutedContentEditCommands final : public ContentEditCommands
{
public:
    using Owner = const void*;

    // Registering an owner again replaces its delegate.
    void registerDelegate(Owner owner, std::shared_ptr<ContentEditCommands> delegate);
    void unregisterDelegate(Owner owner);
    bool hasDelegate() const noexcept { return !delegates_.empty(); }
    std::size_t delegateCount() const noexcept { return delegates_.size(); }

    bool replaceContentNotesForFullMutation(ContentKey key, std::vector<Note> notes) override;
    ContentCommitSnapshot commitNoteTopologyPatch(ContentKey key, ContentNoteRangePatch patch) override;
    ContentCommitSnapshot commitNotesAndSegments(
        ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
        ContentEditRangeFrames write, std::vector<NoteRangeSeconds> noteRanges, std::vector<int> joinAt) override;
    ContentCommitSnapshot commitNotesAndSegmentsInRanges(
        ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
        const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
        std::vector<int> joinAt) override;
    ContentCommitSnapshot commitNotesAndSegmentsWithOriginalF0(
        ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
        ContentEditRangeFrames write, std::vector<NoteRangeSeconds> noteRanges,
        std::vector<float> originalF0InRange, std::optional<std::vector<F0FrameRange>> erasedRanges,
        std::vector<int> joinAt) override;
    ContentEditCommitResult commitNotesAndSegmentsUndoable(
        ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
        ContentEditRangeFrames write, std::vector<NoteRangeSeconds> noteRanges, std::vector<int> joinAt,
        const juce::String& description) override;
    ContentEditCommitResult commitNotesAndSegmentsUndoableInRanges(
        ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
        const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
        const juce::String& description, std::vector<int> joinAt) override;
    ContentEditCommitResult commitNotesAndSegmentsWithUndoInRanges(
        ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment> segments,
        const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
        const juce::String& description, std::vector<int> joinAt) override;
    std::unique_ptr<PianoRollEditAction> createPianoRollEditAction(
        ContentKey key, const std::vector<Note>& beforeNotes,
        const std::vector<PitchCorrectionSegment>& beforeSegments, ContentCommitSnapshot after,
        const std::vector<ContentEditRangeFrames>& writes, std::vector<NoteRangeSeconds> noteRanges,
        const juce::String& description) const override;
    ContentAutoSnapPlan planAutoSnap(
        const EditableContentSnapshot& snapshot, const std::optional<std::vector<std::size_t>>& targets,
        const ScaleSnapConfig& scaleSnap, const NoteGeneratorParams& params) const override;
    bool setTimeGrid(ContentKey key, std::shared_ptr<const TimeGridSnapshot> grid) override;
    TimeGridEditAction* commitTimeGridEdit(
        ContentKey key, std::shared_ptr<const TimeGridSnapshot> before,
        std::shared_ptr<const TimeGridSnapshot> after, const juce::String& description) override;
    ContentTimeGridMultiCommitResult commitTimeGridEditsUndoable(
        std::vector<ContentTimeGridEditEntry> entries, const juce::String& description) override;
    std::optional<ContentDetectedKeyEditResult> setDetectedKey(ContentKey key, const DetectedKey& detectedKey) override;
    bool applyPitchShiftState(ContentKey key, const PitchShiftEditState& state) override;
    PitchShiftEditAction* commitPitchShiftEdit(ContentKey key, const PitchShiftSettings& newSettings) override;
    ContentAutoTuneRangesCommitResult commitAutoTuneRangesUndoable(
        ContentKey key, const std::vector<F0FrameRange>& ranges, const NoteGeneratorParams& params,
        const std::optional<ScaleSnapConfig>& scaleSnap, const juce::String& description) override;
    bool generateNotesOnly(ContentKey key, const NoteGeneratorParams& params) override;
    bool commitGeneratedNotesOnly(ContentKey key, ContentNoteRangePatch patch) override;
    bool ensureTimeToolAnchorSeed(ContentKey key) override;
    ContentCommitSnapshot commitVolumeEnvelope(ContentKey key, AutomationLane envelope) override;
    void republishPlaybackSource(ContentKey key) override;
    ContentCommitSnapshot readContentSnapshot(ContentKey key) const override;
    ContentMultiCommitResult commitMultiContentUndoable(
        std::vector<ContentMultiCommitEntry> entries, const juce::String& description) override;
    void beginContentEditBatch() override;
    void endContentEditBatch() override;

private:
    ContentEditCommands* delegate() const noexcept
    {
        return delegates_.empty() ? nullptr : delegates_.front().second.get();
    }

    std::vector<std::pair<Owner, std::shared_ptr<ContentEditCommands>>> delegates_;
    // Delegates that received a begin, so each end goes to the same object.
    std::vector<std::shared_ptr<ContentEditCommands>> openBatches_;
};

} // namespace OpenTune
