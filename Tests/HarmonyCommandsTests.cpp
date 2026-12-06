// SPDX-License-Identifier: AGPL-3.0-or-later
// Harmony command layer (Utils/HarmonyTools/HarmonyCommands) over a stubbed ContentEditCommands:
// one undo entry per command, undo restores, dryRun commits nothing, skipped / out-of-scale
// reporting, ARA contents reject the timing tools, quantize goes through ONE multi-content commit;
// the cross-track (*AcrossContents) forms commit several contents as ONE undo step.

#include "ContentEditCommandsStub.h"
#include "InMemoryContentEditCommands.h"

#include "Content/EditableContentSnapshot.h"
#include "Utils/HarmonyTools/HarmonyCommands.h"
#include "Utils/PitchUtils.h"
#include "Utils/TimeGridEditAction.h"
#include "Utils/TuningConfig.h"
#include "Utils/UndoManager.h"

#include <cmath>
#include <iostream>
#include <map>
#include <memory>
#include <string>

namespace {

using namespace OpenTune;
using namespace OpenTune::HarmonyTools;

int failures = 0;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << "\n";
    }
}

bool near(double a, double b, double tolerance = 1.0e-6)
{
    return std::abs(a - b) <= tolerance;
}

using SnapshotPtr = std::shared_ptr<const EditableContentSnapshot>;

/** Swaps a content's whole snapshot (the stand-in for PianoRollEditAction / TimeGridEditAction). */
class FakeCommands;

class SnapshotSwapAction final : public UndoAction
{
public:
    SnapshotSwapAction(FakeCommands& owner, ContentKey key, SnapshotPtr before, SnapshotPtr after,
                       juce::String description)
        : owner_(owner), key_(key), before_(std::move(before)), after_(std::move(after)),
          description_(std::move(description))
    {
    }
    void undo() override;
    void redo() override;
    juce::String getDescription() const override { return description_; }

private:
    FakeCommands& owner_;
    ContentKey key_;
    SnapshotPtr before_;
    SnapshotPtr after_;
    juce::String description_;
};

class FakeCommands final : public TestSupport::ContentEditCommandsStub
{
public:
    std::map<ContentKey, SnapshotPtr> contents;
    UndoManager undo;
    std::weak_ptr<ContentEditCommands> self;
    int noteCommits = 0;
    int gridCommits = 0;
    int multiGridCommits = 0;
    std::size_t lastMultiEntryCount = 0;
    juce::String lastDescription;

    ContentEditCommitResult commitNotesAndSegmentsUndoableInRanges(
        ContentKey key, std::vector<Note> notes, std::vector<PitchCorrectionSegment>,
        const std::vector<ContentEditRangeFrames>&, std::vector<NoteRangeSeconds> noteRanges,
        const juce::String& description, std::vector<int>) override
    {
        auto found = contents.find(key);
        if (found == contents.end() || noteRanges.empty())
            return {};
        auto after = std::make_shared<EditableContentSnapshot>(*found->second);
        after->notes = std::move(notes);
        ++after->notesRevision;
        undo.addAction(std::make_unique<SnapshotSwapAction>(*this, key, found->second, after, description));
        found->second = after;
        ++noteCommits;
        lastDescription = description;
        ContentEditCommitResult result;
        result.snapshot = after;
        return result;
    }

    bool setTimeGrid(ContentKey key, std::shared_ptr<const TimeGridSnapshot> grid) override
    {
        auto found = contents.find(key);
        if (found == contents.end() || grid == nullptr)
            return false;
        auto after = std::make_shared<EditableContentSnapshot>(*found->second);
        after->timeGrid = std::move(grid);
        ++after->timeGridRevision;
        found->second = after;
        return true;
    }

    TimeGridEditAction* commitTimeGridEdit(ContentKey key, std::shared_ptr<const TimeGridSnapshot> before,
                                           std::shared_ptr<const TimeGridSnapshot> after,
                                           const juce::String& description) override
    {
        if (!setTimeGrid(key, after))
            return nullptr;
        auto action = std::make_unique<TimeGridEditAction>(self.lock(), key, description, before, after);
        auto* pointer = action.get();
        undo.addAction(std::move(action));
        ++gridCommits;
        lastDescription = description;
        return pointer;
    }

