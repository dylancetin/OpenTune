// SPDX-License-Identifier: AGPL-3.0-or-later
// Processor-level integration of multi-content note editing (standalone): two clips
// on two tracks, one MultiContentNoteEdit through the product commands
// (ProcessorContentCommands::commitMultiContentUndoable), then undo and redo
// through the processor's UndoManager.

#include "PluginProcessor.h"
#include "Utils/MultiContentNoteEdit.h"
#include "Utils/UndoManager.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace OpenTune;

int failures = 0;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << "\n";
    }
}

ContentKey createClip(OpenTuneAudioProcessor& processor, float basePitch)
{
    constexpr int hopSize = 10;
    constexpr double sampleRate = 1000.0;
    constexpr int frameCount = 100;
    auto* repository = processor.getStandaloneContentRepository();
    if (repository == nullptr)
        return {};
    const auto key = repository->createClip();
    auto* content = repository->findClip(key);
    if (content == nullptr)
        return {};

    ContentState state;
    state.sampleRate = sampleRate;
    auto audio = std::make_shared<juce::AudioBuffer<float>>(1, frameCount * hopSize);
    audio->clear();
    state.audioBuffer = std::move(audio);
    auto curve = std::make_shared<PitchCurve>();
    curve->setSampleRate(sampleRate);
    curve->setHopSize(hopSize);
    curve->setOriginalF0(std::vector<float>(frameCount, 220.0f));
    state.analysis.originalF0State = OriginalF0State::Ready;
    state.analysis.pitchCurve = std::move(curve);
    Note first;
    first.startTime = 0.2;
    first.endTime = 0.45;
    first.pitch = basePitch;
    first.originalPitch = 220.0f;
    Note second = first;
    second.startTime = 0.55;
    second.endTime = 0.85;
    second.pitch = basePitch * 1.122f;
    state.notes = {first, second};
    state.noteTopologyInitialized = true;
    state.notesRevision = 3;
    content->initializeContent(std::move(state));
    return key;
}

bool placeOnTrack(OpenTuneAudioProcessor& processor, int trackId, ContentKey key)
{
    auto* arrangement = processor.getStandaloneArrangement();
    if (arrangement == nullptr)
        return false;
    StandaloneArrangement::Placement placement;
    placement.contentKey = key;
    placement.timelineStartSeconds = 0.0;
    placement.durationSeconds = 1.0;
    return arrangement->insertPlacement(trackId, placement);
}

bool sameNotes(const std::vector<Note>& left, const std::vector<Note>& right)
{
    if (left.size() != right.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (left[i].startTime != right[i].startTime || left[i].endTime != right[i].endTime
            || left[i].pitch != right[i].pitch || left[i].pitchOffset != right[i].pitchOffset)
            return false;
    return true;
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;
    {
        OpenTuneAudioProcessor processor;
        processor.prepareToPlay(44100.0, 512);

        const auto keyA = createClip(processor, 246.94f);
        const auto keyB = createClip(processor, 196.0f);
        expect(keyA.isValid() && keyB.isValid(), "two clips created");
        expect(placeOnTrack(processor, 0, keyA) && placeOnTrack(processor, 1, keyB), "clips placed on two tracks");

        auto commands = processor.getContentCommands();
        expect(commands != nullptr, "processor content commands");
        if (commands == nullptr || !keyA.isValid() || !keyB.isValid())
            return 1;
        auto& undo = processor.getUndoManager();
        const auto beforeA = processor.getContentSnapshot(keyA);
        const auto beforeB = processor.getContentSnapshot(keyB);
        expect(commands->readContentSnapshot(keyA) == beforeA, "readContentSnapshot returns the owner snapshot");

        MultiContentNoteEdit edit(*commands);
        MultiContentNoteSelection selection;
        selection.add(keyA, beforeA->notesRevision, {0, 1});
        selection.add(keyB, beforeB->notesRevision, {1});
        const int undoSizeBefore = undo.size();
        const auto moved = edit.apply(selection, MultiContentNoteOp::shiftSemitones(2.0), NoteGeneratorParams{},
                                      "Move note");
        expect(moved.applied(), "multi-content transpose applied through the processor");
        expect(undo.size() == undoSizeBefore + 1, "one undo entry for two contents");
        expect(moved.keys.size() == 2, "both contents reported");
        const auto afterA = processor.getContentSnapshot(keyA);
        const auto afterB = processor.getContentSnapshot(keyB);
        expect(afterA->notesRevision != beforeA->notesRevision && afterB->notesRevision != beforeB->notesRevision,
               "both contents advanced their notes revision");
        expect(std::abs(afterA->notes[0].pitchOffset - 2.0f) < 1.0e-6f
                   && std::abs(afterA->notes[1].pitchOffset - 2.0f) < 1.0e-6f
                   && std::abs(afterB->notes[1].pitchOffset - 2.0f) < 1.0e-6f
                   && afterB->notes[0].pitchOffset == 0.0f,
               "selected notes moved, unselected note kept");
        expect(afterA->pitchCurve != nullptr && !afterA->pitchCurve->getCorrectionSegments().empty(),
               "the correction curve was rebuilt on commit");

        undo.undo();
        expect(sameNotes(processor.getContentSnapshot(keyA)->notes, beforeA->notes)
                   && sameNotes(processor.getContentSnapshot(keyB)->notes, beforeB->notes),
               "one undo restores both contents");
        undo.redo();
        expect(sameNotes(processor.getContentSnapshot(keyA)->notes, afterA->notes)
                   && sameNotes(processor.getContentSnapshot(keyB)->notes, afterB->notes),
               "one redo re-applies both contents");

        // A stale selection commits nothing.
        const auto staleSize = undo.size();
        const auto stale = edit.apply(selection, MultiContentNoteOp::shiftSemitones(1.0), NoteGeneratorParams{},
                                      "Move note");
        expect(stale.status == MultiContentEditStatus::StaleRevision, "stale selection refused");
        expect(undo.size() == staleSize, "stale selection pushed nothing");

        // Delete across both contents, then undo.
        MultiContentNoteSelection deleteSelection;
        const auto currentA = processor.getContentSnapshot(keyA);
        const auto currentB = processor.getContentSnapshot(keyB);
        deleteSelection.add(keyA, currentA->notesRevision, {0});
        deleteSelection.add(keyB, currentB->notesRevision, {0, 1});
        const auto deleted = edit.apply(deleteSelection, MultiContentNoteOp::deleteNotes(), NoteGeneratorParams{},
                                        "Delete note");
        expect(deleted.applied(), "multi-content delete applied");
        expect(processor.getContentSnapshot(keyA)->notes.size() == 1
                   && processor.getContentSnapshot(keyB)->notes.empty(),
               "notes deleted in both contents");
        undo.undo();
        expect(sameNotes(processor.getContentSnapshot(keyA)->notes, currentA->notes)
                   && sameNotes(processor.getContentSnapshot(keyB)->notes, currentB->notes),
               "delete undone in both contents");
    }
    if (failures != 0) {
        std::cerr << failures << " multi-content processor check(s) failed\n";
        return 1;
    }
    std::cout << "MultiContentProcessorEditTests passed\n";
    return 0;
}
