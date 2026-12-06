// SPDX-License-Identifier: AGPL-3.0-or-later
// Multi-content note editing: the atomic multi-content commit command
// (runMultiContentCommit through ContentEditCommands::commitMultiContentUndoable),
// the MultiContentNoteEdit service and the document-scoped command router.

#include "InMemoryContentEditCommands.h"
#include "Content/RoutedContentEditCommands.h"
#include "Utils/MultiContentNoteEdit.h"
#include "Utils/SelectedNoteDeleteEdit.h"
#include "Utils/SelectedNoteParameterEdit.h"

#include <juce_events/juce_events.h>

#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace OpenTune;
using namespace OpenTune::TestSupport;

int failures = 0;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << "\n";
    }
}

const ContentKey kKeyA{DomainKind::StandaloneClip, 11, 0};
const ContentKey kKeyB{DomainKind::StandaloneClip, 22, 0};
const ContentKey kKeyC{DomainKind::StandaloneClip, 33, 0};

bool sameNote(const Note& left, const Note& right)
{
    return left.startTime == right.startTime && left.endTime == right.endTime && left.pitch == right.pitch
        && left.pitchOffset == right.pitchOffset && left.originalPitch == right.originalPitch
        && left.retuneSpeed == right.retuneSpeed && left.vibratoDepth == right.vibratoDepth
        && left.vibratoRate == right.vibratoRate && left.pitchDriftScale == right.pitchDriftScale;
}