    ContentTimeGridMultiCommitResult commitTimeGridEditsUndoable(std::vector<ContentTimeGridEditEntry> entries,
                                                                 const juce::String& description) override
    {
        ++multiGridCommits;
        lastMultiEntryCount = entries.size();
        lastDescription = description;
        ContentTimeGridMultiCommitResult result;
        std::vector<std::unique_ptr<UndoAction>> actions;
        for (auto& entry : entries) {
            setTimeGrid(entry.key, entry.after);
            actions.push_back(
                std::make_unique<TimeGridEditAction>(self.lock(), entry.key, description, entry.before, entry.after));
        }
        result.undoEntryId = undo.addActions(std::move(actions));
        result.status = ContentTimeGridMultiCommitResult::Status::Committed;
        return result;
    }

    void restore(ContentKey key, SnapshotPtr snapshot) { contents[key] = std::move(snapshot); }
};

void SnapshotSwapAction::undo() { owner_.restore(key_, before_); }
void SnapshotSwapAction::redo() { owner_.restore(key_, after_); }

Note noteAt(double start, double end, double midi)
{
    Note note;
    note.startTime = start;
    note.endTime = end;
    note.pitch = midi > 0.0 ? PitchUtils::midiToFreq(static_cast<float>(midi), TuningConfig::currentTuningHz()) : 0.0f;
    note.originalPitch = note.pitch;
    return note;
}

ContentKey standaloneKey(std::uint64_t id)
{
    return ContentKey{DomainKind::StandaloneClip, id, 0};
}

std::shared_ptr<EditableContentSnapshot> makeSnapshot(std::vector<Note> notes, double duration = 10.0)
{
    auto snapshot = std::make_shared<EditableContentSnapshot>();
    snapshot->notes = std::move(notes);
    snapshot->timeGrid = TimeGridSnapshot::makeIdentity(duration);
    snapshot->notesRevision = 1;
    return snapshot;
}

ContentTimelineProjection projectionAt(double timelineStart, double duration = 10.0)
{
    ContentTimelineProjection projection;
    projection.timelineStartSeconds = timelineStart;
    projection.timelineDurationSeconds = duration;
    projection.contentStartSeconds = 0.0;
    projection.contentDurationSeconds = duration;
    return projection;
}

double effectiveMidi(const Note& note)
{
    return PitchUtils::freqToMidi(note.getAdjustedPitch(), TuningConfig::currentTuningHz());
}

ScaleSnapConfig cMajor()
{
    ScaleSnapConfig scale;
    scale.root = 0;
    scale.mode = ScaleMode::Major;
    return scale;
}

