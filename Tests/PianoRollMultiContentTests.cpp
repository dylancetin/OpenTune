// SPDX-License-Identifier: AGPL-3.0-or-later
// Headless piano-roll tests of cross-track (multi-content) selection and editing:
// two contents on two placements (Active + Editable), driven through the real
// PianoRollComponent mouse/keyboard entry points, committed through an in-memory
// ContentEditCommands that runs the product's multi-content commit and real undo.

#include "InMemoryContentEditCommands.h"

#include "Standalone/UI/PianoRollComponent.h"
#include "Standalone/UI/ParameterPanel.h"
#include "Standalone/UI/TrackPanelComponent.h"
#include "Standalone/UI/PianoRoll/PianoRollTimeMap.h"
#include "Utils/LocalizationManager.h"
#include "Utils/PitchUtils.h"
#include "Utils/PlayHeadState.h"
#include "Utils/UndoManager.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace OpenTune {

struct PianoRollComponentTestProbe
{
    static void mouseDown(PianoRollComponent& roll, const juce::MouseEvent& e) { roll.mouseDown(e); }
    static void mouseDrag(PianoRollComponent& roll, const juce::MouseEvent& e) { roll.mouseDrag(e); }
    static void mouseUp(PianoRollComponent& roll, const juce::MouseEvent& e) { roll.mouseUp(e); }
    static void mouseDoubleClick(PianoRollComponent& roll, const juce::MouseEvent& e) { roll.mouseDoubleClick(e); }
    static ViewMapper viewMapper(PianoRollComponent& roll) { return roll.makeViewMapper(); }
    static int rulerTop(const PianoRollComponent& roll) { return roll.rulerHeight_; }
    static const std::vector<int>& primarySelection(const PianoRollComponent& roll)
    {
        return roll.interactionState_.noteSelection.selectedIndices;
    }
    static std::shared_ptr<const EditableContentSnapshot> preview(const PianoRollComponent& roll, ContentKey key)
    {
        return roll.multiContent_->previewSnapshotFor(key);
    }
    static const MultiContentNoteSelection& otherKeys(const PianoRollComponent& roll)
    {
        return roll.multiContent_->otherKeys();
    }
    static juce::Image capture(PianoRollComponent& roll)
    {
        juce::Image frame(juce::Image::ARGB, roll.getWidth(), roll.getHeight(), true);
        juce::Graphics g(frame);
        roll.paint(g);
        return frame;
    }
    static juce::Image contentSurface(const PianoRollComponent& roll) { return roll.contentSurface_; }
};

} // namespace OpenTune

namespace {

using namespace OpenTune;
using namespace OpenTune::TestSupport;
using Probe = PianoRollComponentTestProbe;

int failures = 0;

void check(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

constexpr int kRate = 16000;
constexpr int kHop = 160;
constexpr int kSeconds = 8;
constexpr ContentTimelineProjection kProjection{0.0, static_cast<double>(kSeconds), 0.0, static_cast<double>(kSeconds)};

// Notes at [1,2) and [4,5) s (moved by `shift` seconds) with the given pitch; voiced F0 under each note.
EditableContentSnapshot makeContent(float noteHz, double shift = 0.0)
{
    constexpr int framesPerSecond = kRate / kHop;
    EditableContentSnapshot snapshot;
    std::vector<float> f0(static_cast<std::size_t>(kSeconds * framesPerSecond), 0.0f);
    std::vector<float> energy(f0.size(), 0.0f);
    for (double start : {1.0 + shift, 4.0 + shift}) {
        Note note;
        note.startTime = start;
        note.endTime = start + 1.0;
        note.pitch = note.originalPitch = noteHz;
        snapshot.notes.push_back(note);
        for (int i = static_cast<int>(start * framesPerSecond); i < static_cast<int>((start + 1.0) * framesPerSecond); ++i) {
            f0[static_cast<std::size_t>(i)] = noteHz;
            energy[static_cast<std::size_t>(i)] = 0.75f;
        }
    }
    auto audio = std::make_shared<juce::AudioBuffer<float>>(1, kSeconds * kRate);
    audio->clear();
    snapshot.audioBuffer = std::move(audio);
    snapshot.audioSampleRate = kRate;
    snapshot.pitchCurve = std::make_shared<const PitchCurveSnapshot>(
        std::move(f0), std::move(energy), std::vector<PitchCorrectionSegment>{}, kHop, static_cast<double>(kRate));
    snapshot.timeGrid = TimeGridSnapshot::makeFromHandles({
        {1, 0.0, 0.0, HandleKind::ClipStart},
        {2, static_cast<double>(kSeconds), static_cast<double>(kSeconds), HandleKind::ClipEnd},
    });
    snapshot.originalF0State = OriginalF0State::Ready;
    snapshot.noteTopologyInitialized = true;
    snapshot.notesRevision = 1;
    return snapshot;
}

juce::MouseEvent makeEvent(PianoRollComponent& roll, juce::Point<int> position, juce::ModifierKeys mods,
                           int clicks = 1)
{
    const auto now = juce::Time::getCurrentTime();
    const auto pos = position.toFloat();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), pos,
                            mods.withFlags(juce::ModifierKeys::leftButtonModifier),
                            juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                            juce::MouseInputSource::defaultRotation, juce::MouseInputSource::defaultTiltX,
                            juce::MouseInputSource::defaultTiltY, &roll, &roll, now, pos, now, clicks, false);
}

