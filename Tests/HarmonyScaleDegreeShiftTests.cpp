// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Scale-degree shift tests (pure standard library). The "Sonaria" block ports the degree-shift
// cases of Sonaria's tests/KeyDetectionTests.cpp (https://github.com/narusenia/sonaria, commit
// 8ab3aa49, Copyright (c) 2026 Narusenia and contributors, GNU AGPL v3) to OpenTune's API.

#include "Utils/HarmonyTools/ScaleDegreeShift.h"
#include "Utils/PitchUtils.h"

#include <cmath>
#include <cstdio>
#include <limits>

using namespace OpenTune;
using namespace OpenTune::HarmonyTools;

namespace {

int failures = 0;

void expect(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

ScaleSnapConfig scale(ScaleMode mode, int root)
{
    ScaleSnapConfig config;
    config.mode = mode;
    config.root = root;
    return config;
}

const ScaleSnapConfig kCMajor = scale(ScaleMode::Major, 0);

/** Sonaria-style call: interval number (3 = a third), result as MIDI. */
double byInterval(double midi, int interval, ScaleMode mode, int root)
{
    const auto result = shiftMidiByScaleSteps(midi, scaleStepShiftForInterval(interval), scale(mode, root));
    return midi + result.semitones;
}

double bySteps(double midi, int steps, const ScaleSnapConfig& config, int octaves = 0)
{
    return midi + shiftMidiByScaleSteps(midi, {steps, octaves}, config).semitones;
}

void testSonariaCases()
{
    // Degree shifts in C major: E up a third is G, F up a third is A, G down a third is E.
    expect(byInterval(64.0, 3, ScaleMode::Major, 0) == 67.0, "Sonaria: C major E + third = G");
    expect(byInterval(65.0, 3, ScaleMode::Major, 0) == 69.0, "Sonaria: C major F + third = A");
    expect(byInterval(67.0, -3, ScaleMode::Major, 0) == 64.0, "Sonaria: C major G - third = E");
    expect(byInterval(71.0, 2, ScaleMode::Major, 0) == 72.0, "Sonaria: C major B + second = C");
    expect(byInterval(60.0, 8, ScaleMode::Major, 0) == 72.0, "Sonaria: octave up");
    expect(byInterval(60.0, -8, ScaleMode::Major, 0) == 48.0, "Sonaria: octave down");
    // Cents ride along: E4 +20 ct up a third is G4 +20 ct.
    expect(std::abs(byInterval(64.2, 3, ScaleMode::Major, 0) - 67.2) < 1e-9, "Sonaria: cents ride along");
    // Off-scale F#4 moves from F4: F up a third is A, so F# lands on A# and is flagged.
    const auto offScale = shiftMidiByScaleSteps(66.0, scaleStepShiftForInterval(3), kCMajor);
    expect(offScale.valid && 66.0 + offScale.semitones == 70.0 && offScale.outOfScale,
           "Sonaria: off-scale F# + third = A#, flagged");
    expect(!shiftMidiByScaleSteps(64.0, scaleStepShiftForInterval(3), kCMajor).outOfScale,
           "Sonaria: E is in C major");
    // A minor: C up a third is E, A up a third is C.
    expect(byInterval(60.0, 3, ScaleMode::Minor, 9) == 64.0, "Sonaria: A minor C + third = E");
    expect(byInterval(57.0, 3, ScaleMode::Minor, 9) == 60.0, "Sonaria: A minor A + third = C");
}

void testIntervalMapping()
{
    const auto check = [](int interval, int steps, int octaves) {
        const auto shift = scaleStepShiftForInterval(interval);
        return shift.scaleSteps == steps && shift.octaves == octaves;
    };
    expect(check(1, 0, 0) && check(0, 0, 0) && check(-1, 0, 0), "interval: unison");
    expect(check(2, 1, 0) && check(3, 2, 0) && check(7, 6, 0), "interval: up");
    expect(check(-2, -1, 0) && check(-3, -2, 0) && check(-7, -6, 0), "interval: down");
    expect(check(8, 0, 1) && check(-8, 0, -1) && check(15, 0, 1) && check(-12, 0, -1), "interval: octave");
}

void testScaleStepsOnOpenTuneModel()
{
    // "A third up" is two scale steps.
    expect(bySteps(64.0, 2, kCMajor) == 67.0, "C major: E + 2 steps = G");
    expect(bySteps(65.0, 2, kCMajor) == 69.0, "C major: F + 2 steps = A");
    expect(bySteps(60.0, 1, kCMajor) == 62.0 && bySteps(64.0, 1, kCMajor) == 65.0, "C major: seconds");
    // Negative shifts.
    expect(bySteps(67.0, -2, kCMajor) == 64.0, "C major: G - 2 steps = E");
    expect(bySteps(60.0, -1, kCMajor) == 59.0 && bySteps(60.0, -2, kCMajor) == 57.0, "C major: below C");
    // Whole scale turns are octaves, and octaves add 12.
    expect(bySteps(60.0, 7, kCMajor) == 72.0 && bySteps(60.0, -7, kCMajor) == 48.0, "C major: 7 steps = octave");
    expect(bySteps(60.0, 9, kCMajor) == 76.0, "C major: C + 9 steps = E an octave up");
    expect(bySteps(60.0, -9, kCMajor) == 45.0, "C major: C - 9 steps = A an octave down");
    expect(bySteps(64.0, 0, kCMajor, 1) == 76.0 && bySteps(64.0, 0, kCMajor, -2) == 40.0, "octaves");
    expect(bySteps(64.0, 2, kCMajor, 1) == 79.0, "third plus octave");
    expect(bySteps(64.0, 0, kCMajor) == 64.0, "zero shift");
    expect(bySteps(64.0, 700, kCMajor) == 64.0 + 1200.0, "large step counts wrap by octaves");

    // Other keys and modes.
    const auto gMajor = scale(ScaleMode::Major, 7);
    expect(bySteps(71.0, 2, gMajor) == 74.0, "G major: B + 2 steps = D");
    expect(bySteps(72.0, 2, gMajor) == 76.0, "G major: C + 2 steps = E");
    expect(bySteps(74.0, 2, gMajor) == 78.0, "G major: D + 2 steps = F#");
    const auto aMinor = scale(ScaleMode::Minor, 9);
    expect(bySteps(64.0, 2, aMinor) == 67.0, "A minor: E + 2 steps = G");
    expect(bySteps(69.0, -2, aMinor) == 65.0, "A minor: A - 2 steps = F");
    const auto aHarmonic = scale(ScaleMode::HarmonicMinor, 9);
    expect(bySteps(64.0, 2, aHarmonic) == 68.0, "A harmonic minor: E + 2 steps = G#");
    const auto dDorian = scale(ScaleMode::Dorian, 2);
    expect(bySteps(65.0, 2, dDorian) == 69.0 && bySteps(71.0, 1, dDorian) == 72.0, "D dorian");
    const auto gMixo = scale(ScaleMode::Mixolydian, 7);
    expect(bySteps(71.0, 2, gMixo) == 74.0 && bySteps(76.0, 1, gMixo) == 77.0, "G mixolydian: F natural");
    const auto cPentaMajor = scale(ScaleMode::PentatonicMajor, 0);
    expect(bySteps(64.0, 1, cPentaMajor) == 67.0, "C major pentatonic: E + 1 step = G");
    expect(bySteps(60.0, 5, cPentaMajor) == 72.0, "C major pentatonic: 5 steps = octave");
    const auto aPentaMinor = scale(ScaleMode::PentatonicMinor, 9);
    expect(bySteps(69.0, 1, aPentaMinor) == 72.0 && bySteps(69.0, -1, aPentaMinor) == 67.0, "A minor pentatonic");

    // Chromatic: one step is one semitone, never out of scale.
    const ScaleSnapConfig chromatic;  // the UI's nullopt fallback
    expect(harmonyScaleOrChromatic(std::nullopt).mode == ScaleMode::Chromatic, "nullopt is chromatic");
    expect(harmonyScaleOrChromatic(kCMajor).mode == ScaleMode::Major, "a config passes through");
    expect(bySteps(61.0, 3, chromatic) == 64.0 && bySteps(61.0, -13, chromatic) == 48.0, "chromatic steps");
    expect(!shiftMidiByScaleSteps(61.0, {3, 0}, chromatic).outOfScale, "chromatic: never out of scale");
}

void testOutOfScaleAndRounding()
{
    // F#4 in C major moves from F: - 2 steps from F is D, so F# lands on D# (63), flagged.
    const auto down = shiftMidiByScaleSteps(66.0, {-2, 0}, kCMajor);
    expect(down.valid && down.semitones == -3 && down.outOfScale, "out of scale downwards");
    // The walk starts from the tone BELOW (D#4 counts as D, A#4 as A): D -> E is 2 semitones,
    // while starting from E (above) would give E -> F, 1 semitone.
    const auto dSharp = shiftMidiByScaleSteps(63.0, {1, 0}, kCMajor);
    expect(dSharp.semitones == 2 && dSharp.outOfScale, "out of scale: D# + 1 step moves like D -> E");
    expect(shiftMidiByScaleSteps(70.0, {1, 0}, kCMajor).semitones == 2, "out of scale: A# + 1 step moves like A -> B");
    expect(shiftMidiByScaleSteps(70.0, {-1, 0}, kCMajor).semitones == -2, "out of scale: A# - 1 step moves like A -> G");
    // C#4 + octave stays C# and is flagged.
    const auto octave = shiftMidiByScaleSteps(61.0, {0, 1}, kCMajor);
    expect(octave.semitones == 12 && octave.outOfScale, "out of scale octave");
    // The rounded semitone decides the scale tone; the fraction is kept by the caller.
    expect(shiftMidiByScaleSteps(64.45, {2, 0}, kCMajor).semitones == 3, "64.45 counts as E");
    expect(shiftMidiByScaleSteps(64.55, {2, 0}, kCMajor).semitones == 4, "64.55 counts as F");
    expect(shiftMidiByScaleSteps(64.0, {2, 0}, kCMajor).deltaCents() == 300.0, "deltaCents is 100 x semitones");

    // A custom mask works the same (here: C, E, G only).
    PitchClassMask triad{};
    triad[0] = triad[4] = triad[7] = true;
    expect(bySteps(60.0, 1, ScaleSnapConfig{}) == 61.0, "baseline chromatic");
    expect(60.0 + shiftMidiByScaleSteps(60.0, {1, 0}, triad).semitones == 64.0, "custom mask: C + 1 = E");
    expect(60.0 + shiftMidiByScaleSteps(60.0, {3, 0}, triad).semitones == 72.0, "custom mask: 3 steps = octave");

    // Invalid input.
    expect(!shiftMidiByScaleSteps(0.0, {2, 0}, kCMajor).valid, "midi 0 is invalid");
    expect(!shiftMidiByScaleSteps(-3.0, {2, 0}, kCMajor).valid, "negative midi is invalid");
    expect(!shiftMidiByScaleSteps(std::numeric_limits<double>::quiet_NaN(), {2, 0}, kCMajor).valid, "NaN invalid");
    expect(!shiftMidiByScaleSteps(60.0, {2, 0}, PitchClassMask{}).valid, "empty mask is invalid");
}

void testNotes()
{
    const float tuning = 440.0f;
    Note e4;
    e4.pitch = PitchUtils::midiToFreq(64.0f, tuning);
    expect(shiftNoteByScaleSteps(e4, {2, 0}, kCMajor, tuning).deltaCents() == 300.0, "note E4 + third = +300 ct");

    // The effective pitch counts: base C4 with pitchOffset +4 semitones is an E4.
    Note offsetNote;
    offsetNote.pitch = PitchUtils::midiToFreq(60.0f, tuning);
    offsetNote.pitchOffset = 4.0f;
    const auto midi = effectiveMidiOf(offsetNote, tuning);
    expect(midi && std::abs(*midi - 64.0) < 1e-3, "effective pitch includes pitchOffset");
    expect(shiftNoteByScaleSteps(offsetNote, {2, 0}, kCMajor, tuning).semitones == 3, "offset note shifts from E");

    // Tuning reference is respected (A4 = 442 Hz).
    Note e4At442;
    e4At442.pitch = PitchUtils::midiToFreq(64.0f, 442.0f);
    expect(shiftNoteByScaleSteps(e4At442, {2, 0}, kCMajor, 442.0f).semitones == 3, "tuning 442");

    Note unvoiced;
    unvoiced.pitch = 0.0f;
    expect(!effectiveMidiOf(unvoiced, tuning).has_value(), "unvoiced note has no midi");
    expect(!shiftNoteByScaleSteps(unvoiced, {2, 0}, kCMajor, tuning).valid, "unvoiced note is invalid");
}

} // namespace

int main()
{
    testSonariaCases();
    testIntervalMapping();
    testScaleStepsOnOpenTuneModel();
    testOutOfScaleAndRounding();
    testNotes();
    if (failures != 0) {
        std::fprintf(stderr, "HarmonyScaleDegreeShiftTests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("HarmonyScaleDegreeShiftTests passed\n");
    return 0;
}