bool sameNotes(const std::vector<Note>& left, const std::vector<Note>& right)
{
    if (left.size() != right.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (!sameNote(left[i], right[i]))
            return false;
    return true;
}

bool sameSegments(const std::vector<PitchCorrectionSegment>& left, const std::vector<PitchCorrectionSegment>& right)
{
    if (left.size() != right.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto& a = left[i];
        const auto& b = right[i];
        if (a.startFrame != b.startFrame || a.endFrame != b.endFrame || a.f0Data != b.f0Data || a.source != b.source)
            return false;
    }
    return true;
}

std::vector<PitchCorrectionSegment> segmentsOf(const ContentCommitSnapshot& snapshot)
{
    return snapshot != nullptr && snapshot->pitchCurve != nullptr ? snapshot->pitchCurve->getCorrectionSegments()
                                                                  : std::vector<PitchCorrectionSegment>{};
}

// Three notes on a 300-frame curve (hop 10 @ 1 kHz: one frame per 10 ms).
EditableContentSnapshot makeSnapshot(float basePitch, float retuneSpeed = 0.15f)
{
    EditableContentSnapshot snapshot;
    Note first;
    first.startTime = 0.2;
    first.endTime = 0.5;
    first.pitch = basePitch;
    first.originalPitch = 220.0f;
    first.retuneSpeed = retuneSpeed;
    first.vibratoDepth = 0.0f;
    first.vibratoRate = 7.5f;
    Note second = first;
    second.startTime = 0.55;
    second.endTime = 0.8;
    second.pitch = basePitch * 1.122f;
    Note third = first;
    third.startTime = 2.0;
    third.endTime = 2.3;
    third.pitch = basePitch * 1.26f;
    snapshot.notes = {first, second, third};
    snapshot.notesRevision = 5;

    std::vector<float> originalF0(300, 220.0f);
    std::vector<float> originalEnergy(300, 1.0f);
    PitchCorrectionSegment crossing(0, 10, std::vector<float>(10, 225.0f), PitchCorrectionSegment::Source::HandDraw);
    crossing.baseF0Data = std::vector<float>(10, 215.0f);
    snapshot.pitchCurve = std::make_shared<const PitchCurveSnapshot>(
        std::move(originalF0), std::move(originalEnergy), std::vector<PitchCorrectionSegment>{std::move(crossing)},
        10, 1000.0);
    return snapshot;
}

struct Fixture
{
    UndoManager undo;
    std::shared_ptr<InMemoryContentStore> store = std::make_shared<InMemoryContentStore>();
    std::shared_ptr<InMemoryContentEditCommands> commands;

    Fixture()
    {
        store->put(kKeyA, makeSnapshot(246.94f));
        store->put(kKeyB, makeSnapshot(196.0f, 0.5f));
        store->put(kKeyC, makeSnapshot(329.63f));
        commands = std::make_shared<InMemoryContentEditCommands>(store, undo);
    }

    MultiContentNoteSelection selectAll(const std::vector<ContentKey>& keys, const std::vector<int>& indices) const
    {
        MultiContentNoteSelection selection;
        for (const auto key : keys)
            selection.add(key, store->get(key)->notesRevision, indices);
        return selection;
    }
};

// ---- the command ----------------------------------------------------------------------------------------

void testOneUndoEntryForNKeys()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    const auto before = f.store->contents;
    const auto selection = f.selectAll({kKeyA, kKeyB, kKeyC}, {0, 1});
    const auto result = edit.apply(selection, MultiContentNoteOp::shiftSemitones(1.0), NoteGeneratorParams{}, "Move note");

    expect(result.applied(), "transpose across three keys applies");
    expect(f.undo.size() == 1 && f.undo.cursor() == 1, "three keys push exactly one undo entry");
    expect(result.undoEntryId == f.undo.entryIdAt(0), "result reports the undo entry id");
    expect(result.keys.size() == 3, "three committed keys reported");
    expect(f.store->notified.size() == 3, "edit-completed notification once per key");
    expect(f.store->batchBegins == 1 && f.store->batchEnds == 1 && f.store->batchDepth == 0,
           "one balanced edit batch around the per-key commits");
    expect(std::all_of(f.store->commitBatchDepths.begin(), f.store->commitBatchDepths.end(),
                       [](int depth) { return depth == 1; }),
           "every per-key commit runs inside the batch");
    for (const auto& key : result.keys) {
        expect(key.noteIndices == std::vector<int>({0, 1}), "re-selection indices of the moved notes");
        const auto& notes = f.store->get(key.key)->notes;
        const auto& old = before.at(key.key)->notes;
        expect(std::abs(notes[0].pitchOffset - (old[0].pitchOffset + 1.0f)) < 1.0e-6f
                   && std::abs(notes[1].pitchOffset - (old[1].pitchOffset + 1.0f)) < 1.0e-6f,
               "selected notes moved by one semitone");
        expect(sameNote(notes[2], old[2]), "unselected note untouched");
    }
}

void testUndoRedoRestoresEveryKey()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    const auto before = f.store->contents;
    const auto result = edit.apply(f.selectAll({kKeyA, kKeyB, kKeyC}, {0, 2}),
                                   MultiContentNoteOp::shiftCents(-250.0), NoteGeneratorParams{}, "Move note");
    expect(result.applied(), "transpose applies");
    const auto after = f.store->contents;

    f.undo.undo();
    for (const auto key : {kKeyA, kKeyB, kKeyC}) {
        expect(sameNotes(f.store->get(key)->notes, before.at(key)->notes), "undo restores the notes of every key");
        expect(sameSegments(segmentsOf(f.store->get(key)), segmentsOf(before.at(key))),
               "undo restores the correction segments of every key");
    }
    f.undo.redo();
    for (const auto key : {kKeyA, kKeyB, kKeyC}) {
        expect(sameNotes(f.store->get(key)->notes, after.at(key)->notes), "redo restores the edited notes");
        expect(sameSegments(segmentsOf(f.store->get(key)), segmentsOf(after.at(key))), "redo restores the edited curve");
    }
}