struct Recorder : PianoRollComponent::Listener
{
    bool playheadPositionChangeRequested(double) override { return false; }
    void playPauseToggleRequested() override {}
    void stopPlaybackRequested() override {}
    void referencePlacementActivationRequested(const ContentKey& key, const juce::String&) override
    {
        activations.push_back(key);
    }
    void parameterTargetDidChange() override { ++parameterTargetChanges; }
    std::vector<ContentKey> activations;
    int parameterTargetChanges = 0;
};

struct Fixture
{
    const ContentKey keyA{DomainKind::StandaloneClip, 1};   // active (primary)
    const ContentKey keyB{DomainKind::StandaloneClip, 2};   // editable
    const ContentKey keyC{DomainKind::StandaloneClip, 3};   // reference
    static constexpr float hzA = 220.0f;   // MIDI 57
    static constexpr float hzB = 329.6276f; // MIDI 64
    static constexpr float hzC = 440.0f;   // MIDI 69

    PlayHeadState playhead;
    UndoManager undo;
    std::shared_ptr<InMemoryContentStore> store = std::make_shared<InMemoryContentStore>();
    std::shared_ptr<InMemoryContentEditCommands> commands;
    PianoRollComponent roll{playhead, undo, {}, false};
    Recorder recorder;

    explicit Fixture(bool withEditable = true, bool withReference = false)
    {
        store->put(keyA, makeContent(hzA));
        store->put(keyB, makeContent(hzB));
        store->put(keyC, makeContent(hzC));
        commands = std::make_shared<InMemoryContentEditCommands>(store, undo);

        roll.setSize(1000, 600);
        roll.setAudioEditingScheme(AudioEditingScheme::Scheme::CorrectedF0Primary);
        roll.setShowWaveform(false);
        roll.setShowPianoKeyboard(true);
        roll.setScale(0, 3); // chromatic: drags and arrows move by whole semitones
        auto storeRef = store;
        roll.setReadContentSnapshot([storeRef](ContentKey key) { return storeRef->get(key); });
        roll.setContentCommands(commands);
        const auto a = store->get(keyA);
        roll.setEditedContentAndProjection(keyA, a->pitchCurve, a->audioBuffer, a->audioSampleRate, kProjection);
        roll.onNotesRevisionChanged();
        roll.addListener(&recorder);

        auto view = roll.viewportState();
        view.camera.visibleStartSeconds = 0.0;
        view.camera.pixelsPerSecond = 100.0;
        view.pixelsPerSemitone = 12.0f;
        view.verticalScrollOffset = 300.0f;
        roll.restoreViewportState(view);

        std::vector<TimelineContentPlacement> ghosts;
        if (withEditable) {
            TimelineContentPlacement editable;
            editable.contentKey = keyB;
            editable.projection = kProjection;
            editable.displayColour = juce::Colour(0xFF20C060);
            editable.role = PlacementRole::Editable;
            editable.trackKey = "2";
            ghosts.push_back(editable);
        }
        if (withReference) {
            TimelineContentPlacement reference;
            reference.contentKey = keyC;
            reference.projection = kProjection;
            reference.displayColour = juce::Colour(0xFFC06020);
            reference.role = PlacementRole::Reference;
            reference.trackKey = "3";
            ghosts.push_back(reference);
        }
        roll.setDerivedReferencePlacements(std::move(ghosts));
    }
    ~Fixture() { roll.removeListener(&recorder); }

    int yFor(float hz) { return Probe::rulerTop(roll) + juce::roundToInt(Probe::viewMapper(roll).freqToY(hz)); }
    int xFor(double seconds) { return Probe::viewMapper(roll).timeToX(seconds); }
    juce::Point<int> noteCentre(float hz, double start) { return {xFor(start + 0.5), yFor(hz)}; }

    void click(juce::Point<int> p, juce::ModifierKeys mods = {})
    {
        Probe::mouseDown(roll, makeEvent(roll, p, mods));
        Probe::mouseUp(roll, makeEvent(roll, p, mods));
    }
    void drag(juce::Point<int> from, juce::Point<int> to, juce::ModifierKeys mods = {})
    {
        Probe::mouseDown(roll, makeEvent(roll, from, mods));
        const auto mid = from + (to - from) / 2;
        Probe::mouseDrag(roll, makeEvent(roll, mid, mods));
        Probe::mouseDrag(roll, makeEvent(roll, to, mods));
        Probe::mouseUp(roll, makeEvent(roll, to, mods));
    }
    // Marquee over the first note of A and B: from empty space above B to below A.
    void marqueeFirstNotes()
    {
        drag({xFor(0.6), yFor(hzB) - 30}, {xFor(1.6), yFor(hzA) + 30});
    }
    float offset(ContentKey key, int index) { return store->get(key)->notes[static_cast<std::size_t>(index)].pitchOffset; }
};

