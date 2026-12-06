// SPDX-License-Identifier: AGPL-3.0-or-later
#include "MultiContentNoteEdit.h"

#include "ScaleUiMapping.h"
#include "SelectedNoteDeleteEdit.h"
#include "SelectedNoteParameterEdit.h"
#include "Content/EditableContentSnapshot.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>
#include <variant>

namespace OpenTune {

// ---- MultiContentNoteSelection ----------------------------------------------------------------------

namespace {

void normalizeIndices(std::vector<int>& indices)
{
    indices.erase(std::remove_if(indices.begin(), indices.end(), [](int index) { return index < 0; }),
                  indices.end());
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
}

} // namespace

void MultiContentNoteSelection::add(ContentKey key, uint64_t expectedNotesRevision,
                                    const std::vector<int>& noteIndices)
{
    if (!key.isValid())
        return;
    auto& entry = entries_[key];
    if (entry.expectedNotesRevision != expectedNotesRevision) {
        entry.noteIndices.clear();
        entry.expectedNotesRevision = expectedNotesRevision;
    }
    entry.noteIndices.insert(entry.noteIndices.end(), noteIndices.begin(), noteIndices.end());
    normalizeIndices(entry.noteIndices);
    if (entry.noteIndices.empty())
        entries_.erase(key);
}

void MultiContentNoteSelection::toggle(ContentKey key, uint64_t expectedNotesRevision, int noteIndex)
{
    if (!key.isValid() || noteIndex < 0)
        return;
    const auto it = entries_.find(key);
    if (it != entries_.end() && it->second.expectedNotesRevision == expectedNotesRevision) {
        auto& indices = it->second.noteIndices;
        const auto position = std::lower_bound(indices.begin(), indices.end(), noteIndex);
        if (position != indices.end() && *position == noteIndex) {
            indices.erase(position);
            if (indices.empty())
                entries_.erase(it);
            return;
        }
    }
    add(key, expectedNotesRevision, {noteIndex});
}

void MultiContentNoteSelection::remove(ContentKey key)
{
    entries_.erase(key);
}

void MultiContentNoteSelection::clear()
{
    entries_.clear();
    primaryKey_ = {};
}

bool MultiContentNoteSelection::dropIfStale(ContentKey key, uint64_t currentNotesRevision)
{
    const auto it = entries_.find(key);
    if (it == entries_.end() || it->second.expectedNotesRevision == currentNotesRevision)
        return false;
    entries_.erase(it);
    return true;
}

ContentKey MultiContentNoteSelection::primaryKey() const
{
    if (primaryKey_.isValid() && entries_.count(primaryKey_) != 0)
        return primaryKey_;
    return entries_.empty() ? ContentKey{} : entries_.begin()->first;
}

std::size_t MultiContentNoteSelection::noteCount() const noexcept
{
    std::size_t count = 0;
    for (const auto& [key, entry] : entries_)
        count += entry.noteIndices.size();
    return count;
}

bool MultiContentNoteSelection::contains(ContentKey key, int noteIndex) const
{
    const auto* entry = find(key);
    return entry != nullptr
        && std::binary_search(entry->noteIndices.begin(), entry->noteIndices.end(), noteIndex);
}

const MultiContentNoteSelection::Entry* MultiContentNoteSelection::find(ContentKey key) const
{
    const auto it = entries_.find(key);
    return it != entries_.end() ? &it->second : nullptr;
}

// ---- Preview / summary helpers ------------------------------------------------------------------------

const MultiContentPreview::Key* MultiContentPreview::find(ContentKey key) const
{
    const auto it = std::find_if(keys.begin(), keys.end(), [key](const Key& entry) { return entry.key == key; });
    return it != keys.end() ? &*it : nullptr;
}

std::shared_ptr<const EditableContentSnapshot> MultiContentPreview::makeSnapshot(const Key& key)
{
    if (key.base == nullptr)
        return nullptr;
    auto snapshot = std::make_shared<EditableContentSnapshot>(*key.base);
    snapshot->notes = key.notes;
    return snapshot;
}

void MultiContentMixedValue::accumulate(float next) noexcept
{
    if (mixed)
        return;
    if (!value) {
        value = next;
        return;
    }
    if (std::abs(*value - next) > 1.0e-6f)
        mixed = true;
}

// ---- Planning ---------------------------------------------------------------------------------------

namespace {

using Status = MultiContentEditStatus;

std::vector<ContentEditRangeFrames> toCommitFrames(const std::vector<F0FrameRange>& ranges)
{
    std::vector<ContentEditRangeFrames> frames;
    frames.reserve(ranges.size());
    for (const auto& range : ranges)
        frames.push_back({range.startFrame, range.endFrameExclusive});
    return frames;
}

bool indicesInRange(const std::vector<int>& indices, std::size_t noteCount)
{
    return std::all_of(indices.begin(), indices.end(), [noteCount](int index) {
        return index >= 0 && static_cast<std::size_t>(index) < noteCount;
    });
}

bool opNeedsPitchCurve(MultiContentNoteOp::Kind kind)
{
    return kind != MultiContentNoteOp::Kind::Delete;
}

// The note-value gesture of the piano roll and of content.editNotes, for one key:
// planNoteValueEdit(), N = old ∪ new second ranges of the changed notes, W = their
// frame bodies with curves rebuilt by planNoteCorrectionInRanges(). Notes with no
// frame body commit as a pure-note commit over N. False: the curve plan failed.
bool planValueEditKey(const ContentEditCommands& commands,
                      const EditableContentSnapshot& snapshot,
                      const ContentNoteValueEditRequest& request,
                      const NoteGeneratorParams& params,
                      bool withCurves,
                      MultiContentKeyPlan& out)
{
    auto valuePlan = commands.planNoteValueEdit(snapshot.notes, request);
    out.affectedIndices.clear();
    for (const auto& edit : request.edits)
        out.affectedIndices.push_back(static_cast<int>(edit.position));
    normalizeIndices(out.affectedIndices);
    out.changed = !valuePlan.changedPositions.empty();
    out.afterNotes = valuePlan.notes;
    if (!out.changed || !withCurves)
        return true;

    std::vector<NoteRangeSeconds> noteRanges;
    noteRanges.reserve(valuePlan.changedPositions.size());
    for (const auto position : valuePlan.changedPositions) {
        const auto& before = snapshot.notes[position];
        const auto& after = valuePlan.notes[position];
        noteRanges.push_back({std::min(before.startTime, after.startTime), std::max(before.endTime, after.endTime)});
    }

    auto& entry = out.commit;
    entry.key = out.key;
    entry.expectedNotesRevision = out.expectedNotesRevision;
    const auto ranges = ContentEditCommands::noteFrameRanges(
        *snapshot.pitchCurve, valuePlan.notes, valuePlan.changedPositions);
    if (ranges.empty()) {
        // No frame body: a pure-note commit over N keeps the field change.
        entry.notes = std::move(valuePlan.notes);
        entry.noteRanges = std::move(noteRanges);
        return true;
    }
    const auto correction = ContentEditCommands::planNoteCorrectionInRanges(
        snapshot, valuePlan.notes, ranges, std::move(noteRanges), params);
    if (!correction)
        return false;
    entry.notes = std::move(valuePlan.notes);
    entry.segments = correction->segments;
    entry.writes = toCommitFrames(correction->writes);
    entry.noteRanges = correction->noteRanges;
    entry.joinAt = correction->joinAt;
    return true;
}

ContentNoteValueEditRequest valueRequestFor(const MultiContentNoteOp& op, const std::vector<int>& indices)
{
    ContentNoteValueEditRequest request;
    request.edits.reserve(indices.size());
    for (const int index : indices) {
        ContentNoteValueEdit edit;
        edit.position = static_cast<std::size_t>(index);
        switch (op.kind) {
            case MultiContentNoteOp::Kind::ShiftCents:
                edit.kind = ContentNoteValueEdit::Kind::ShiftCents;
                edit.deltaCents = op.value;
                break;
            case MultiContentNoteOp::Kind::SetPitchOffset:
                edit.kind = ContentNoteValueEdit::Kind::SetPitchOffset;
                edit.pitchOffset = op.value;
                break;
            case MultiContentNoteOp::Kind::SetDrift:
                edit.kind = ContentNoteValueEdit::Kind::Parameters;
                edit.pitchDriftScale = op.value;
                break;
            case MultiContentNoteOp::Kind::SetParameter:
                // The field mapping of planSelectedNoteParameterEdit(); used for the notes-only preview.
                edit.kind = ContentNoteValueEdit::Kind::Parameters;
                switch (op.parameter) {
                    case AudioEditingScheme::ParameterId::RetuneSpeed: edit.retuneSpeed = op.value; break;
                    case AudioEditingScheme::ParameterId::VibratoDepth: edit.vibratoDepth = op.value; break;
                    case AudioEditingScheme::ParameterId::VibratoRate: edit.vibratoRate = op.value; break;
                    case AudioEditingScheme::ParameterId::NoteSplit: break;
                }
                break;
            case MultiContentNoteOp::Kind::Delete:
            case MultiContentNoteOp::Kind::SnapToScale:
                break;
        }
        request.edits.push_back(std::move(edit));
    }
    return request;
}

// Sets the plan's failure once (the first failing key in key order wins).
MultiContentEditPlan& failPlan(MultiContentEditPlan& plan, Status status, ContentKey key)
{
    plan.status = status;
    plan.failedKey = key;
    plan.keys.clear();
    return plan;
}

// The overall status of a plan whose keys all planned.
void finishPlan(MultiContentEditPlan& plan)
{
    if (plan.keys.empty()) {
        plan.status = Status::NoTarget;
        return;
    }
    const bool anyChanged = std::any_of(plan.keys.begin(), plan.keys.end(),
                                        [](const MultiContentKeyPlan& key) { return key.changed; });
    plan.status = anyChanged ? Status::Ready : Status::NoChange;
}

MultiContentPreview previewFromPlan(MultiContentEditPlan plan)
{
    MultiContentPreview preview;
    preview.status = plan.status;
    preview.failedKey = plan.failedKey;
    preview.keys.reserve(plan.keys.size());
    for (auto& key : plan.keys)
        preview.keys.push_back({key.key, std::move(key.before), std::move(key.afterNotes),
                                std::move(key.affectedIndices), key.changed});
    return preview;
}

} // namespace

MultiContentEditPlan MultiContentNoteEdit::planImpl(const MultiContentNoteSelection& selection,
                                                    const MultiContentNoteOp& op,
                                                    const NoteGeneratorParams& params,
                                                    bool withCurves) const
{
    MultiContentEditPlan plan;
    plan.curvesPlanned = withCurves;
    if (op.kind == MultiContentNoteOp::Kind::SetParameter
        && op.parameter == AudioEditingScheme::ParameterId::NoteSplit)
        return failPlan(plan, Status::Unsupported, selection.primaryKey());

    for (const auto& [key, entry] : selection.entries()) {
        if (entry.noteIndices.empty())
            continue;
        auto snapshot = commands_.readContentSnapshot(key);
        if (snapshot == nullptr)
            return failPlan(plan, Status::MissingContent, key);
        if (snapshot->notesRevision != entry.expectedNotesRevision)
            return failPlan(plan, Status::StaleRevision, key);
        if (!indicesInRange(entry.noteIndices, snapshot->notes.size()))
            return failPlan(plan, Status::InvalidSelection, key);
        if (opNeedsPitchCurve(op.kind) && (snapshot->pitchCurve == nullptr || snapshot->pitchCurve->size() <= 0))
            return failPlan(plan, Status::Unsupported, key);

        MultiContentKeyPlan keyPlan;
        keyPlan.key = key;
        keyPlan.expectedNotesRevision = entry.expectedNotesRevision;
        keyPlan.before = snapshot;
        const auto& before = *snapshot;

        switch (op.kind) {
            case MultiContentNoteOp::Kind::ShiftCents:
            case MultiContentNoteOp::Kind::SetPitchOffset:
            case MultiContentNoteOp::Kind::SetDrift:
                if (!planValueEditKey(commands_, before, valueRequestFor(op, entry.noteIndices), params,
                                      withCurves, keyPlan))
                    return failPlan(plan, Status::CommitFailed, key);
                break;

            case MultiContentNoteOp::Kind::SetParameter: {
                if (!withCurves) {
                    planValueEditKey(commands_, before, valueRequestFor(op, entry.noteIndices), params, false,
                                     keyPlan);
                    break;
                }
                const auto patch = planSelectedNoteParameterEdit(
                    commands_, key, before, entry.noteIndices, entry.expectedNotesRevision, op.parameter,
                    static_cast<float>(op.value), params.retuneSpeed, params.vibratoDepth, params.vibratoRate);
                if (!patch)
                    return failPlan(plan, Status::CommitFailed, key);
                keyPlan.affectedIndices = entry.noteIndices;
                keyPlan.changed = patch->changed;
                keyPlan.afterNotes = patch->changed ? patch->afterNotes : before.notes;
                if (patch->changed) {
                    auto& commit = keyPlan.commit;
                    commit.key = key;
                    commit.expectedNotesRevision = entry.expectedNotesRevision;
                    commit.notes = patch->afterNotes;
                    commit.segments = patch->afterSegments;
                    commit.writes = toCommitFrames(patch->affectedRanges);
                    commit.noteRanges = patch->noteRanges;
                    commit.joinAt = patch->joinAt;
                }
                break;
            }

            case MultiContentNoteOp::Kind::Delete: {
                auto deletePlan = planSelectedNoteDelete(before, entry.noteIndices, entry.expectedNotesRevision);
                if (deletePlan.status == SelectedNoteDeleteStatus::StaleRevision)
                    return failPlan(plan, Status::StaleRevision, key);
                if (deletePlan.status == SelectedNoteDeleteStatus::InvalidSelection)
                    return failPlan(plan, Status::InvalidSelection, key);
                if (deletePlan.status != SelectedNoteDeleteStatus::Ready)
                    continue;
                keyPlan.changed = true;
                keyPlan.afterNotes.reserve(before.notes.size() - entry.noteIndices.size());
                for (std::size_t i = 0; i < before.notes.size(); ++i)
                    if (!std::binary_search(entry.noteIndices.begin(), entry.noteIndices.end(), static_cast<int>(i)))
                        keyPlan.afterNotes.push_back(before.notes[i]);
                auto& commit = keyPlan.commit;
                commit.key = key;
                commit.expectedNotesRevision = entry.expectedNotesRevision;
                if (auto* topology = std::get_if<SelectedNoteTopologyDelete>(&deletePlan.edit)) {
                    // Pure-note commit over the planner's patch range: the commit core replaces the
                    // notes in N with the patch's notes, as commitNoteTopologyPatch() does.
                    commit.notes = std::move(topology->afterPatch.afterNotesInRange);
                    commit.noteRanges = {topology->afterPatch.affectedRange};
                } else if (auto* curve = std::get_if<SelectedNotePitchCurveDelete>(&deletePlan.edit)) {
                    commit.notes = std::move(curve->afterNotes);
                    commit.segments = std::move(curve->afterSegments);
                    commit.writes = toCommitFrames(curve->writes);
                    commit.noteRanges = std::move(curve->noteRanges);
                }
                break;
            }

            case MultiContentNoteOp::Kind::SnapToScale: {
                ScaleSnapConfig scale;
                if (op.scale) {
                    scale = *op.scale;
                } else {
                    if (before.detectedKey.origin == Origin::Unset)
                        return failPlan(plan, Status::Unsupported, key);
                    scale = makeScaleSnapConfig(before.detectedKey).value_or(ScaleSnapConfig{});
                }
                std::vector<std::size_t> targets(entry.noteIndices.begin(), entry.noteIndices.end());
                auto snap = commands_.planAutoSnap(before, targets, scale, params);
                keyPlan.affectedIndices = entry.noteIndices;
                keyPlan.changed = snap.status == ContentAutoSnapPlan::Status::Commit;
                keyPlan.afterNotes = std::move(snap.notes);
                if (keyPlan.changed && withCurves) {
                    auto& commit = keyPlan.commit;
                    commit.key = key;
                    commit.expectedNotesRevision = entry.expectedNotesRevision;
                    commit.notes = keyPlan.afterNotes;
                    commit.segments = std::move(snap.correction.segments);
                    commit.writes = toCommitFrames(snap.correction.writes);
                    commit.noteRanges = std::move(snap.correction.noteRanges);
                    commit.joinAt = std::move(snap.correction.joinAt);
                }
                break;
            }
        }
        plan.keys.push_back(std::move(keyPlan));
    }
    finishPlan(plan);
    return plan;
}

MultiContentEditPlan MultiContentNoteEdit::planPitchTargetsImpl(const std::vector<MultiContentPitchTarget>& targets,
                                                                const NoteGeneratorParams& params,
                                                                bool withCurves) const
{
    MultiContentEditPlan plan;
    plan.curvesPlanned = withCurves;

    struct KeyTargets {
        uint64_t revision = 0;
        ContentNoteValueEditRequest request;
        std::vector<int> indices;
    };
    std::map<ContentKey, KeyTargets> byKey;
    for (const auto& target : targets) {
        if (!target.key.isValid() || target.noteIndex < 0)
            return failPlan(plan, Status::InvalidSelection, target.key);
        auto [it, inserted] = byKey.try_emplace(target.key);
        auto& keyTargets = it->second;
        if (inserted)
            keyTargets.revision = target.expectedNotesRevision;
        else if (keyTargets.revision != target.expectedNotesRevision)
            return failPlan(plan, Status::InvalidSelection, target.key);
        if (std::find(keyTargets.indices.begin(), keyTargets.indices.end(), target.noteIndex)
            != keyTargets.indices.end())
            return failPlan(plan, Status::InvalidSelection, target.key); // one target per note
        keyTargets.indices.push_back(target.noteIndex);

        ContentNoteValueEdit edit;
        edit.position = static_cast<std::size_t>(target.noteIndex);
        switch (target.kind) {
            case MultiContentPitchTarget::Kind::TargetMidi:
                edit.kind = ContentNoteValueEdit::Kind::TargetPitch;
                edit.targetMidi = target.value;
                break;
            case MultiContentPitchTarget::Kind::ShiftCents:
                edit.kind = ContentNoteValueEdit::Kind::ShiftCents;
                edit.deltaCents = target.value;
                break;
            case MultiContentPitchTarget::Kind::SetPitchOffset:
                edit.kind = ContentNoteValueEdit::Kind::SetPitchOffset;
                edit.pitchOffset = target.value;
                break;
        }
        keyTargets.request.edits.push_back(std::move(edit));
    }

    for (auto& [key, keyTargets] : byKey) {
        auto snapshot = commands_.readContentSnapshot(key);
        if (snapshot == nullptr)
            return failPlan(plan, Status::MissingContent, key);
        if (snapshot->notesRevision != keyTargets.revision)
            return failPlan(plan, Status::StaleRevision, key);
        if (!indicesInRange(keyTargets.indices, snapshot->notes.size()))
            return failPlan(plan, Status::InvalidSelection, key);
        if (snapshot->pitchCurve == nullptr || snapshot->pitchCurve->size() <= 0)
            return failPlan(plan, Status::Unsupported, key);
        MultiContentKeyPlan keyPlan;
        keyPlan.key = key;
        keyPlan.expectedNotesRevision = keyTargets.revision;
        keyPlan.before = snapshot;
        if (!planValueEditKey(commands_, *snapshot, keyTargets.request, params, withCurves, keyPlan))
            return failPlan(plan, Status::CommitFailed, key);
        plan.keys.push_back(std::move(keyPlan));
    }
    finishPlan(plan);
    return plan;
}

MultiContentEditPlan MultiContentNoteEdit::plan(const MultiContentNoteSelection& selection,
                                                const MultiContentNoteOp& op,
                                                const NoteGeneratorParams& params) const
{
    return planImpl(selection, op, params, true);
}

MultiContentEditPlan MultiContentNoteEdit::planPitchTargets(const std::vector<MultiContentPitchTarget>& targets,
                                                            const NoteGeneratorParams& params) const
{
    return planPitchTargetsImpl(targets, params, true);
}

MultiContentPreview MultiContentNoteEdit::preview(const MultiContentNoteSelection& selection,
                                                  const MultiContentNoteOp& op) const
{
    return previewFromPlan(planImpl(selection, op, NoteGeneratorParams{}, false));
}

MultiContentPreview MultiContentNoteEdit::previewPitchTargets(const std::vector<MultiContentPitchTarget>& targets) const
{
    return previewFromPlan(planPitchTargetsImpl(targets, NoteGeneratorParams{}, false));
}

// ---- Commit -----------------------------------------------------------------------------------------

std::vector<int> MultiContentNoteEdit::reselect(const std::vector<Note>& committedNotes,
                                                const std::vector<Note>& plannedNotes,
                                                const std::vector<int>& plannedIndices)
{
    std::vector<int> indices;
    indices.reserve(plannedIndices.size());
    for (const int planned : plannedIndices) {
        if (planned < 0 || static_cast<std::size_t>(planned) >= plannedNotes.size())
            continue;
        const auto& note = plannedNotes[static_cast<std::size_t>(planned)];
        for (std::size_t i = 0; i < committedNotes.size(); ++i) {
            if (committedNotes[i].startTime == note.startTime && committedNotes[i].endTime == note.endTime) {
                indices.push_back(static_cast<int>(i));
                break;
            }
        }
    }
    normalizeIndices(indices);
    return indices;
}

MultiContentEditResult MultiContentNoteEdit::commit(const MultiContentEditPlan& plan, const juce::String& description)
{
    MultiContentEditResult result;
    result.failedKey = plan.failedKey;
    if (!plan.ready()) {
        result.status = plan.status;
        return result;
    }
    if (!plan.curvesPlanned) {
        // A preview plan has no curves to commit.
        result.status = Status::CommitFailed;
        return result;
    }

    std::vector<ContentMultiCommitEntry> entries;
    for (const auto& key : plan.keys)
        if (key.changed)
            entries.push_back(key.commit);
    auto commit = commands_.commitMultiContentUndoable(std::move(entries), description);
    result.failedKey = commit.failedKey;
    switch (commit.status) {
        case ContentMultiCommitResult::Status::Committed: result.status = Status::Applied; break;
        case ContentMultiCommitResult::Status::NothingToCommit: result.status = Status::NoChange; return result;
        case ContentMultiCommitResult::Status::InvalidRequest: result.status = Status::InvalidSelection; return result;
        case ContentMultiCommitResult::Status::StaleRevision: result.status = Status::StaleRevision; return result;
        case ContentMultiCommitResult::Status::MissingContent: result.status = Status::MissingContent; return result;
        case ContentMultiCommitResult::Status::CommitFailed: result.status = Status::CommitFailed; return result;
    }

    result.undoEntryId = commit.undoEntryId;
    for (auto& [key, snapshot] : commit.snapshots) {
        const auto planned = std::find_if(plan.keys.begin(), plan.keys.end(),
                                          [key = key](const MultiContentKeyPlan& entry) { return entry.key == key; });
        MultiContentEditResult::Key outcome;
        outcome.key = key;
        if (planned != plan.keys.end() && snapshot != nullptr)
            outcome.noteIndices = reselect(snapshot->notes, planned->afterNotes, planned->affectedIndices);
        outcome.snapshot = std::move(snapshot);
        result.keys.push_back(std::move(outcome));
    }
    return result;
}

MultiContentEditResult MultiContentNoteEdit::apply(const MultiContentNoteSelection& selection,
                                                   const MultiContentNoteOp& op,
                                                   const NoteGeneratorParams& params,
                                                   const juce::String& description)
{
    return commit(plan(selection, op, params), description);
}

MultiContentEditResult MultiContentNoteEdit::applyPitchTargets(const std::vector<MultiContentPitchTarget>& targets,
                                                               const NoteGeneratorParams& params,
                                                               const juce::String& description)
{
    return commit(planPitchTargets(targets, params), description);
}

// ---- Queries ----------------------------------------------------------------------------------------

MultiContentParameterSummary MultiContentNoteEdit::summarizeParameters(const MultiContentNoteSelection& selection) const
{
    MultiContentParameterSummary summary;
    for (const auto& [key, entry] : selection.entries()) {
        const auto snapshot = commands_.readContentSnapshot(key);
        if (snapshot == nullptr || snapshot->notesRevision != entry.expectedNotesRevision)
            continue;
        bool counted = false;
        for (const int index : entry.noteIndices) {
            if (index < 0 || static_cast<std::size_t>(index) >= snapshot->notes.size())
                continue;
            const auto& note = snapshot->notes[static_cast<std::size_t>(index)];
            summary.retuneSpeed.accumulate(note.retuneSpeed);
            summary.vibratoDepth.accumulate(note.vibratoDepth);
            summary.vibratoRate.accumulate(note.vibratoRate);
            summary.pitchDriftScale.accumulate(note.pitchDriftScale);
            summary.pitchOffset.accumulate(note.pitchOffset);
            ++summary.noteCount;
            counted = true;
        }
        if (counted)
            ++summary.contentCount;
    }
    return summary;
}

MultiContentCapabilities MultiContentNoteEdit::capabilities(const MultiContentNoteSelection& selection) const
{
    MultiContentCapabilities caps;
    caps.spansMultipleContents = selection.spansMultipleContents();
    if (selection.empty())
        return caps;

    bool allHaveCurves = true;
    bool allHaveKeys = true;
    for (const auto& [key, entry] : selection.entries()) {
        const auto snapshot = commands_.readContentSnapshot(key);
        const auto fail = [&caps, key = key](Status status) {
            caps.status = status;
            caps.failedKey = key;
            return caps;
        };
        if (snapshot == nullptr)
            return fail(Status::MissingContent);
        if (snapshot->notesRevision != entry.expectedNotesRevision)
            return fail(Status::StaleRevision);
        if (!indicesInRange(entry.noteIndices, snapshot->notes.size()))
            return fail(Status::InvalidSelection);
        allHaveCurves = allHaveCurves && snapshot->pitchCurve != nullptr && snapshot->pitchCurve->size() > 0;
        allHaveKeys = allHaveKeys && snapshot->detectedKey.origin != Origin::Unset;
    }
    caps.status = Status::Ready;
    caps.deleteNotes = true;
    caps.transpose = allHaveCurves;
    caps.setParameters = allHaveCurves;
    caps.snapToScale = allHaveCurves;
    caps.snapToOwnKey = allHaveCurves && allHaveKeys;
    return caps;
}

} // namespace OpenTune
