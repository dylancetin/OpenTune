// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Shift by scale degree (harmony tool, phase 3a).
//
// The degree-walk algorithm is ported from Sonaria's ScaleUtils::shiftByDegree
// (https://github.com/narusenia/sonaria, commit 8ab3aa49, Source/Utils/ScaleUtils.h),
// Copyright (c) 2026 Narusenia and contributors, licensed under the GNU Affero General
// Public License v3. Adapted to OpenTune's scale model (ScaleSnapConfig / pitch-class mask)
// and split into scale steps + octaves. See NOTICE.txt.
#pragma once

#include "../NoteGeneratorTypes.h"

#include <array>
#include <optional>

namespace OpenTune::HarmonyTools {

/** 12 pitch classes, index 0 = C. true = the pitch class is a tone of the scale. */
using PitchClassMask = std::array<bool, 12>;

/**
 * The pitch-class mask of a scale, the same one ScaleAssist draws and planAutoSnap snaps to
 * (buildPitchClassMask(mode, root)). Chromatic gives all 12 classes.
 */
PitchClassMask pitchClassMaskFor(const ScaleSnapConfig& scale) noexcept;

/**
 * The scale the harmony tools use for a UI/AUTO scale config. The UI mapping
 * (makeScaleSnapConfigFromUi / makeScaleSnapConfig(DetectedKey)) returns nullopt for
 * Chromatic; that maps to ScaleSnapConfig{root 0, Chromatic}, where one scale step is one
 * semitone. This is the same fallback planAutoSnap's caller uses (value_or(ScaleSnapConfig{})).
 */
ScaleSnapConfig harmonyScaleOrChromatic(const std::optional<ScaleSnapConfig>& scale) noexcept;

/**
 * A shift expressed as scale steps plus whole octaves.
 *
 * scaleSteps counts tones of the scale: in C major, E + 2 steps = G (a third up),
 * F + 2 steps = A, G - 2 steps = E. In a 7-tone scale 7 steps are one octave; in a pentatonic
 * scale 5 steps are; in Chromatic one step is one semitone. octaves adds 12 semitones each.
 */
struct ScaleStepShift
{
    int scaleSteps = 0;
    int octaves = 0;
};

/**
 * Converts a musical interval number (Sonaria's "degree" argument) to scale steps:
 * 1 (and 0, -1) = unison, 2 = a second up (1 step), 3 = a third up (2 steps), ... 7 = a seventh
 * up (6 steps), negative numbers go down; |interval| >= 8 is one octave up/down (exactly 12
 * semitones, also in non-7-tone scales), as in Sonaria.
 */
ScaleStepShift scaleStepShiftForInterval(int intervalNumber) noexcept;

/** The result of shifting one pitch. */
struct ScaleDegreeShiftResult
{
    /** false: the input pitch is not a positive finite MIDI value or the mask is empty;
        the other fields are then zero. */
    bool valid = false;
    /** The move in WHOLE semitones. Fractional cents and in-note pitch movement are kept. */
    int semitones = 0;
    /** The pitch, rounded to the nearest semitone, was not a tone of the scale. It was moved
        from the nearest scale tone below it, so it keeps its distance to that tone (in C major
        F#4 + 2 steps -> A#4, because F4 + 2 steps -> A4). The UI should flag such notes. */
    bool outOfScale = false;

    /** The move in cents (100 * semitones): the deltaCents of a ContentNoteValueEdit::ShiftCents. */
    double deltaCents() const noexcept { return 100.0 * static_cast<double>(semitones); }
};

/**
 * Shifts a pitch by scale steps and octaves on a pitch-class mask (custom masks work too).
 *
 * @param midi  pitch as fractional MIDI note number in the tuning the caller uses
 *              (69 = the tuning reference A4). It is rounded to the nearest semitone to find its
 *              scale tone; the fraction does not change the result.
 */
ScaleDegreeShiftResult shiftMidiByScaleSteps(double midi, ScaleStepShift shift,
                                             const PitchClassMask& mask) noexcept;

/** As above, with the mask of the scale config (root 0..11 = C..B, mode). */
ScaleDegreeShiftResult shiftMidiByScaleSteps(double midi, ScaleStepShift shift,
                                             const ScaleSnapConfig& scale) noexcept;

/**
 * The effective pitch of a note as fractional MIDI: Note::getAdjustedPitch() (base pitch Hz with
 * pitchOffset semitones applied; what the piano roll draws and renders) converted with the given
 * tuning reference (Hz, A4; pass TuningConfig::currentTuningHz() once per operation).
 * nullopt when the note has no pitch (pitch <= 0 Hz, e.g. an unvoiced note).
 * originalPitch (the correction anchor) is not used.
 */
std::optional<double> effectiveMidiOf(const Note& note, float tuningHz) noexcept;

/** Shifts a note's effective pitch (see effectiveMidiOf). Invalid for notes without pitch. */
ScaleDegreeShiftResult shiftNoteByScaleSteps(const Note& note, ScaleStepShift shift,
                                             const ScaleSnapConfig& scale, float tuningHz) noexcept;

} // namespace OpenTune::HarmonyTools