void testClickSelectsEditableAndReferenceActivates()
{
    Fixture f(true, true);
    f.click(f.noteCentre(Fixture::hzB, 1.0));
    check(f.roll.hasCrossTrackSelection(), "a click on an editable note selects it");
    check(f.recorder.activations.empty(), "a click on an editable note does not activate its track");
    const auto* entry = Probe::otherKeys(f.roll).find(f.keyB);
    check(entry != nullptr && entry->noteIndices == std::vector<int>{0}, "the clicked editable note is selected");

    f.click(f.noteCentre(Fixture::hzC, 4.0));
    check(f.recorder.activations.size() == 1 && f.recorder.activations.front() == f.keyC,
          "a click on a reference note still requests activation");

    // Double-click on an editable note activates its track.
    const auto p = f.noteCentre(Fixture::hzB, 4.0);
    Probe::mouseDown(f.roll, makeEvent(f.roll, p, {}));
    Probe::mouseUp(f.roll, makeEvent(f.roll, p, {}));
    Probe::mouseDown(f.roll, makeEvent(f.roll, p, {}, 2));
    Probe::mouseDoubleClick(f.roll, makeEvent(f.roll, p, {}, 2));
    Probe::mouseUp(f.roll, makeEvent(f.roll, p, {}, 2));
    check(f.recorder.activations.size() == 2 && f.recorder.activations.back() == f.keyB,
          "a double-click on an editable note activates its track");
    check(f.roll.editedContentKey() == f.keyA, "the piano roll never switches content by itself");
}

void testCtrlClickTogglesAcrossKeys()
{
    Fixture f;
    f.click(f.noteCentre(Fixture::hzA, 1.0));
    check(Probe::primarySelection(f.roll) == std::vector<int>{0}, "plain click selects the primary note");
    f.click(f.noteCentre(Fixture::hzB, 4.0), juce::ModifierKeys::ctrlModifier);
    check(Probe::primarySelection(f.roll) == std::vector<int>{0}, "ctrl-click on an editable note keeps the primary selection");
    check(Probe::otherKeys(f.roll).contains(f.keyB, 1), "ctrl-click adds the editable note");
    f.click(f.noteCentre(Fixture::hzB, 1.0), juce::ModifierKeys::ctrlModifier);
    check(Probe::otherKeys(f.roll).contains(f.keyB, 0) && Probe::otherKeys(f.roll).contains(f.keyB, 1),
          "ctrl-click adds a second editable note");
    f.click(f.noteCentre(Fixture::hzB, 4.0), juce::ModifierKeys::ctrlModifier);
    check(!Probe::otherKeys(f.roll).contains(f.keyB, 1), "ctrl-click again removes it");
    f.click(f.noteCentre(Fixture::hzA, 4.0), juce::ModifierKeys::ctrlModifier);
    check(Probe::primarySelection(f.roll) == (std::vector<int>{0, 1}), "ctrl-click on a primary note toggles it in");
    check(Probe::otherKeys(f.roll).contains(f.keyB, 0), "the editable selection survives a ctrl-click on the primary");

    // A plain click on empty space clears everything.
    f.click({f.xFor(3.0), f.yFor(Fixture::hzA) + 60});
    check(Probe::primarySelection(f.roll).empty() && !f.roll.hasCrossTrackSelection(),
          "a click on empty space clears the selection on every track");
}

void testMarqueeSelectsAcrossPlacements()
{
    Fixture f;
    f.marqueeFirstNotes();
    check(Probe::primarySelection(f.roll) == std::vector<int>{0}, "marquee selects the primary note in the rectangle");
    const auto* entry = Probe::otherKeys(f.roll).find(f.keyB);
    check(entry != nullptr && entry->noteIndices == std::vector<int>{0}, "marquee selects the editable note in the rectangle");
    const auto selection = f.roll.crossTrackSelection();
    check(selection.keyCount() == 2 && selection.noteCount() == 2, "the cross-track selection spans both keys");

    // Escape clears the cross-track selection.
    f.roll.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    check(!f.roll.hasCrossTrackSelection() && Probe::primarySelection(f.roll).empty(), "escape clears every track");
}

