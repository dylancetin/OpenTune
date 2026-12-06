// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Degree walk ported from Sonaria's ScaleUtils::shiftByDegree
// (https://github.com/narusenia/sonaria, commit 8ab3aa49), Copyright (c) 2026 Narusenia and
// contributors, GNU AGPL v3. See ScaleDegreeShift.h and NOTICE.txt.
#include "ScaleDegreeShift.h"

#include "../PitchUtils.h"

#include <cmath>
#include <cstddef>

namespace OpenTune::HarmonyTools {

namespace {

bool inMask(const PitchClassMask& mask, int midiNote) noexcept
{
    const int pitchClass = ((midiNote % 12) + 12) % 12;
    return mask[static_cast<std::size_t>(pitchClass)];
}

int toneCount(const PitchClassMask& mask) noexcept
{
    int count = 0;
    for (const bool tone : mask)
        count += tone ? 1 : 0;
    return count;
}

} // namespace

PitchClassMask pitchClassMaskFor(const ScaleSnapConfig& scale) noexcept
{
    return buildPitchClassMask(scale.mode, scale.root);
}

ScaleSnapConfig harmonyScaleOrChromatic(const std::optional<ScaleSnapConfig>& scale) noexcept
{
    return scale.value_or(ScaleSnapConfig{});
}

ScaleStepShift scaleStepShiftForInterval(int intervalNumber) noexcept
{
    if (intervalNumber >= 8)
        return {0, 1};
    if (intervalNumber <= -8)
        return {0, -1};
    if (intervalNumber > 1)
        return {intervalNumber - 1, 0};
    if (intervalNumber < -1)
        return {intervalNumber + 1, 0};
    return {0, 0};
}

ScaleDegreeShiftResult shiftMidiByScaleSteps(double midi, ScaleStepShift shift,
                                             const PitchClassMask& mask) noexcept
{
    ScaleDegreeShiftResult result;
    const int tones = toneCount(mask);
    if (!std::isfinite(midi) || midi <= 0.0 || tones == 0)
        return result;

    const int semitone = static_cast<int>(std::lround(midi));

    // The scale tone the walk starts from: the pitch itself, or the nearest tone below it.
    int base = semitone;
    for (int i = 0; i < 12 && !inMask(mask, base); ++i)
        --base;

    // Whole turns of the scale are octaves; walk only the remainder tone by tone.
    const int turns = shift.scaleSteps / tones;
    int steps = shift.scaleSteps % tones;
    int target = base + 12 * turns;
    while (steps > 0) {
        ++target;
        if (inMask(mask, target))
            --steps;
    }
    while (steps < 0) {
        --target;
        if (inMask(mask, target))
            ++steps;
    }
    target += 12 * shift.octaves;

    result.valid = true;
    result.semitones = target - base;
    result.outOfScale = base != semitone;
    return result;
}

ScaleDegreeShiftResult shiftMidiByScaleSteps(double midi, ScaleStepShift shift,
                                             const ScaleSnapConfig& scale) noexcept
{
    return shiftMidiByScaleSteps(midi, shift, pitchClassMaskFor(scale));
}

std::optional<double> effectiveMidiOf(const Note& note, float tuningHz) noexcept
{
    const float hz = note.getAdjustedPitch();
    if (!(hz > 0.0f) || !(tuningHz > 0.0f))
        return std::nullopt;
    const double midi = static_cast<double>(PitchUtils::freqToMidi(hz, tuningHz));
    if (!std::isfinite(midi) || midi <= 0.0)
        return std::nullopt;
    return midi;
}

ScaleDegreeShiftResult shiftNoteByScaleSteps(const Note& note, ScaleStepShift shift,
                                             const ScaleSnapConfig& scale, float tuningHz) noexcept
{
    const auto midi = effectiveMidiOf(note, tuningHz);
    if (!midi)
        return {};
    return shiftMidiByScaleSteps(*midi, shift, scale);
}

} // namespace OpenTune::HarmonyTools