void testFailureOnKeyRollsBackEarlierKeys()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    const auto before = f.store->contents;
    f.store->failCommitsFor.insert(kKeyC); // the last key in key order
    const auto result = edit.apply(f.selectAll({kKeyA, kKeyB, kKeyC}, {0, 1}),
                                   MultiContentNoteOp::shiftCents(100.0), NoteGeneratorParams{}, "Move note");
    expect(result.status == MultiContentEditStatus::CommitFailed, "a failing key fails the whole edit");
    expect(result.failedKey == kKeyC, "the failing key is reported");
    expect(f.undo.size() == 0, "nothing is pushed on failure");
    expect(f.store->notified.empty(), "no edit-completed notification on failure");
    for (const auto key : {kKeyA, kKeyB}) {
        expect(sameNotes(f.store->get(key)->notes, before.at(key)->notes), "earlier key notes rolled back");
        expect(sameSegments(segmentsOf(f.store->get(key)), segmentsOf(before.at(key))), "earlier key curve rolled back");
    }
    expect(f.store->batchDepth == 0, "batch closed after rollback");
}

void testStaleRevisionAbortsWithNothingChanged()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    auto selection = f.selectAll({kKeyA, kKeyC}, {0});
    selection.add(kKeyB, f.store->get(kKeyB)->notesRevision + 1, {0}); // stale
    const auto result = edit.apply(selection, MultiContentNoteOp::shiftCents(100.0), NoteGeneratorParams{}, "Move");
    expect(result.status == MultiContentEditStatus::StaleRevision && result.failedKey == kKeyB,
           "a stale key aborts planning");
    expect(f.store->commitLog.empty() && f.undo.size() == 0, "nothing committed for a stale plan");

    // The commit re-checks: a key that changes between plan and commit aborts every key.
    const auto fresh = f.selectAll({kKeyA, kKeyB, kKeyC}, {0});
    const auto plan = edit.plan(fresh, MultiContentNoteOp::shiftCents(100.0), NoteGeneratorParams{});
    expect(plan.ready(), "fresh plan is ready");
    auto bumped = *f.store->get(kKeyB);
    ++bumped.notesRevision;
    f.store->put(kKeyB, bumped);
    const auto committed = edit.commit(plan, "Move");
    expect(committed.status == MultiContentEditStatus::StaleRevision && committed.failedKey == kKeyB,
           "commit-time revision check fails the edit");
    expect(f.store->commitLog.empty() && f.undo.size() == 0, "nothing applied when one key went stale before commit");
}

void testSharedContentDeduplicated()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    const auto revision = f.store->get(kKeyA)->notesRevision;
    const float offset = f.store->get(kKeyA)->notes[0].pitchOffset;
    MultiContentNoteSelection selection;
    selection.add(kKeyA, revision, {0});    // reached from track 1
    selection.add(kKeyA, revision, {1, 0}); // the same content reached from track 2
    expect(selection.keyCount() == 1 && selection.noteCount() == 2, "shared content is one key with unioned indices");
    const auto result = edit.apply(selection, MultiContentNoteOp::shiftSemitones(1.0), NoteGeneratorParams{}, "Move");
    expect(result.applied() && f.store->commitLog.size() == 1, "shared content committed once");
    expect(std::abs(f.store->get(kKeyA)->notes[0].pitchOffset - (offset + 1.0f)) < 1.0e-6f,
           "shared content moved once, not twice");

    // The command itself refuses a repeated key before applying anything.
    ContentMultiCommitEntry entry;
    entry.key = kKeyB;
    entry.notes = f.store->get(kKeyB)->notes;
    entry.noteRanges = {{0.2, 0.5}};
    const auto log = f.store->commitLog.size();
    const auto refused = f.commands->commitMultiContentUndoable({entry, entry}, "Twice");
    expect(refused.status == ContentMultiCommitResult::Status::InvalidRequest && refused.failedIndex == 1,
           "repeated key refused");
    expect(f.store->commitLog.size() == log, "nothing applied for a repeated key");
}