void testDragPreviewAndSingleUndo()
{
    Fixture f;
    f.marqueeFirstNotes();
    const auto from = f.noteCentre(Fixture::hzB, 1.0);
    const auto to = from.translated(0, -24); // two semitones up at 12 px per semitone
    Probe::mouseDown(f.roll, makeEvent(f.roll, from, {}));
    Probe::mouseDrag(f.roll, makeEvent(f.roll, to, {}));

    const auto previewA = Probe::preview(f.roll, f.keyA);
    const auto previewB = Probe::preview(f.roll, f.keyB);
    check(previewA != nullptr && previewB != nullptr, "a multi-key drag previews every key");
    if (previewA != nullptr && previewB != nullptr) {
        check(std::abs(previewA->notes[0].pitchOffset - 2.0f) < 1.0e-3f, "primary preview moves two semitones");
        check(std::abs(previewB->notes[0].pitchOffset - 2.0f) < 1.0e-3f, "editable preview moves two semitones");
        check(std::abs(previewB->notes[1].pitchOffset) < 1.0e-6f, "unselected notes do not move in the preview");
    }
    check(std::abs(f.offset(f.keyA, 0)) < 1.0e-6f && std::abs(f.offset(f.keyB, 0)) < 1.0e-6f,
          "nothing is committed during the drag");

    // Preview ink: both moved notes are drawn at their new pitch, nothing at the old one.
    Probe::capture(f.roll);
    const auto surface = Probe::contentSurface(f.roll);
    const auto inkAt = [&](float hz, double start) {
        const auto centre = f.noteCentre(hz, start);
        juce::Image::BitmapData pixels(surface, juce::Image::BitmapData::readOnly);
        int count = 0;
        for (int x = centre.x - 20; x < centre.x + 20; ++x)
            if (pixels.getPixelColour(x, centre.y).getAlpha() > 0)
                ++count;
        return count;
    };
    const float upA = Fixture::hzA * std::pow(2.0f, 2.0f / 12.0f);
    const float upB = Fixture::hzB * std::pow(2.0f, 2.0f / 12.0f);
    check(inkAt(upA, 1.0) > 20, "preview ink for the primary key at the new pitch");
    check(inkAt(upB, 1.0) > 20, "preview ink for the editable key at the new pitch");

    Probe::mouseUp(f.roll, makeEvent(f.roll, to, {}));
    check(Probe::preview(f.roll, f.keyA) == nullptr && Probe::preview(f.roll, f.keyB) == nullptr,
          "the preview ends with the drag");
    check(std::abs(f.offset(f.keyA, 0) - 2.0f) < 1.0e-3f, "primary note committed two semitones up");
    check(std::abs(f.offset(f.keyB, 0) - 2.0f) < 1.0e-3f, "editable note committed two semitones up");
    check(std::abs(f.offset(f.keyB, 1)) < 1.0e-6f, "unselected editable note unchanged");
    check(Probe::primarySelection(f.roll) == std::vector<int>{0} && Probe::otherKeys(f.roll).contains(f.keyB, 0),
          "the moved notes stay selected after the commit");

    check(f.undo.undo() != nullptr, "the drag left an undo entry");
    check(std::abs(f.offset(f.keyA, 0)) < 1.0e-6f && std::abs(f.offset(f.keyB, 0)) < 1.0e-6f,
          "one undo restores both keys");
    check(!f.undo.canUndo(), "the drag was exactly one undo entry");
    f.roll.onHeartbeatTick();
    check(!f.roll.hasCrossTrackSelection(), "undo invalidates the editable selection (revision changed)");
}

void testDeleteAndArrowAcrossKeys()
{
    {
        Fixture f;
        f.marqueeFirstNotes();
        f.roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
        check(std::abs(f.offset(f.keyA, 0) - 1.0f) < 1.0e-3f && std::abs(f.offset(f.keyB, 0) - 1.0f) < 1.0e-3f,
              "Up transposes the selected notes of both keys by a semitone");
        check(std::abs(f.offset(f.keyA, 1)) < 1.0e-6f, "Up leaves unselected notes alone");
        f.roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
        check(std::abs(f.offset(f.keyB, 0) - 2.0f) < 1.0e-3f, "the selection survives the commit for the next Up");
        f.undo.undo();
        f.undo.undo();
        check(std::abs(f.offset(f.keyA, 0)) < 1.0e-6f && std::abs(f.offset(f.keyB, 0)) < 1.0e-6f && !f.undo.canUndo(),
              "each arrow press is one undo entry over both keys");
    }
    {
        Fixture f;
        f.marqueeFirstNotes();
        f.roll.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey));
        check(f.store->get(f.keyA)->notes.size() == 1 && f.store->get(f.keyB)->notes.size() == 1,
              "Delete removes the selected note on both keys");
        check(!f.roll.hasCrossTrackSelection() && Probe::primarySelection(f.roll).empty(),
              "nothing stays selected after Delete");
        f.undo.undo();
        check(f.store->get(f.keyA)->notes.size() == 2 && f.store->get(f.keyB)->notes.size() == 2 && !f.undo.canUndo(),
              "one undo restores the deleted notes of both keys");
    }
}