void testScaleDegreeShift()
{
    auto fake = std::make_shared<FakeCommands>();
    fake->self = fake;
    const auto key = standaloneKey(1);
    // E4, F#4 (out of C major), G4, an unvoiced note.
    fake->contents[key] = makeSnapshot({noteAt(0.0, 0.4, 64), noteAt(0.5, 0.9, 66), noteAt(1.0, 1.4, 67),
                                        noteAt(1.5, 1.9, 0)});
    const auto original = fake->contents[key];

    HarmonyPitchCommandOptions options;
    options.description = "Shift a third up";
    const auto third = scaleStepShiftForInterval(3);
    expect(third.scaleSteps == 2 && third.octaves == 0, "interval 3 is two scale steps");

    // dryRun: the same plan, nothing committed.
    options.dryRun = true;
    auto dry = shiftNotesByScaleSteps(*fake, key, *original, std::nullopt, third, cMajor(), options);
    expect(dry.status == HarmonyCommandStatus::Committed, "dryRun predicts a commit");
    expect(fake->noteCommits == 0 && fake->undo.cursor() == 0, "dryRun commits nothing");
    expect(dry.changedNoteIndices.size() == 3, "dryRun lists the three voiced notes");

    options.dryRun = false;
    auto result = shiftNotesByScaleSteps(*fake, key, *original, std::nullopt, third, cMajor(), options);
    expect(result.committed(), "scale shift commits");
    expect(fake->noteCommits == 1 && fake->undo.cursor() == 1, "scale shift is one undo entry");
    expect(fake->lastDescription == "Shift a third up", "the undo entry carries the description");
    expect(result.outOfScaleCount == 1, "F#4 is reported out of scale");
    const auto counts = countSkipped(result.plan);
    expect(counts.noPitch == 1 && result.plan.skipped.size() == 1, "the unvoiced note is skipped (NoPitch)");
    const auto& after = fake->contents[key]->notes;
    expect(near(effectiveMidi(after[0]), 67.0, 1e-3), "E4 + third = G4");
    expect(near(effectiveMidi(after[1]), 70.0, 1e-3), "F#4 + third = A#4 (keeps distance to F)");
    expect(near(effectiveMidi(after[2]), 71.0, 1e-3), "G4 + third = B4");
    expect(!(after[3].pitch > 0.0f) && near(after[3].pitchOffset, 0.0, 0.0), "the unvoiced note is unchanged");

    fake->undo.undo();
    expect(fake->contents[key] == original, "one undo restores the notes");

    // A selection restricts the edit; out-of-range indices are skipped.
    auto selected = shiftNotesByScaleSteps(*fake, key, *original, std::vector<std::size_t>{2, 9},
                                           ScaleStepShift{-1, 0}, cMajor(), options);
    expect(selected.committed() && selected.changedNoteIndices == std::vector<std::size_t>{2},
           "only the selected note changes");
    expect(countSkipped(selected.plan).invalidIndex == 1, "an index beyond the notes is reported");
    expect(near(effectiveMidi(fake->contents[key]->notes[2]), 65.0, 1e-3), "G4 - one step = F4");

    // No shift: nothing to commit.
    const auto undoBefore = fake->undo.cursor();
    auto none = shiftNotesByScaleSteps(*fake, key, *fake->contents[key], std::nullopt, ScaleStepShift{0, 0},
                                       cMajor(), options);
    expect(none.status == HarmonyCommandStatus::NoChange && fake->undo.cursor() == undoBefore,
           "a zero shift commits nothing");

    // Octave down in chromatic (the fallback for a content without key).
    auto octave = shiftNotesByScaleSteps(*fake, key, *original, std::vector<std::size_t>{0}, ScaleStepShift{0, -1},
                                         harmonyScaleOrChromatic(std::nullopt), options);
    expect(octave.committed() && near(effectiveMidi(fake->contents[key]->notes[0]), 52.0, 1e-3),
           "octave down moves 12 semitones");

    // An empty content.
    auto empty = shiftNotesByScaleSteps(*fake, key, *makeSnapshot({}), std::nullopt, third, cMajor(), options);
    expect(empty.status == HarmonyCommandStatus::NoNotes, "no notes: NoNotes");
}