void testSelectionModel()
{
    MultiContentNoteSelection selection;
    selection.add(kKeyB, 3, {4, -1, 2, 4});
    selection.add(kKeyA, 7, {1});
    expect(selection.find(kKeyB)->noteIndices == std::vector<int>({2, 4}), "indices sorted, unique, non-negative");
    expect(selection.primaryKey() == kKeyA, "primary falls back to the first key");
    selection.setPrimaryKey(kKeyB);
    expect(selection.primaryKey() == kKeyB, "explicit primary key");
    selection.toggle(kKeyB, 3, 2);
    expect(!selection.contains(kKeyB, 2) && selection.contains(kKeyB, 4), "toggle removes a selected note");
    selection.toggle(kKeyB, 3, 9);
    expect(selection.contains(kKeyB, 9), "toggle adds a note");
    selection.add(kKeyB, 4, {0});
    expect(selection.find(kKeyB)->noteIndices == std::vector<int>({0}), "a newer revision replaces older indices");
    expect(selection.dropIfStale(kKeyA, 8) && selection.keyCount() == 1, "stale key dropped");
    expect(!selection.dropIfStale(kKeyB, 4), "current key kept");
}

// ---- planner parity with the single-content paths ------------------------------------------------------

void testParameterParity()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    NoteGeneratorParams params;
    params.retuneSpeed = 0.3f;
    params.vibratoDepth = 10.0f;
    params.vibratoRate = 6.0f;
    const auto snapshot = f.store->get(kKeyA);
    const std::vector<int> indices{0, 2};
    const auto patch = planSelectedNoteParameterEdit(*f.commands, kKeyA, *snapshot, indices, snapshot->notesRevision,
                                                     AudioEditingScheme::ParameterId::RetuneSpeed, 0.8f,
                                                     params.retuneSpeed, params.vibratoDepth, params.vibratoRate);
    const auto plan = edit.plan(f.selectAll({kKeyA}, indices),
                                MultiContentNoteOp::setParameter(AudioEditingScheme::ParameterId::RetuneSpeed, 0.8f),
                                params);
    expect(patch && patch->changed && plan.ready() && plan.keys.size() == 1, "parameter plans exist");
    if (patch && plan.ready()) {
        const auto& commit = plan.keys.front().commit;
        expect(sameNotes(commit.notes, patch->afterNotes), "parameter: same notes as the single-content planner");
        expect(sameSegments(commit.segments, patch->afterSegments), "parameter: same segments");
        expect(commit.writes.size() == patch->affectedRanges.size(), "parameter: same write count");
        for (std::size_t i = 0; i < commit.writes.size() && i < patch->affectedRanges.size(); ++i)
            expect(commit.writes[i].startFrame == patch->affectedRanges[i].startFrame
                       && commit.writes[i].endFrameExclusive == patch->affectedRanges[i].endFrameExclusive,
                   "parameter: same write regions");
        expect(commit.noteRanges.size() == patch->noteRanges.size() && commit.joinAt == patch->joinAt,
               "parameter: same N and join boundaries");
    }
}

void testDeleteParity()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    const auto snapshot = f.store->get(kKeyB);
    const std::vector<int> indices{1};
    auto single = planSelectedNoteDelete(*snapshot, indices, snapshot->notesRevision);
    const auto plan = edit.plan(f.selectAll({kKeyB}, indices), MultiContentNoteOp::deleteNotes(), NoteGeneratorParams{});
    const auto* curve = std::get_if<SelectedNotePitchCurveDelete>(&single.edit);
    expect(single.status == SelectedNoteDeleteStatus::Ready && curve != nullptr && plan.ready(), "delete plans exist");
    if (curve != nullptr && plan.ready()) {
        const auto& key = plan.keys.front();
        expect(sameNotes(key.commit.notes, curve->afterNotes), "delete: same notes in N");
        expect(sameSegments(key.commit.segments, curve->afterSegments), "delete: same cleared segments");
        expect(key.commit.writes.size() == curve->writes.size(), "delete: same writes");
        expect(key.afterNotes.size() == 2 && key.affectedIndices.empty(), "delete: preview drops the note");
    }
    const auto result = edit.commit(plan, "Delete note");
    expect(result.applied() && f.store->get(kKeyB)->notes.size() == 2, "delete committed");
    f.undo.undo();
    expect(sameNotes(f.store->get(kKeyB)->notes, snapshot->notes), "delete undone");
}