void testExternalRevisionClearsKey()
{
    Fixture f;
    f.click(f.noteCentre(Fixture::hzB, 1.0));
    check(f.roll.hasCrossTrackSelection(), "editable note selected");
    // Another editor (or the Control API) changes B's notes.
    auto changed = *f.store->get(f.keyB);
    changed.notes[1].pitchOffset = 0.5f;
    ++changed.notesRevision;
    f.store->put(f.keyB, changed);
    f.roll.onHeartbeatTick();
    check(!f.roll.hasCrossTrackSelection(), "an external revision change clears that key's selection");
}

void testSelectAllAndSingleTrackUnchanged()
{
    {
        Fixture f;
        f.roll.keyPressed(juce::KeyPress('A', juce::ModifierKeys::commandModifier, 0));
        check(Probe::primarySelection(f.roll) == (std::vector<int>{0, 1}), "Select All selects every primary note");
        const auto* entry = Probe::otherKeys(f.roll).find(f.keyB);
        check(entry != nullptr && entry->noteIndices == (std::vector<int>{0, 1}),
              "Select All selects every editable note");
    }
    {
        // No Editable placement: the multi-content path never takes over.
        Fixture f(false, false);
        f.marqueeFirstNotes();
        check(Probe::primarySelection(f.roll) == std::vector<int>{0} && !f.roll.hasCrossTrackSelection(),
              "single track: marquee selects on the primary only");
        f.roll.keyPressed(juce::KeyPress('A', juce::ModifierKeys::commandModifier, 0));
        check(Probe::primarySelection(f.roll) == (std::vector<int>{0, 1}) && !f.roll.hasCrossTrackSelection(),
              "single track: Select All as before");
        f.click(f.noteCentre(Fixture::hzB, 1.0));
        check(!f.roll.hasCrossTrackSelection(), "single track: no hidden cross-track selection");
    }
}

void testParameterPanelMixedValues()
{
    Fixture f;
    auto a = *f.store->get(f.keyA);
    a.notes[0].retuneSpeed = 0.8f;
    a.notes[0].vibratoDepth = 10.0f;
    ++a.notesRevision;
    f.store->put(f.keyA, a);
    auto b = *f.store->get(f.keyB);
    b.notes[0].retuneSpeed = 0.2f;
    b.notes[0].vibratoDepth = 10.0f;
    ++b.notesRevision;
    f.store->put(f.keyB, b);
    f.roll.onNotesRevisionChanged();

    f.marqueeFirstNotes();
    float retune = 0.0f, depth = 0.0f, rate = 0.0f;
    check(f.roll.getSingleSelectedNoteParameters(retune, depth, rate), "a cross-track selection has parameters");
    check(std::abs(depth - 10.0f) < 1.0e-3f, "shared vibrato depth is shown");
    const auto mixed = f.roll.getSelectionParameterMixedState();
    check(mixed.retuneSpeed && !mixed.vibratoDepth, "differing retune speed reads mixed, equal depth does not");

    ParameterPanel panel;
    panel.setMixedValues(mixed.retuneSpeed, mixed.vibratoDepth, mixed.vibratoRate);
    auto* retuneKnob = dynamic_cast<juce::Slider*>(&panel.getRetuneSpeedControl());
    auto* depthKnob = dynamic_cast<juce::Slider*>(&panel.getVibratoDepthControl());
    check(retuneKnob != nullptr && retuneKnob->getTextFromValue(retuneKnob->getValue()) == LOC_RAW("Mixed"),
          "the retune knob reads Mixed");
    check(depthKnob != nullptr && depthKnob->getTextFromValue(depthKnob->getValue()) != LOC_RAW("Mixed"),
          "the depth knob shows its value");

    const auto result = f.roll.editParameter(AudioEditingScheme::ParameterId::RetuneSpeed, 0.5f);
    check(result.status == AudioEditingScheme::ParameterEditStatus::Applied && result.changed,
          "turning the knob applies to the cross-track selection");
    check(std::abs(f.store->get(f.keyA)->notes[0].retuneSpeed - 0.5f) < 1.0e-4f
              && std::abs(f.store->get(f.keyB)->notes[0].retuneSpeed - 0.5f) < 1.0e-4f,
          "both keys take the knob value");
    check(!f.roll.getSelectionParameterMixedState().retuneSpeed, "the knob no longer reads mixed");
    panel.setMixedValues(false, false, false);
    check(retuneKnob != nullptr && retuneKnob->getTextFromValue(retuneKnob->getValue()) != LOC_RAW("Mixed"),
          "the knob shows its value again");
    f.undo.undo();
    check(std::abs(f.store->get(f.keyB)->notes[0].retuneSpeed - 0.2f) < 1.0e-4f && !f.undo.canUndo(),
          "the knob edit is one undo entry");
}

