// SPDX-License-Identifier: AGPL-3.0-or-later
#include "HarmonyPlans.h"

#include "../PitchUtils.h"

#include <algorithm>
#include <cmath>

namespace OpenTune::HarmonyTools {

namespace {

std::vector<std::size_t> uniqueIndices(std::vector<std::size_t> indices)
{
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    return indices;
}

} // namespace

NotePitchShiftPlan planScaleDegreeShift(const std::vector<Note>& notes,
                                        const std::vector<std::size_t>& selectedNoteIndices,
                                        ScaleStepShift shift,
                                        const ScaleSnapConfig& scale,
                                        float tuningHz)
{
    NotePitchShiftPlan plan;
    const auto mask = pitchClassMaskFor(scale);
    for (const auto index : uniqueIndices(selectedNoteIndices)) {
        if (index >= notes.size()) {
            plan.skipped.push_back({index, HarmonySkipReason::InvalidIndex});
            continue;
        }
        const auto midi = effectiveMidiOf(notes[index], tuningHz);
        const auto result = midi ? shiftMidiByScaleSteps(*midi, shift, mask) : ScaleDegreeShiftResult{};
        if (!result.valid) {
            plan.skipped.push_back({index, HarmonySkipReason::NoPitch});
            continue;
        }
        NotePitchShift entry;
        entry.noteIndex = index;
        entry.deltaCents = result.deltaCents();
        entry.outOfScale = result.outOfScale;
        plan.shifts.push_back(entry);
    }
    return plan;
}

NotePitchShiftPlan planCopyPitchFromReference(const std::vector<Note>& notes,
                                              const std::vector<std::size_t>& selectedNoteIndices,
                                              const ContentTimelineMapping& ownMapping,
                                              const std::vector<TimelineNote>& references,
                                              const ScaleSnapConfig& scale,
                                              float tuningHz,
                                              const CopyPitchOptions& options)
{
    NotePitchShiftPlan plan;
    const auto mask = pitchClassMaskFor(scale);
    for (const auto index : uniqueIndices(selectedNoteIndices)) {
        if (index >= notes.size()) {
            plan.skipped.push_back({index, HarmonySkipReason::InvalidIndex});
            continue;
        }
        const auto ownMidi = effectiveMidiOf(notes[index], tuningHz);
        if (!ownMidi) {
            plan.skipped.push_back({index, HarmonySkipReason::NoPitch});
            continue;
        }
        const int match = bestReference(noteTimelineSpan(notes[index], ownMapping), references,
                                        /*voicedOnly=*/true);
        if (match < 0) {
            plan.skipped.push_back({index, HarmonySkipReason::NoOverlappingReference});
            continue;
        }
        const auto& reference = references[static_cast<std::size_t>(match)];
        const double referenceMidi =
            static_cast<double>(PitchUtils::freqToMidi(reference.effectivePitchHz, tuningHz));
        const auto shifted = shiftMidiByScaleSteps(referenceMidi, options.shift, mask);
        if (!shifted.valid) {
            plan.skipped.push_back({index, HarmonySkipReason::NoOverlappingReference});
            continue;
        }
        const double targetMidi = referenceMidi + static_cast<double>(shifted.semitones);

        NotePitchShift entry;
        entry.noteIndex = index;
        entry.outOfScale = shifted.outOfScale;
        entry.referenceIndex = static_cast<std::size_t>(match);
        if (options.matchReferenceCents) {
            entry.deltaCents = 100.0 * (targetMidi - *ownMidi);
        } else {
            const long semitones = std::lround(targetMidi) - std::lround(*ownMidi);
            entry.deltaCents = 100.0 * static_cast<double>(semitones);
        }
        plan.shifts.push_back(entry);
    }
    return plan;
}

} // namespace OpenTune::HarmonyTools