void testCopyPitch()
{
    auto fake = std::make_shared<FakeCommands>();
    fake->self = fake;
    const auto harmony = standaloneKey(10);
    const auto lead = standaloneKey(11);
    // Harmony notes C4, D4, and one far away from any lead note.
    fake->contents[harmony] = makeSnapshot({noteAt(0.0, 0.5, 60), noteAt(1.0, 1.5, 62), noteAt(5.0, 5.5, 60)});
    // Lead notes E4 + 30 cents and F4. The lead placement starts 1 s later on the timeline, its
    // content starts at 1 s too: lead content time t is timeline t.
    auto leadSnapshot = makeSnapshot({noteAt(0.0, 0.5, 64.3), noteAt(1.0, 1.5, 65)});
    fake->contents[lead] = leadSnapshot;
    const auto original = fake->contents[harmony];

    HarmonyPlacedContent target{harmony, original, projectionAt(0.0)};
    HarmonyPlacedContent reference{lead, leadSnapshot, projectionAt(0.0)};

    HarmonyPitchCommandOptions options;
    options.description = "Copy pitch";
    CopyPitchOptions copy;  // unison, whole semitones
    auto result = copyPitchFromReference(*fake, target, std::nullopt, {reference}, cMajor(), copy, options);
    expect(result.committed() && fake->undo.cursor() == 1, "copy pitch is one undo entry");
    expect(countSkipped(result.plan).noOverlappingReference == 1, "the note without a reference is skipped");
    const auto& after = fake->contents[harmony]->notes;
    expect(near(effectiveMidi(after[0]), 64.0, 1e-3), "unison: C4 moves to E4 (keeps its own cents)");
    expect(near(effectiveMidi(after[1]), 65.0, 1e-3), "unison: D4 moves to F4");
    expect(near(effectiveMidi(after[2]), 60.0, 1e-3), "the skipped note is unchanged");
    fake->undo.undo();
    expect(fake->contents[harmony] == original, "undo restores the harmony notes");

    copy.matchReferenceCents = true;
    copy.shift = scaleStepShiftForInterval(-3);  // a third below
    result = copyPitchFromReference(*fake, target, std::vector<std::size_t>{0}, {reference}, cMajor(), copy, options);
    expect(result.committed(), "third below commits");
    // E4+30c - third (two steps in C major: E -> C) = C4+30c; exact cents.
    expect(near(effectiveMidi(fake->contents[harmony]->notes[0]), 60.3, 1e-3), "match exact cents keeps the lead's cents");

    // A timeline offset: the lead placed 1 s later no longer overlaps the first harmony note's pitch.
    HarmonyPlacedContent shifted{lead, leadSnapshot, projectionAt(1.0)};
    copy = CopyPitchOptions{};
    result = copyPitchFromReference(*fake, target, std::vector<std::size_t>{1}, {shifted}, cMajor(), copy, options);
    expect(result.committed() && near(effectiveMidi(fake->contents[harmony]->notes[1]), 64.0, 1e-3),
           "references are matched on the timeline (lead E4 at timeline 1.0 s)");

    const auto undoBefore = fake->undo.cursor();
    auto none = copyPitchFromReference(*fake, target, std::nullopt, {}, cMajor(), copy, options);
    expect(none.status == HarmonyCommandStatus::NoReference && fake->undo.cursor() == undoBefore,
           "no reference: NoReference, nothing committed");
}

void testAlignTiming()
{
    auto fake = std::make_shared<FakeCommands>();
    fake->self = fake;
    const auto harmony = standaloneKey(20);
    const auto lead = standaloneKey(21);
    fake->contents[harmony] = makeSnapshot({noteAt(1.0, 2.0, 60), noteAt(3.0, 4.0, 62)});
    fake->contents[lead] = makeSnapshot({noteAt(1.2, 2.0, 64), noteAt(3.0, 4.0, 65)});
    const auto original = fake->contents[harmony];
    HarmonyPlacedContent target{harmony, original, projectionAt(0.0)};
    HarmonyPlacedContent reference{lead, fake->contents[lead], projectionAt(0.0)};
    HarmonyTimingCommandOptions options;
    options.description = "Align timing";

    // ARA contents cannot take timing tools.
    HarmonyPlacedContent araTarget = target;
    araTarget.key = ContentKey{DomainKind::ARAAudioModification, 99, 0};
    auto ara = alignTimingToReference(*fake, araTarget, std::nullopt, {reference}, 1.0, false, options);
    expect(ara.status == HarmonyCommandStatus::Unavailable && fake->undo.cursor() == 0, "ARA rejects align timing");

    options.dryRun = true;
    auto dry = alignTimingToReference(*fake, target, std::nullopt, {reference}, 1.0, false, options);
    expect(dry.status == HarmonyCommandStatus::Committed && dry.plan.grid.hasChanges() && fake->undo.cursor() == 0,
           "dryRun plans the grid edit without committing");
    options.dryRun = false;

    auto result = alignTimingToReference(*fake, target, std::nullopt, {reference}, 1.0, false, options);
    expect(result.committed() && result.undoAction != nullptr, "align commits");
    expect(fake->gridCommits == 1 && fake->undo.cursor() == 1, "align is one undo entry");
    const auto& grid = fake->contents[harmony]->timeGrid;
    expect(grid != original->timeGrid && near(grid->tauForward(1.0), 1.2, 1e-6),
           "the first note start lands on the reference start");
    expect(near(grid->tauForward(3.0), 3.0, 1e-6), "the aligned second note start stays");
    fake->undo.undo();
    expect(fake->contents[harmony]->timeGrid == original->timeGrid, "undo restores the grid");

    auto none = alignTimingToReference(*fake, target, std::nullopt, {}, 1.0, false, options);
    expect(none.status == HarmonyCommandStatus::NoReference, "align without reference: NoReference");
    auto zero = alignTimingToReference(*fake, target, std::nullopt, {reference}, 0.0, false, options);
    expect(zero.status == HarmonyCommandStatus::NoChange, "strength 0 changes nothing");
}