void testSnapAndNarrowing()
{
    Fixture f;
    f.marqueeFirstNotes();
    f.roll.applyAutoTuneToSelection();
    check(f.commands->autoSnapCalls.size() == 2, "AUTO/SNAP plans every selected key");
    if (f.commands->autoSnapCalls.size() == 2) {
        const auto& targets = f.commands->autoSnapCalls.front().targets;
        check(targets.has_value() && *targets == std::vector<std::size_t>{0}, "snap targets are the selected notes");
    }

    // Single-content tools narrow to the primary key before acting.
    f.roll.setCurrentTool(ToolId::DrawNote);
    Probe::mouseDown(f.roll, makeEvent(f.roll, {f.xFor(6.5), f.yFor(Fixture::hzA)}, {}));
    Probe::mouseUp(f.roll, makeEvent(f.roll, {f.xFor(6.5), f.yFor(Fixture::hzA)}, {}));
    check(!f.roll.hasCrossTrackSelection(), "a single-content tool drops the other tracks' selection");
}

float effectiveMidi(const Note& note)
{
    return PitchUtils::freqToMidi(note.getAdjustedPitch());
}

void testHarmonyOnCrossTrackSelection()
{
    // Shift by scale degree: the selected notes of both keys, one undo step, selection kept.
    {
        Fixture f(true, true);
        f.marqueeFirstNotes();
        const float a0 = effectiveMidi(f.store->get(f.keyA)->notes[0]);
        const float b0 = effectiveMidi(f.store->get(f.keyB)->notes[0]);
        f.roll.getHarmonyActions().shiftByScaleSteps(HarmonyTools::ScaleStepShift{2, 0}); // chromatic: +2 semitones
        check(std::abs(effectiveMidi(f.store->get(f.keyA)->notes[0]) - (a0 + 2.0f)) < 1.0e-3f
                  && std::abs(effectiveMidi(f.store->get(f.keyB)->notes[0]) - (b0 + 2.0f)) < 1.0e-3f,
              "harmony shift moves the selected notes on both tracks");
        check(std::abs(f.offset(f.keyA, 1)) < 1.0e-6f && std::abs(f.offset(f.keyB, 1)) < 1.0e-6f,
              "harmony shift leaves unselected notes alone");
        check(std::abs(f.offset(f.keyC, 0)) < 1.0e-6f, "harmony shift never edits a reference track");
        check(Probe::primarySelection(f.roll) == std::vector<int>{0} && Probe::otherKeys(f.roll).contains(f.keyB, 0),
              "the cross-track selection is re-established after the harmony edit");
        f.roll.onHeartbeatTick();
        check(f.roll.hasCrossTrackSelection(), "the re-established selection survives validation");
        check(f.undo.undo() != nullptr && !f.undo.canUndo(), "harmony shift across tracks is one undo entry");
        check(std::abs(effectiveMidi(f.store->get(f.keyB)->notes[0]) - b0) < 1.0e-3f, "one undo restores both tracks");
    }
    // Copy pitch: references are the shown tracks outside the selection (C), never a selected one.
    {
        Fixture f(true, true);
        f.marqueeFirstNotes();
        f.roll.getHarmonyActions().copyPitchFromReference(HarmonyTools::ScaleStepShift{0, 0});
        const float c = PitchUtils::freqToMidi(Fixture::hzC);
        check(std::abs(effectiveMidi(f.store->get(f.keyA)->notes[0]) - c) < 1.0e-3f
                  && std::abs(effectiveMidi(f.store->get(f.keyB)->notes[0]) - c) < 1.0e-3f,
              "copy pitch moves the selected notes of both tracks onto the reference track");
        check(f.roll.getHarmonyActions().lastHint().contains("2"), "the copy hint counts notes across tracks");
        check(f.undo.undo() != nullptr && !f.undo.canUndo(), "copy pitch across tracks is one undo entry");
    }
    // Quantize to reference starts: only the selected notes of each track move; one undo step.
    {
        Fixture f(true, true);
        f.store->put(f.keyC, makeContent(Fixture::hzC, 0.1)); // reference starts at 1.1 and 4.1 s
        f.marqueeFirstNotes();
        const auto gridA = f.store->get(f.keyA)->timeGrid;
        const auto gridB = f.store->get(f.keyB)->timeGrid;
        f.roll.getHarmonyActions().quantizeTiming(true, 1.0);
        const auto newA = f.store->get(f.keyA)->timeGrid;
        const auto newB = f.store->get(f.keyB)->timeGrid;
        check(newA != gridA && newB != gridB, "quantize edits both selected tracks");
        check(newA != nullptr && std::abs(newA->tauForward(1.0) - 1.1) < 1.0e-6
                  && std::abs(newA->tauForward(4.0) - 4.0) < 1.0e-6,
              "quantize moves the selected note of the active track only");
        check(newB != nullptr && std::abs(newB->tauForward(1.0) - 1.1) < 1.0e-6
                  && std::abs(newB->tauForward(4.0) - 4.0) < 1.0e-6,
              "quantize moves the selected note of the editable track only");
        f.roll.onHeartbeatTick();
        check(f.roll.hasCrossTrackSelection() && Probe::primarySelection(f.roll) == std::vector<int>{0},
              "the selection survives a timing edit (notes keep their indices)");
        check(f.undo.undo() != nullptr && !f.undo.canUndo(), "quantize across tracks is one undo entry");
        check(f.store->get(f.keyA)->timeGrid == gridA && f.store->get(f.keyB)->timeGrid == gridB,
              "one undo restores both grids");
    }
    // Align timing to the reference: the same treatment.
    {
        Fixture f(true, true);
        f.store->put(f.keyC, makeContent(Fixture::hzC, 0.1));
        f.marqueeFirstNotes();
        f.roll.getHarmonyActions().alignTimingToReference(1.0);
        const auto newA = f.store->get(f.keyA)->timeGrid;
        const auto newB = f.store->get(f.keyB)->timeGrid;
        check(newA != nullptr && newB != nullptr && std::abs(newA->tauForward(1.0) - 1.1) < 1.0e-6
                  && std::abs(newB->tauForward(1.0) - 1.1) < 1.0e-6,
              "align moves the selected notes of both tracks to the reference");
        check(std::abs(newB->tauForward(4.0) - 4.0) < 1.0e-6, "align leaves unselected notes alone");
        check(f.undo.undo() != nullptr && !f.undo.canUndo(), "align across tracks is one undo entry");
    }
}

