// SPDX-License-Identifier: AGPL-3.0-or-later
// Processor-level integration of the harmony commands (standalone): a lead clip and a harmony clip
// on two tracks, every tool through the product's ProcessorContentCommands and the processor's
// UndoManager. Each tool is one undo entry and one undo restores; quantize across two contents is
// one entry, and a stale content refuses the whole commit (all or nothing).

#include "PluginProcessor.h"
#include "Content/EditableContentSnapshot.h"
#include "Utils/HarmonyTools/HarmonyCommands.h"
#include "Utils/PitchUtils.h"
#include "Utils/TuningConfig.h"
#include "Utils/UndoManager.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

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

bool near(double a, double b, double tolerance = 1.0e-4)
{
    return std::abs(a - b) <= tolerance;
}

constexpr double kDuration = 4.0;

float hz(double midi)
{
    return PitchUtils::midiToFreq(static_cast<float>(midi), TuningConfig::currentTuningHz());
}

double midiOf(const Note& note)
{
    return PitchUtils::freqToMidi(note.getAdjustedPitch(), TuningConfig::currentTuningHz());
}

ContentKey createClip(OpenTuneAudioProcessor& processor, const std::vector<std::pair<double, double>>& spans,
                      const std::vector<double>& midis)
{
    constexpr int hopSize = 10;
    constexpr double sampleRate = 1000.0;
    constexpr int frameCount = static_cast<int>(kDuration * sampleRate / hopSize);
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
    std::vector<float> f0(static_cast<std::size_t>(frameCount), 0.0f);
    for (std::size_t i = 0; i < spans.size(); ++i)
        for (int frame = static_cast<int>(spans[i].first * sampleRate / hopSize);
             frame < static_cast<int>(spans[i].second * sampleRate / hopSize) && frame < frameCount; ++frame)
            f0[static_cast<std::size_t>(frame)] = hz(midis[i]);
    curve->setOriginalF0(f0);
    state.analysis.originalF0State = OriginalF0State::Ready;
    state.analysis.pitchCurve = std::move(curve);
    for (std::size_t i = 0; i < spans.size(); ++i) {
        Note note;
        note.startTime = spans[i].first;
        note.endTime = spans[i].second;
        note.pitch = hz(midis[i]);
        note.originalPitch = note.pitch;
        state.notes.push_back(note);
    }
    state.noteTopologyInitialized = true;
    state.notesRevision = 1;
    state.timeGrid = TimeGridSnapshot::makeIdentity(kDuration);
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
    placement.durationSeconds = kDuration;
    return arrangement->insertPlacement(trackId, placement);
}

HarmonyPlacedContent placed(OpenTuneAudioProcessor& processor, ContentKey key)
{
    HarmonyPlacedContent content;
    content.key = key;
    content.snapshot = processor.getContentSnapshot(key);
    if (content.snapshot != nullptr)
        content.projection = standalonePlacementProjection(0.0, kDuration, 0.0, *content.snapshot);
    return content;
}