void testQuantize()
{
    auto fake = std::make_shared<FakeCommands>();
    fake->self = fake;
    const auto a = standaloneKey(30);
    const auto b = standaloneKey(31);
    fake->contents[a] = makeSnapshot({noteAt(1.1, 1.9, 60), noteAt(3.0, 3.8, 62)});
    fake->contents[b] = makeSnapshot({noteAt(2.15, 2.9, 64)});
    const auto originalA = fake->contents[a];
    const auto originalB = fake->contents[b];
    HarmonyTimingCommandOptions options;
    options.description = "Quantize timing";
    const auto grid = TimingQuantizeGrid::secondsGrid(0.5);

    std::vector<HarmonyQuantizeTarget> targets{{{a, originalA, projectionAt(0.0)}, std::nullopt},
                                               {{b, originalB, projectionAt(0.0)}, std::nullopt}};
    auto result = quantizeTimingAcrossContents(*fake, targets, grid, 1.0, options);
    expect(result.committed() && result.changedContentCount == 2, "quantize changes both contents");
    expect(fake->multiGridCommits == 1 && fake->lastMultiEntryCount == 2 && fake->gridCommits == 0,
           "quantize is one multi-content commit with one entry per content");
    expect(fake->undo.cursor() == 1 && result.commit.undoEntryId != 0, "quantize is one undo entry");
    expect(near(fake->contents[a]->timeGrid->tauForward(1.1), 1.0, 1e-6), "content A note start snaps to 1.0");
    expect(near(fake->contents[b]->timeGrid->tauForward(2.15), 2.0, 1e-6), "content B note start snaps to 2.0");
    fake->undo.undo();
    expect(fake->contents[a]->timeGrid == originalA->timeGrid && fake->contents[b]->timeGrid == originalB->timeGrid,
           "one undo restores both grids");

    // Reference starts.
    const auto leadStarts = TimingQuantizeGrid::referenceStarts({1.05, 2.2});
    result = quantizeTimingAcrossContents(*fake, targets, leadStarts, 0.5, options);
    expect(result.committed() && near(fake->contents[a]->timeGrid->tauForward(1.1), 1.075, 1e-6),
           "quantize to reference starts with 50% strength");
    fake->undo.undo();

    // A Capture or ARA content in the list makes the whole command unavailable; nothing commits.
    auto mixed = targets;
    mixed[1].content.key = ContentKey{DomainKind::ARAAudioModification, 77, 0};
    const auto commitsBefore = fake->multiGridCommits;
    auto unavailable = quantizeTimingAcrossContents(*fake, mixed, grid, 1.0, options);
    expect(unavailable.status == HarmonyCommandStatus::Unavailable && unavailable.failedIndex == 1
               && fake->multiGridCommits == commitsBefore,
           "an ARA content makes quantize unavailable (no commit)");

    auto repeated = targets;
    repeated[1] = repeated[0];
    auto invalid = quantizeTimingAcrossContents(*fake, repeated, grid, 1.0, options);
    expect(invalid.status == HarmonyCommandStatus::InvalidContent && fake->multiGridCommits == commitsBefore,
           "a repeated key is refused before planning");

    expect(isHarmonyToolAvailable(HarmonyTool::QuantizeTimingAcrossContents, DomainKind::RegularVST3Capture),
           "Capture allows timing tools");
}