void testTransposeParity()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    NoteGeneratorParams params;
    const auto snapshot = f.store->get(kKeyC);
    // The piano-roll value gesture, by hand: planNoteValueEdit, N, frame bodies, planNoteCorrectionInRanges.
    ContentNoteValueEditRequest request;
    for (const std::size_t position : {std::size_t{0}, std::size_t{1}}) {
        ContentNoteValueEdit valueEdit;
        valueEdit.kind = ContentNoteValueEdit::Kind::ShiftCents;
        valueEdit.position = position;
        valueEdit.deltaCents = 300.0;
        request.edits.push_back(valueEdit);
    }
    const auto valuePlan = f.commands->planNoteValueEdit(snapshot->notes, request);
    std::vector<NoteRangeSeconds> noteRanges;
    for (const auto position : valuePlan.changedPositions)
        noteRanges.push_back({snapshot->notes[position].startTime, snapshot->notes[position].endTime});
    const auto ranges = ContentEditCommands::noteFrameRanges(*snapshot->pitchCurve, valuePlan.notes,
                                                             valuePlan.changedPositions);
    const auto correction = ContentEditCommands::planNoteCorrectionInRanges(*snapshot, valuePlan.notes, ranges,
                                                                            noteRanges, params);
    const auto plan = edit.plan(f.selectAll({kKeyC}, {0, 1}), MultiContentNoteOp::shiftCents(300.0), params);
    expect(correction.has_value() && plan.ready(), "transpose plans exist");
    if (correction && plan.ready()) {
        const auto& commit = plan.keys.front().commit;
        expect(sameNotes(commit.notes, valuePlan.notes), "transpose: same notes");
        expect(sameSegments(commit.segments, correction->segments), "transpose: same segments");
        expect(commit.joinAt == correction->joinAt && commit.writes.size() == correction->writes.size(),
               "transpose: same writes and joins");
    }

    // Preview: notes only, nothing committed.
    const auto preview = edit.preview(f.selectAll({kKeyC}, {0, 1}), MultiContentNoteOp::shiftCents(300.0));
    expect(preview.status == MultiContentEditStatus::Ready && preview.keys.size() == 1, "preview ready");
    if (const auto* key = preview.find(kKeyC)) {
        expect(sameNotes(key->notes, valuePlan.notes), "preview notes equal the planned notes");
        const auto previewSnapshot = MultiContentPreview::makeSnapshot(*key);
        expect(previewSnapshot != nullptr && sameNotes(previewSnapshot->notes, valuePlan.notes)
                   && previewSnapshot->pitchCurve == snapshot->pitchCurve,
               "preview snapshot carries the preview notes and the base curve");
    }
    expect(f.store->commitLog.empty(), "preview commits nothing");
}

void testSnapToScaleWiring()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    ScaleSnapConfig scale;
    scale.root = 2;
    scale.mode = ScaleMode::Major;
    const auto plan = edit.plan(f.selectAll({kKeyA}, {1, 2}), MultiContentNoteOp::snapToScale(scale),
                                NoteGeneratorParams{});
    expect(f.commands->autoSnapCalls.size() == 1, "snap goes through planAutoSnap");
    if (!f.commands->autoSnapCalls.empty()) {
        const auto& call = f.commands->autoSnapCalls.front();
        expect(call.targets && *call.targets == std::vector<std::size_t>({1, 2}), "snap targets are the selection");
        expect(call.scale.root == 2 && call.scale.mode == ScaleMode::Major, "snap uses the given scale");
    }
    expect(plan.status == MultiContentEditStatus::NoChange, "a NoChange auto-snap plan changes nothing");

    const auto ownKey = edit.plan(f.selectAll({kKeyA}, {1}), MultiContentNoteOp::snapToScale(), NoteGeneratorParams{});
    expect(ownKey.status == MultiContentEditStatus::Unsupported && ownKey.failedKey == kKeyA,
           "snapping to the content's own key needs a detected key");
}