bool samePitches(const std::vector<Note>& left, const std::vector<Note>& right)
{
    if (left.size() != right.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (!near(left[i].pitch, right[i].pitch, 0.0) || !near(left[i].pitchOffset, right[i].pitchOffset, 0.0)
            || !near(left[i].startTime, right[i].startTime, 0.0) || !near(left[i].endTime, right[i].endTime, 0.0))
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

        // Lead: E4 G4 A4; harmony: C4 E4 F4, the second harmony note 100 ms late.
        const auto lead = createClip(processor, {{0.5, 1.2}, {1.5, 2.2}, {2.5, 3.2}}, {64, 67, 69});
        const auto harmony = createClip(processor, {{0.5, 1.2}, {1.6, 2.2}, {2.5, 3.2}}, {60, 64, 65});
        expect(lead.isValid() && harmony.isValid(), "two clips created");
        expect(placeOnTrack(processor, 0, lead) && placeOnTrack(processor, 1, harmony), "clips placed on two tracks");
        auto commands = processor.getContentCommands();
        if (commands == nullptr || !lead.isValid() || !harmony.isValid()) {
            std::cerr << "FAIL: setup\n";
            return 1;
        }
        auto& undo = processor.getUndoManager();
        ScaleSnapConfig cMajor;
        cMajor.mode = ScaleMode::Major;
        NoteGeneratorParams params;
        HarmonyPitchCommandOptions pitchOptions{params, "Harmony", false};
        HarmonyTimingCommandOptions timingOptions{"Harmony timing", false};

        // 1. Scale-degree shift (a third up on all notes).
        {
            const auto before = processor.getContentSnapshot(harmony);
            const int undoBefore = undo.cursor();
            const auto result = shiftNotesByScaleSteps(*commands, harmony, *before, std::nullopt,
                                                       scaleStepShiftForInterval(3), cMajor, pitchOptions);
            expect(result.committed() && result.commit.undoAction != nullptr, "scale shift commits through the product");
            expect(undo.cursor() == undoBefore + 1, "scale shift is one undo entry");
            const auto after = processor.getContentSnapshot(harmony);
            expect(after->notes.size() == 3 && near(midiOf(after->notes[0]), 64.0) && near(midiOf(after->notes[1]), 67.0)
                       && near(midiOf(after->notes[2]), 69.0),
                   "C E F + third = E G A");
            expect(after->notesRevision > before->notesRevision, "the notes revision advances");
            undo.undo();
            expect(samePitches(processor.getContentSnapshot(harmony)->notes, before->notes), "one undo restores the notes");
        }

        // 2. Copy pitch from the lead, a third below (harmony = lead - third).
        {
            const auto before = processor.getContentSnapshot(harmony);
            const int undoBefore = undo.cursor();
            CopyPitchOptions copy;
            copy.shift = scaleStepShiftForInterval(-3);
            const auto result = copyPitchFromReference(*commands, placed(processor, harmony), std::nullopt,
                                                       {placed(processor, lead)}, cMajor, copy, pitchOptions);
            // E4 - third = C4, G4 - third = E4, A4 - third = F4: the harmony is already there.
            expect(result.status == HarmonyCommandStatus::NoChange && undo.cursor() == undoBefore,
                   "lead - third equals the written harmony: nothing to commit");
            // Unison doubles the lead.
            copy.shift = ScaleStepShift{};
            const auto doubled = copyPitchFromReference(*commands, placed(processor, harmony), std::nullopt,
                                                        {placed(processor, lead)}, cMajor, copy, pitchOptions);
            const auto doubledNotes = processor.getContentSnapshot(harmony)->notes;
            expect(doubled.committed() && undo.cursor() == undoBefore + 1, "copy pitch is one undo entry");
            expect(near(midiOf(doubledNotes[0]), 64.0) && near(midiOf(doubledNotes[1]), 67.0)
                       && near(midiOf(doubledNotes[2]), 69.0),
                   "unison copies the lead's pitches");
            undo.undo();
            expect(samePitches(processor.getContentSnapshot(harmony)->notes, before->notes), "undo restores the harmony");
        }

        // 3. Align timing: the late second note moves onto the lead's start.
        {
            const auto before = processor.getContentSnapshot(harmony);
            const int undoBefore = undo.cursor();
            const auto result = alignTimingToReference(*commands, placed(processor, harmony), std::nullopt,
                                                       {placed(processor, lead)}, 1.0, false, timingOptions);
            expect(result.committed() && result.undoAction != nullptr, "align commits");
            expect(undo.cursor() == undoBefore + 1, "align is one undo entry");
            const auto after = processor.getContentSnapshot(harmony);
            expect(after->timeGrid != before->timeGrid && near(after->timeGrid->tauForward(1.6), 1.5),
                   "the late note now starts with the lead");
            expect(near(after->timeGrid->tauForward(0.5), 0.5) && near(after->timeGrid->tauForward(2.5), 2.5),
                   "aligned notes stay");
            undo.undo();
            expect(processor.getContentSnapshot(harmony)->timeGrid == before->timeGrid, "undo restores the grid");
        }

        // 4. Quantize both contents to a 0.5 s grid: one undo entry for two contents.
        {
            const auto beforeLead = processor.getContentSnapshot(lead);
            const auto beforeHarmony = processor.getContentSnapshot(harmony);
            const int undoBefore = undo.cursor();
            std::vector<HarmonyQuantizeTarget> targets{{placed(processor, harmony), std::nullopt},
                                                       {placed(processor, lead), std::nullopt}};
            // Move the lead's notes off the grid first? They are on it; give it a reference grid instead.
            const auto result = quantizeTimingAcrossContents(*commands, targets,
                                                             TimingQuantizeGrid::secondsGrid(0.25), 1.0, timingOptions);
            expect(result.committed() && result.changedContentCount >= 1, "quantize commits");
            expect(undo.cursor() == undoBefore + 1, "quantize is one undo entry");
            expect(near(processor.getContentSnapshot(harmony)->timeGrid->tauForward(1.6), 1.5),
                   "the harmony's late note snaps to 1.5");
            undo.undo();
            expect(processor.getContentSnapshot(harmony)->timeGrid == beforeHarmony->timeGrid
                       && processor.getContentSnapshot(lead)->timeGrid == beforeLead->timeGrid,
                   "one undo restores every content");
            undo.redo();
            expect(near(processor.getContentSnapshot(harmony)->timeGrid->tauForward(1.6), 1.5), "redo reapplies");
            undo.undo();

            // Two contents that both change: a reference-start grid that moves both.
            std::vector<HarmonyQuantizeTarget> both{{placed(processor, harmony), std::nullopt},
                                                    {placed(processor, lead), std::nullopt}};
            const auto shared = quantizeTimingAcrossContents(
                *commands, both, TimingQuantizeGrid::referenceStarts({0.45, 1.45, 2.45}), 1.0, timingOptions);
            expect(shared.committed() && shared.changedContentCount == 2, "both contents change");
            expect(undo.cursor() == undoBefore + 1, "two contents, one undo entry");
            expect(near(processor.getContentSnapshot(lead)->timeGrid->tauForward(0.5), 0.45)
                       && near(processor.getContentSnapshot(harmony)->timeGrid->tauForward(0.5), 0.45),
                   "both contents moved");
            undo.undo();
            expect(processor.getContentSnapshot(harmony)->timeGrid == beforeHarmony->timeGrid
                       && processor.getContentSnapshot(lead)->timeGrid == beforeLead->timeGrid,
                   "one undo restores both contents");

            // All or nothing: the lead's grid changes after it was read; nothing is applied.
            std::vector<HarmonyQuantizeTarget> stale{{placed(processor, harmony), std::nullopt},
                                                     {placed(processor, lead), std::nullopt}};
            expect(commands->setTimeGrid(lead, TimeGridSnapshot::makeIdentity(kDuration)), "lead grid replaced");
            const int undoBeforeStale = undo.cursor();
            const auto refused = quantizeTimingAcrossContents(
                *commands, stale, TimingQuantizeGrid::referenceStarts({0.45, 1.45, 2.45}), 1.0, timingOptions);
            expect(refused.status == HarmonyCommandStatus::StaleContent && refused.failedIndex == 1,
                   "a stale content refuses the whole quantize");
            expect(processor.getContentSnapshot(harmony)->timeGrid == beforeHarmony->timeGrid,
                   "the other content is untouched");
            expect(undo.cursor() == undoBeforeStale, "a refused quantize pushes nothing");
        }

        // The multi-content commit itself refuses repeated keys and empty input.
        {
            const auto grid = processor.getContentSnapshot(harmony)->timeGrid;
            auto repeated = commands->commitTimeGridEditsUndoable({{harmony, grid, grid}, {harmony, grid, grid}}, "x");
            expect(repeated.status == ContentTimeGridMultiCommitResult::Status::InvalidRequest, "repeated key refused");
            auto empty = commands->commitTimeGridEditsUndoable({}, "x");
            expect(empty.status == ContentTimeGridMultiCommitResult::Status::NothingToCommit, "empty input");
        }
        processor.releaseResources();
    }
    if (failures == 0)
        std::cout << "HarmonyProcessorTests: all passed\n";
    return failures == 0 ? 0 : 1;
}