// ---- Cross-track selections ----------------------------------------------------------------------

/** Notes on a 300-frame curve (hop 10 @ 1 kHz), as the multi-content planner needs a pitch curve. */
EditableContentSnapshot curveSnapshot(const std::vector<Note>& notes)
{
    EditableContentSnapshot snapshot;
    snapshot.notes = notes;
    snapshot.notesRevision = 3;
    snapshot.timeGrid = TimeGridSnapshot::makeIdentity(3.0);
    snapshot.pitchCurve = std::make_shared<const PitchCurveSnapshot>(
        std::vector<float>(300, 220.0f), std::vector<float>(300, 1.0f), std::vector<PitchCorrectionSegment>{}, 10,
        1000.0);
    return snapshot;
}

ScaleSnapConfig gMajor()
{
    ScaleSnapConfig scale;
    scale.root = 7;
    scale.mode = ScaleMode::Major;
    return scale;
}

void testPitchAcrossContents()
{
    using namespace OpenTune::TestSupport;
    UndoManager undo;
    auto store = std::make_shared<InMemoryContentStore>();
    const auto a = standaloneKey(40);
    const auto b = standaloneKey(41);
    const auto lead = standaloneKey(42);
    store->put(a, curveSnapshot({noteAt(0.2, 0.5, 60), noteAt(0.55, 0.8, 64), noteAt(2.0, 2.3, 67)}));
    store->put(b, curveSnapshot({noteAt(0.2, 0.5, 66), noteAt(0.55, 0.8, 67), noteAt(2.0, 2.3, 71)}));
    store->put(lead, curveSnapshot({noteAt(0.2, 0.5, 72), noteAt(2.0, 2.3, 74)}));
    auto commands = std::make_shared<InMemoryContentEditCommands>(store, undo);
    const auto originalA = store->get(a);
    const auto originalB = store->get(b);

    // Each content shifts in its own scale: C major for A, G major for B (F# -> G is one step).
    std::vector<HarmonyPitchTarget> targets{{{a, originalA, projectionAt(0.0, 3.0)}, {0}, cMajor()},
                                            {{b, originalB, projectionAt(0.0, 3.0)}, {0}, gMajor()}};
    HarmonyPitchCommandOptions options;
    options.description = "Shift by scale degree";

    options.dryRun = true;
    auto dry = shiftNotesByScaleStepsAcrossContents(*commands, targets, ScaleStepShift{1, 0}, options);
    expect(dry.committed() && dry.changedNoteCount == 2 && dry.changedContentCount == 2 && !undo.canUndo()
               && store->get(a) == originalA,
           "cross-track dryRun plans both contents and commits nothing");
    options.dryRun = false;

    auto result = shiftNotesByScaleStepsAcrossContents(*commands, targets, ScaleStepShift{1, 0}, options);
    expect(result.committed() && result.commit.applied() && result.commit.keys.size() == 2,
           "cross-track shift commits both contents");
    expect(near(effectiveMidi(store->get(a)->notes[0]), 62.0, 1e-3), "A: C4 up a step in C major is D4");
    expect(near(effectiveMidi(store->get(b)->notes[0]), 67.0, 1e-3), "B: F#4 up a step in G major is G4");
    expect(near(effectiveMidi(store->get(a)->notes[1]), 64.0, 1e-3)
               && near(effectiveMidi(store->get(b)->notes[1]), 67.0, 1e-3),
           "unselected notes keep their pitch");
    expect(result.contents.size() == 2 && result.contents[0].changedNoteIndices == std::vector<std::size_t>{0}
               && result.contents[1].changedNoteIndices == std::vector<std::size_t>{0},
           "changed notes are reported per content");
    expect(undo.undo() != nullptr && !undo.canUndo(), "the cross-track shift is ONE undo entry");
    expect(near(effectiveMidi(store->get(a)->notes[0]), 60.0, 1e-3)
               && near(effectiveMidi(store->get(b)->notes[0]), 66.0, 1e-3),
           "one undo restores both contents");

    // A content edited since it was read: nothing commits.
    auto stale = targets;
    stale[0].content.snapshot = store->get(a);
    auto older = std::make_shared<EditableContentSnapshot>(*store->get(b));
    older->notesRevision -= 1;
    stale[1].content.snapshot = older;
    const auto beforeStale = store->get(a);
    auto refused = shiftNotesByScaleStepsAcrossContents(*commands, stale, ScaleStepShift{1, 0}, options);
    expect(refused.status == HarmonyCommandStatus::StaleContent && refused.failedIndex == 1 && store->get(a) == beforeStale,
           "a stale content refuses the whole cross-track edit");

    auto repeated = targets;
    repeated[1] = repeated[0];
    expect(shiftNotesByScaleStepsAcrossContents(*commands, repeated, ScaleStepShift{1, 0}, options).status
               == HarmonyCommandStatus::InvalidContent,
           "a repeated key is refused");

    // Copy pitch: both selections take the lead's pitch (unison), one undo step.
    targets[0].content.snapshot = store->get(a);
    targets[1].content.snapshot = store->get(b);
    targets[0].selection = {0, 2};
    targets[1].selection = {0, 1};
    CopyPitchOptions copy;
    auto copied = copyPitchFromReferenceAcrossContents(*commands, targets, {{lead, store->get(lead), projectionAt(0.0, 3.0)}},
                                                       copy, options);
    expect(copied.committed(), "cross-track copy pitch commits");
    expect(near(effectiveMidi(store->get(a)->notes[0]), 72.0, 1e-3) && near(effectiveMidi(store->get(a)->notes[2]), 74.0, 1e-3)
               && near(effectiveMidi(store->get(b)->notes[0]), 72.0, 1e-3),
           "every selected note takes its reference note's pitch");
    expect(copied.skipped.noOverlappingReference == 1 && near(effectiveMidi(store->get(b)->notes[1]), 67.0, 1e-3),
           "a note without a reference is skipped and counted across contents");
    expect(undo.undo() != nullptr && !undo.canUndo() && near(effectiveMidi(store->get(b)->notes[0]), 66.0, 1e-3),
           "the cross-track copy is one undo entry");
    expect(copyPitchFromReferenceAcrossContents(*commands, targets, {}, copy, options).status
               == HarmonyCommandStatus::NoReference,
           "no reference: NoReference");
}