// ---- pitch targets, queries --------------------------------------------------------------------------

void testPitchTargets()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    const auto revA = f.store->get(kKeyA)->notesRevision;
    const auto revB = f.store->get(kKeyB)->notesRevision;
    std::vector<MultiContentPitchTarget> targets{
        {kKeyA, 0, revA, MultiContentPitchTarget::Kind::TargetMidi, 64.0},
        {kKeyB, 1, revB, MultiContentPitchTarget::Kind::ShiftCents, 300.0},
    };
    const auto result = edit.applyPitchTargets(targets, NoteGeneratorParams{}, "Harmony");
    expect(result.applied() && f.undo.size() == 1 && result.keys.size() == 2, "pitch targets: one undo entry");
    const auto& noteA = f.store->get(kKeyA)->notes[0];
    expect(std::abs(PitchUtils::freqToMidi(noteA.getAdjustedPitch()) - 64.0f) < 1.0e-3f, "target MIDI applied");
    expect(std::abs(f.store->get(kKeyB)->notes[1].pitchOffset - 3.0f) < 1.0e-6f, "shift applied");

    auto conflicting = targets;
    conflicting.push_back({kKeyA, 1, revA + 1, MultiContentPitchTarget::Kind::ShiftCents, 100.0});
    expect(edit.planPitchTargets(conflicting, NoteGeneratorParams{}).status == MultiContentEditStatus::InvalidSelection,
           "conflicting revisions for one key are refused");
    auto duplicate = targets;
    duplicate.push_back(targets.front());
    expect(edit.planPitchTargets(duplicate, NoteGeneratorParams{}).status == MultiContentEditStatus::InvalidSelection,
           "two targets for one note are refused");
}

void testSummaryAndCapabilities()
{
    Fixture f;
    MultiContentNoteEdit edit(*f.commands);
    const auto selection = f.selectAll({kKeyA, kKeyB}, {0});
    const auto summary = edit.summarizeParameters(selection);
    expect(summary.contentCount == 2 && summary.noteCount == 2, "summary counts");
    expect(summary.retuneSpeed.mixed && !summary.retuneSpeed.hasValue(), "different retune speeds are mixed");
    expect(summary.vibratoRate.hasValue() && *summary.vibratoRate.value == 7.5f, "equal vibrato rates are one value");

    auto caps = edit.capabilities(selection);
    expect(caps.status == MultiContentEditStatus::Ready && caps.spansMultipleContents && caps.transpose
               && caps.deleteNotes && caps.setParameters && caps.snapToScale && !caps.snapToOwnKey,
           "capabilities of analysed contents without keys");

    auto noCurve = *f.store->get(kKeyB);
    noCurve.pitchCurve = nullptr;
    f.store->put(kKeyB, noCurve);
    caps = edit.capabilities(selection);
    expect(caps.deleteNotes && !caps.transpose && !caps.setParameters, "no pitch curve: delete only");
    const auto refused = edit.plan(selection, MultiContentNoteOp::shiftCents(100.0), NoteGeneratorParams{});
    expect(refused.status == MultiContentEditStatus::Unsupported && refused.failedKey == kKeyB,
           "transpose refused for a content without a curve");

    MultiContentNoteSelection stale;
    stale.add(kKeyA, 999, {0});
    expect(edit.capabilities(stale).status == MultiContentEditStatus::StaleRevision, "stale selection reported");
}

// ---- document-scoped undo -------------------------------------------------------------------------------