void testRobustness()
{
    // An external edit during a multi-key drag: the release commits nothing and nothing breaks.
    {
        Fixture f;
        f.marqueeFirstNotes();
        const auto from = f.noteCentre(Fixture::hzB, 1.0);
        Probe::mouseDown(f.roll, makeEvent(f.roll, from, {}));
        Probe::mouseDrag(f.roll, makeEvent(f.roll, from.translated(0, -12), {}));
        auto changed = *f.store->get(f.keyB);
        changed.notes[1].pitchOffset = 0.5f;
        ++changed.notesRevision;
        f.store->put(f.keyB, changed);
        f.roll.onHeartbeatTick(); // never drops keys during the drag
        Probe::mouseDrag(f.roll, makeEvent(f.roll, from.translated(0, -24), {}));
        Probe::mouseUp(f.roll, makeEvent(f.roll, from.translated(0, -24), {}));
        check(!f.undo.canUndo() && std::abs(f.offset(f.keyA, 0)) < 1.0e-6f,
              "a drag over a content changed meanwhile commits nothing");
        f.roll.onHeartbeatTick();
        check(!Probe::otherKeys(f.roll).find(f.keyB), "the stale key is dropped after the drag");
    }
    // The editable track is un-flagged during a drag: the drag is cancelled, nothing is edited.
    {
        Fixture f;
        f.marqueeFirstNotes();
        const auto from = f.noteCentre(Fixture::hzB, 1.0);
        Probe::mouseDown(f.roll, makeEvent(f.roll, from, {}));
        Probe::mouseDrag(f.roll, makeEvent(f.roll, from.translated(0, -24), {}));
        TimelineContentPlacement reference;
        reference.contentKey = f.keyB;
        reference.projection = kProjection;
        reference.role = PlacementRole::Reference;
        reference.trackKey = "2";
        f.roll.setDerivedReferencePlacements({reference});
        check(Probe::preview(f.roll, f.keyB) == nullptr && Probe::preview(f.roll, f.keyA) == nullptr,
              "un-flagging the track mid-drag cancels the preview");
        Probe::mouseDrag(f.roll, makeEvent(f.roll, from.translated(0, -36), {}));
        Probe::mouseUp(f.roll, makeEvent(f.roll, from.translated(0, -36), {}));
        check(!f.undo.canUndo() && std::abs(f.offset(f.keyB, 0)) < 1.0e-6f && std::abs(f.offset(f.keyA, 0)) < 1.0e-6f,
              "a cancelled drag edits neither track");
        check(!f.roll.hasCrossTrackSelection(), "the un-flagged track's notes leave the selection");
    }
    // The editable track is deleted while selected: the selection drops it, keys do nothing stale.
    {
        Fixture f;
        f.marqueeFirstNotes();
        f.store->contents.erase(f.keyB);
        f.roll.setDerivedReferencePlacements({});
        check(!f.roll.hasCrossTrackSelection(), "a deleted track leaves the selection");
        check(Probe::primarySelection(f.roll) == std::vector<int>{0}, "the active track's selection stays");
        f.roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey)); // the single-content path, no stale key
        check(!f.roll.hasCrossTrackSelection() && f.store->get(f.keyB) == nullptr,
              "keys after a deletion never reach the deleted track");
    }
    // Undo during a drag (another window or the host): nothing is committed by the release.
    {
        Fixture f;
        f.marqueeFirstNotes();
        f.roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
        const auto from = f.noteCentre(Fixture::hzB * std::pow(2.0f, 1.0f / 12.0f), 1.0);
        Probe::mouseDown(f.roll, makeEvent(f.roll, from, {}));
        Probe::mouseDrag(f.roll, makeEvent(f.roll, from.translated(0, -24), {}));
        f.undo.undo();
        Probe::mouseUp(f.roll, makeEvent(f.roll, from.translated(0, -24), {}));
        check(!f.undo.canUndo() && std::abs(f.offset(f.keyA, 0)) < 1.0e-6f && std::abs(f.offset(f.keyB, 0)) < 1.0e-6f,
              "undo during a drag wins; the release commits nothing");
    }
}