void testAlignAcrossContents()
{
    auto fake = std::make_shared<FakeCommands>();
    fake->self = fake;
    const auto a = standaloneKey(50);
    const auto b = standaloneKey(51);
    const auto lead = standaloneKey(52);
    fake->contents[a] = makeSnapshot({noteAt(1.0, 2.0, 60), noteAt(3.0, 4.0, 62)});
    fake->contents[b] = makeSnapshot({noteAt(3.0, 4.0, 64), noteAt(6.0, 7.0, 65)});
    fake->contents[lead] = makeSnapshot({noteAt(1.2, 2.0, 67), noteAt(3.3, 4.0, 69), noteAt(6.4, 7.0, 70)});
    const auto originalA = fake->contents[a];
    const auto originalB = fake->contents[b];
    std::vector<HarmonyQuantizeTarget> targets{{{a, originalA, projectionAt(0.0)}, std::vector<std::size_t>{0}},
                                               {{b, originalB, projectionAt(0.0)}, std::vector<std::size_t>{0}}};
    HarmonyTimingCommandOptions options;
    options.description = "Align timing";
    auto result = alignTimingToReferenceAcrossContents(*fake, targets, {{lead, fake->contents[lead], projectionAt(0.0)}},
                                                       1.0, false, options);
    expect(result.committed() && result.changedContentCount == 2, "cross-track align changes both contents");
    expect(fake->multiGridCommits == 1 && fake->lastMultiEntryCount == 2 && fake->gridCommits == 0
               && fake->undo.cursor() == 1,
           "cross-track align is one multi-content grid commit (one undo entry)");
    expect(near(fake->contents[a]->timeGrid->tauForward(1.0), 1.2, 1e-6)
               && near(fake->contents[b]->timeGrid->tauForward(3.0), 3.3, 1e-6),
           "each selected note start lands on its reference");
    expect(near(fake->contents[a]->timeGrid->tauForward(3.0), 3.0, 1e-6)
               && near(fake->contents[b]->timeGrid->tauForward(6.0), 6.0, 1e-6),
           "unselected notes keep their timing");
    fake->undo.undo();
    expect(fake->contents[a]->timeGrid == originalA->timeGrid && fake->contents[b]->timeGrid == originalB->timeGrid,
           "one undo restores both grids");

    auto ara = targets;
    ara[1].content.key = ContentKey{DomainKind::ARAAudioModification, 9, 0};
    expect(alignTimingToReferenceAcrossContents(*fake, ara, {{lead, fake->contents[lead], projectionAt(0.0)}}, 1.0,
                                                false, options)
                   .status
               == HarmonyCommandStatus::Unavailable,
           "an ARA content makes cross-track align unavailable");
}