// Two "processors" share one document (store) and one document undo manager; actions capture the router.
void testActionOutlivesIssuingInstance()
{
    UndoManager documentUndo;
    auto store = std::make_shared<InMemoryContentStore>();
    store->put(kKeyA, makeSnapshot(246.94f));
    store->put(kKeyB, makeSnapshot(196.0f));
    const auto original = store->contents;
    auto router = std::make_shared<RoutedContentEditCommands>();
    auto first = std::make_shared<InMemoryContentEditCommands>(store, documentUndo);
    auto second = std::make_shared<InMemoryContentEditCommands>(store, documentUndo);
    first->setActionCommands(router);
    second->setActionCommands(router);
    int firstOwner = 0;
    int secondOwner = 0;
    router->registerDelegate(&firstOwner, first);
    router->registerDelegate(&secondOwner, second);

    MultiContentNoteEdit edit(*first);
    MultiContentNoteSelection selection;
    selection.add(kKeyA, store->get(kKeyA)->notesRevision, {0});
    selection.add(kKeyB, store->get(kKeyB)->notesRevision, {1});
    const auto result = edit.apply(selection, MultiContentNoteOp::shiftSemitones(2.0), NoteGeneratorParams{}, "Move");
    expect(result.applied() && documentUndo.size() == 1, "edit from the first instance lands in the document history");
    const auto edited = store->contents;

    // The issuing instance goes away (track deleted): unregister, then destroy.
    router->unregisterDelegate(&firstOwner);
    std::weak_ptr<InMemoryContentEditCommands> firstAlive = first;
    first.reset();
    expect(firstAlive.expired(), "the issuing instance's commands are gone");

    documentUndo.undo();
    for (const auto key : {kKeyA, kKeyB})
        expect(sameNotes(store->get(key)->notes, original.at(key)->notes),
               "undo after the issuing instance died restores both contents");
    documentUndo.redo();
    for (const auto key : {kKeyA, kKeyB})
        expect(sameNotes(store->get(key)->notes, edited.at(key)->notes), "redo through the surviving instance");

    // No instance left: replays fail cleanly and change nothing.
    router->unregisterDelegate(&secondOwner);
    expect(!router->hasDelegate(), "router empty");
    const auto log = store->commitLog.size();
    documentUndo.undo();
    expect(store->commitLog.size() == log, "no instance: undo is a clean no-op");
    expect(router->readContentSnapshot(kKeyA) == nullptr, "no instance: reads fail cleanly");

    // Prune when a modification dies: the composite entry depends on both contents.
    documentUndo.redo();
    expect(documentUndo.pruneActionsDependingOnContents({kKeyB}) == 1 && documentUndo.size() == 0,
           "the multi-content entry is pruned when one of its contents is destroyed");
    second->setActionCommands(nullptr);
}

void testRouterBatchPairing()
{
    UndoManager undo;
    auto store = std::make_shared<InMemoryContentStore>();
    auto delegate = std::make_shared<InMemoryContentEditCommands>(store, undo);
    RoutedContentEditCommands router;
    int owner = 0;
    router.registerDelegate(&owner, delegate);
    {
        ContentEditBatchScope outer(router);
        router.unregisterDelegate(&owner); // the delegate goes away inside the batch
        ContentEditBatchScope inner(router); // no delegate: still balanced
    }
    expect(store->batchBegins == 1 && store->batchEnds == 1 && store->batchDepth == 0,
           "router sends each batch end to the delegate that received the begin");
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    testOneUndoEntryForNKeys();
    testUndoRedoRestoresEveryKey();
    testFailureOnKeyRollsBackEarlierKeys();
    testStaleRevisionAbortsWithNothingChanged();
    testSharedContentDeduplicated();
    testSelectionModel();
    testParameterParity();
    testDeleteParity();
    testTransposeParity();
    testSnapToScaleWiring();
    testPitchTargets();
    testSummaryAndCapabilities();
    testActionOutlivesIssuingInstance();
    testRouterBatchPairing();
    if (failures != 0) {
        std::cerr << failures << " multi-content note edit check(s) failed\n";
        return 1;
    }
    std::cout << "MultiContentNoteEditTests passed\n";
    return 0;
}
