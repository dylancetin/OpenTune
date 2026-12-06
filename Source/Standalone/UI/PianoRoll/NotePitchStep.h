// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

/**
 * Per-note pitch targets of the piano-roll pitch gestures (whole-note drag and
 * Up/Down keys), shared by the single-content tool handler and the multi-content
 * path (MultiContentInteraction), so both snap exactly alike.
 *
 * - Drag: OpenTune quantizes every note to the active scale, or moves the whole
 *   selection by the anchor's whole-semitone step when "standard pitch" whole-note
 *   moves are preferred; OpenDyne follows the Pitch Grid (Key Scale / Chromatic /
 *   No Snap). Alt held during the drag bypasses all snapping (continuous cents).
 * - Keys: next step of the grid (scale degree, semitone, or 1 cent with No Snap),
 *   1 cent (fine), a semitone ignoring the scale, or back to the sung pitch.
 */

#include "UI/ToolIds.h"
#include "Utils/Note.h"
#include "Utils/NoteGeneratorTypes.h"
#include "Utils/PitchUtils.h"

#include <cmath>
#include <optional>

namespace OpenTune::NotePitchStep {

struct DragMode
{
    bool openDyne = false;
    bool altBypass = false;
    bool snapWholeMoveToStandardPitch = false; // OpenTune preference, ignored with Alt or in OpenDyne
    PitchGridMode gridMode = PitchGridMode::KeyScale;
    std::optional<ScaleSnapConfig> scaleSnap;

    bool wholeMoveSnaps() const noexcept { return !openDyne && !altBypass && snapWholeMoveToStandardPitch; }
};

/** The semitone delta applied to every dragged note: the raw mouse delta, or with
    standard-pitch whole moves the step that puts the anchor on a whole semitone. */
inline float wholeMoveDeltaSemitones(const Note& anchorBaseline, float deltaSemitones, const DragMode& mode)
{
    if (!mode.wholeMoveSnaps())
        return deltaSemitones;
    const float anchorMidi = PitchUtils::freqToMidi(anchorBaseline.pitch) + anchorBaseline.pitchOffset;
    return std::round(anchorMidi + deltaSemitones) - anchorMidi;
}

/** The note's pitch offset after a drag by wholeMoveDelta semitones from its baseline. */
inline float dragPitchOffset(const Note& baseline, float wholeMoveDelta, const DragMode& mode)
{
    // Continuous base MIDI (not rounded first): snapping keeps continuous semantics.
    const float baseMidi = PitchUtils::freqToMidi(baseline.pitch);
    const float targetMidi = baseMidi + baseline.pitchOffset + wholeMoveDelta;
    float snappedMidi = targetMidi;
    if (!mode.altBypass && !mode.wholeMoveSnaps()) {
        if (!mode.openDyne || mode.gridMode == PitchGridMode::KeyScale)
            snappedMidi = mode.scaleSnap.value_or(ScaleSnapConfig{}).quantizeMidiToActiveScale(targetMidi);
        else if (mode.gridMode == PitchGridMode::Chromatic)
            snappedMidi = std::round(targetMidi);
        // NoSnap: free, continuous cents.
    }
    // pitchOffset = snappedMidi - baseMidi, so getAdjustedPitch() is exactly the target.
    return snappedMidi - baseMidi;
}

struct KeyMode
{
    bool openDyne = false;
    bool standardPitch = false; // OpenTune "standard pitch" whole-note moves
    PitchGridMode gridMode = PitchGridMode::KeyScale;
    ScaleSnapConfig scaleSnap;
};

struct KeyStep
{
    int direction = 0;                  // +1 up, -1 down (0 with resetToSung)
    bool fineCents = false;             // 1 cent without the grid
    bool resetToSung = false;           // back to the sung pitch (originalPitch)
    bool semitoneIgnoringScale = false; // next whole semitone whatever the grid
};

/** The note's target MIDI pitch for one key press. */
inline float keyTargetMidi(const Note& note, const KeyStep& step, const KeyMode& mode)
{
    const bool noSnap = mode.openDyne && mode.gridMode == PitchGridMode::NoSnap;
    const bool scaleSnapEnabled = mode.openDyne ? mode.gridMode == PitchGridMode::KeyScale : !mode.standardPitch;
    const float currentMidi = PitchUtils::freqToMidi(note.pitch) + note.pitchOffset;
    const int direction = step.direction;
    float targetMidi = currentMidi;
    if (step.resetToSung) {
        // originalPitch is the sung pitch; notes without it have nothing to return to.
        if (note.originalPitch > 0.0f)
            targetMidi = PitchUtils::freqToMidi(note.originalPitch);
    } else if (step.fineCents) {
        targetMidi += static_cast<float>(direction) * 0.01f;
    } else if (step.semitoneIgnoringScale) {
        targetMidi = direction > 0 ? std::floor(currentMidi) + 1.0f : std::ceil(currentMidi) - 1.0f;
    } else if (noSnap) {
        targetMidi += static_cast<float>(direction) * 0.01f;
    } else if (scaleSnapEnabled) {
        const float firstCandidate = direction > 0 ? std::floor(currentMidi) + 1.0f : std::ceil(currentMidi) - 1.0f;
        for (int distance = 0; distance < 12; ++distance) {
            const float candidate = firstCandidate + static_cast<float>(direction * distance);
            if (std::abs(mode.scaleSnap.quantizeMidiToActiveScale(candidate) - candidate) <= 0.001f) {
                targetMidi = candidate;
                break;
            }
        }
    } else {
        targetMidi = direction > 0 ? std::floor(currentMidi) + 1.0f : std::ceil(currentMidi) - 1.0f;
    }
    return targetMidi;
}

} // namespace OpenTune::NotePitchStep