void testHelpers()
{
    auto snapshot = makeSnapshot({noteAt(0.0, 1.0, 60)});
    const auto projection = standalonePlacementProjection(4.0, 2.0, 1.5, *snapshot);
    expect(near(projection.timelineStartSeconds, 4.0) && near(projection.contentStartSeconds, 1.5)
               && near(projection.contentDurationSeconds, 2.0),
           "standalone projection: identity grid starts at clipIn");
    HarmonyPlacedContent placed{standaloneKey(1), snapshot, projection};
    expect(near(placementAnchorSourceSeconds(placed), 1.5), "the anchor is clipIn");
    expect(resolveHarmonySelection(snapshot->notes, std::vector<std::size_t>{}).size() == 1,
           "an empty selection means all notes");
    expect(near(harmonyGridStepSeconds(HarmonyGridDivision::Sixteenth, 120.0), 0.125)
               && near(harmonyGridStepSeconds(HarmonyGridDivision::Bar, 120.0), 2.0)
               && near(harmonyGridStepSeconds(HarmonyGridDivision::Second, 120.0), 1.0),
           "grid steps follow SnapUtils");
    // Snap off quantizes to 1/16 even when the snap setting still remembers Bar / Second.
    struct Snap {
        enum class Mode { Off, Beat, Bar, Second };
        bool enabled = false;
        Mode mode = Mode::Off;
        bool isActive() const noexcept { return enabled && mode != Mode::Off; }
    };
    expect(harmonyGridDivisionForSnap(Snap{false, Snap::Mode::Bar}) == HarmonyGridDivision::Sixteenth
               && harmonyGridDivisionForSnap(Snap{false, Snap::Mode::Second}) == HarmonyGridDivision::Sixteenth
               && harmonyGridDivisionForSnap(Snap{true, Snap::Mode::Beat}) == HarmonyGridDivision::Sixteenth
               && harmonyGridDivisionForSnap(Snap{true, Snap::Mode::Bar}) == HarmonyGridDivision::Bar
               && harmonyGridDivisionForSnap(Snap{true, Snap::Mode::Second}) == HarmonyGridDivision::Second,
           "quantize division: 1/16 when snap is off, the snap mode when it is on");
    expect(std::string(harmonyCommandStatusName(HarmonyCommandStatus::NoReference)) == "noReference",
           "status names");
}

} // namespace

int main()
{
    testScaleDegreeShift();
    testCopyPitch();
    testAlignTiming();
    testQuantize();
    testPitchAcrossContents();
    testAlignAcrossContents();
    testHelpers();
    if (failures == 0)
        std::cout << "HarmonyCommandsTests: all passed\n";
    return failures == 0 ? 0 : 1;
}