void testCaptureSegmentsNotCrossSelectable()
{
    // Capture mode: inactive segments of the edited track are Editable only to keep their waveform;
    // they are never part of a cross-track selection.
    Fixture f(false, false);
    TimelineContentPlacement segment;
    segment.contentKey = f.keyB;
    segment.projection = kProjection;
    segment.role = PlacementRole::Editable;
    segment.sameTrackInactive = true;
    f.roll.setDerivedReferencePlacements({segment});
    f.click(f.noteCentre(Fixture::hzB, 1.0));
    check(!f.roll.hasCrossTrackSelection(), "a click on an inactive capture segment does not cross-select it");
    check(f.recorder.activations.size() == 1 && f.recorder.activations.front() == f.keyB,
          "a click on an inactive capture segment activates it, as before");
    f.marqueeFirstNotes();
    check(!f.roll.hasCrossTrackSelection() && Probe::primarySelection(f.roll) == std::vector<int>{0},
          "a marquee over an inactive capture segment selects only the active segment");
    f.roll.keyPressed(juce::KeyPress('A', juce::ModifierKeys::commandModifier, 0));
    check(!f.roll.hasCrossTrackSelection(), "Select All skips inactive capture segments");
    f.roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
    check(std::abs(f.offset(f.keyB, 0)) < 1.0e-6f, "Up never edits an inactive capture segment");
}

void testEyeButtonCyclesThreeStates()
{
    struct PanelRecorder : TrackPanelComponent::Listener
    {
        void trackSelected(int) override {}
        void trackMuteToggled(int, bool) override {}
        void trackSoloToggled(int, bool) override {}
        void trackVolumeChanged(int, float) override {}
        void trackNoteEditorDisplayChangeRequested(int trackId, bool show, bool editable) override
        {
            requests.push_back({trackId, show, editable});
        }
        struct Request { int trackId; bool show; bool editable; };
        std::vector<Request> requests;
    };
    TrackPanelComponent panel;
    PanelRecorder recorder;
    panel.addListener(&recorder);
    NoteEditorDisplayButton* eye = nullptr;
    for (auto* child : panel.getChildren())
        if (auto* button = dynamic_cast<NoteEditorDisplayButton*>(child)) {
            eye = button;
            break;
        }
    check(eye != nullptr && eye->onClick != nullptr, "track 1 has an eye button");
    if (eye == nullptr || eye->onClick == nullptr)
        return;
    // Click, then let the host write the state back, three times: hidden -> shown -> editable -> hidden.
    const NoteEditorDisplayState expected[] = {NoteEditorDisplayState::Visible, NoteEditorDisplayState::Editable,
                                               NoteEditorDisplayState::Hidden};
    for (const auto state : expected) {
        eye->onClick();
        check(!recorder.requests.empty(), "a click requests a display change");
        if (recorder.requests.empty())
            return;
        const auto request = recorder.requests.back();
        panel.setTrackNoteEditorDisplay(request.trackId, request.show, request.editable);
        check(panel.getTrackNoteEditorDisplay(0) == state, "the eye click cycles hidden, shown, editable");
    }
    check(recorder.requests.size() == 3 && recorder.requests[1].show && recorder.requests[1].editable,
          "the second click asks for editable (which implies shown)");
    check(eye->getTooltip().contains(LOC_RAW("Click to cycle: hidden, shown (reference), editable (select and edit "
                                             "its notes together with the active track)")),
          "the tooltip explains the three-state click");
    panel.removeListener(&recorder);
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    testClickSelectsEditableAndReferenceActivates();
    testCtrlClickTogglesAcrossKeys();
    testMarqueeSelectsAcrossPlacements();
    testDragPreviewAndSingleUndo();
    testDeleteAndArrowAcrossKeys();
    testExternalRevisionClearsKey();
    testSelectAllAndSingleTrackUnchanged();
    testParameterPanelMixedValues();
    testSnapAndNarrowing();
    testHarmonyOnCrossTrackSelection();
    testRobustness();
    testCaptureSegmentsNotCrossSelectable();
    testEyeButtonCyclesThreeStates();
    if (failures != 0) {
        std::fprintf(stderr, "PianoRollMultiContentTests: %d failure(s)\n", failures);
        return 1;
    }
    std::puts("PianoRollMultiContentTests passed (click/ctrl/marquee selection across placements, reference "
              "activation, multi-key drag preview and single undo, arrow/Delete across keys, external revision, "
              "Select All, single-track unchanged, mixed parameter readout and knob edit, snap, narrowing, harmony "
              "tools on a cross-track selection, external edits/un-flag/delete/undo during a drag, Capture "
              "segments, three-state eye button).");
    return 0;
}
