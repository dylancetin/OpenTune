// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Note-level harmony plans (pitch) and the per-domain availability of every harmony tool.
//
// The pitch plans return per-note shifts in cents. Commit each as a ContentNoteValueEdit with
//   kind = ContentNoteValueEdit::Kind::ShiftCents, position = shift.noteIndex,
//   deltaCents = shift.deltaCents
// through ContentEditCommands::planNoteValueEdit + the usual note-correction commit (one key) or
// the multi-content command (several keys). A ShiftCents edit adds deltaCents / 100 to
// Note::pitchOffset, so the note's effective pitch (Note::getAdjustedPitch) moves and its base
// pitch, in-note F0 movement and parameters are kept.
//
// Workflow outline: scale-degree shift = ScaleDegreeShift.h on each selected note; copy pitch =
// reference match (ReferenceNoteMatch.h) + scale-degree shift of the reference's pitch.
#pragma once

#include "../../Content/ContentKey.h"
#include "ReferenceNoteMatch.h"
#include "ScaleDegreeShift.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace OpenTune::HarmonyTools {

// ---------------------------------------------------------------------------------------------
// Availability
// ---------------------------------------------------------------------------------------------

enum class HarmonyTool : std::uint8_t
{
    ShiftByScaleDegree,
    CopyPitchFromReference,
    AlignTimingToReference,
    QuantizeTimingAcrossContents
};

/** Timing tools edit the content's TimeGrid. */
constexpr bool isTimingHarmonyTool(HarmonyTool tool) noexcept
{
    return tool == HarmonyTool::AlignTimingToReference
        || tool == HarmonyTool::QuantizeTimingAcrossContents;
}

/**
 * Whether a tool may edit a content of this domain. Pitch tools work in every domain (they are
 * note value edits). Timing tools need a non-identity TimeGrid, which only the standalone app
 * (StandaloneClip) and Capture mode (RegularVST3Capture) can render; ARA accepts only an identity
 * TimeGrid, so ARAAudioModification contents are excluded.
 */
constexpr bool isHarmonyToolAvailable(HarmonyTool tool, DomainKind domain) noexcept
{
    if (!isTimingHarmonyTool(tool))
        return true;
    return domain == DomainKind::StandaloneClip || domain == DomainKind::RegularVST3Capture;
}

// ---------------------------------------------------------------------------------------------
// Pitch plans
// ---------------------------------------------------------------------------------------------

/** One planned pitch change. */
struct NotePitchShift
{
    std::size_t noteIndex = 0;   // index into the content's notes (ContentNoteValueEdit::position)
    double deltaCents = 0.0;     // ShiftCents delta; whole semitones unless matchReferenceCents
    /** The pitch the shift was computed from (the note itself, or for copy-pitch the reference
        note) was not on a scale tone; the UI should flag the note. */
    bool outOfScale = false;
    /** Copy-pitch only: the matched entry of the `references` list. */
    std::optional<std::size_t> referenceIndex;
};

enum class HarmonySkipReason : std::uint8_t
{
    InvalidIndex,           // the note index is out of range
    NoPitch,                // the note has no pitch (pitch <= 0 Hz)
    NoOverlappingReference  // copy-pitch: no voiced reference note overlaps the note
};

struct SkippedNote
{
    std::size_t noteIndex = 0;
    HarmonySkipReason reason = HarmonySkipReason::InvalidIndex;
};

/** Shifts in ascending note order (duplicate selected indices count once). A shift of 0 cents is
    listed too; planNoteValueEdit treats it as no change. */
struct NotePitchShiftPlan
{
    std::vector<NotePitchShift> shifts;
    std::vector<SkippedNote> skipped;
};

/**
 * Shift selected notes by scale steps/octaves (C major: E + 2 steps -> G). Each note moves by
 * whole semitones from its effective pitch (see ScaleDegreeShift.h).
 *
 * @param tuningHz  tuning reference A4 in Hz (TuningConfig::currentTuningHz(), read once).
 */
NotePitchShiftPlan planScaleDegreeShift(const std::vector<Note>& notes,
                                        const std::vector<std::size_t>& selectedNoteIndices,
                                        ScaleStepShift shift,
                                        const ScaleSnapConfig& scale,
                                        float tuningHz);

struct CopyPitchOptions
{
    /** The interval above/below the reference: {0, 0} = unison (double), {2, 0} = a third up,
        {-2, 0} = a third down, {0, 1} = an octave up. See scaleStepShiftForInterval. */
    ScaleStepShift shift;
    /**
     * false (default): the note moves by whole semitones onto the target's semitone and keeps
     * its own cents offset and intonation (delta = round(target) - round(own)).
     * true: the note's effective pitch lands exactly on the target, cents included
     * (delta = target - own); use for tight doubles.
     */
    bool matchReferenceCents = false;
};

/**
 * "Make this a third above the lead": for each selected note of the edited content, find the
 * voiced reference note it overlaps most on the timeline (bestReference over `references`, the
 * collectTimelineNotes of the reference placements; several contents may be mixed), shift that
 * reference's effective pitch by options.shift scale steps, and plan the ShiftCents that puts
 * the selected note there.
 *
 * @param ownMapping  the edited content's time chain (makeContentTimelineMapping(snapshot,
 *                    placement.projection)), used to place the selected notes on the timeline.
 */
NotePitchShiftPlan planCopyPitchFromReference(const std::vector<Note>& notes,
                                              const std::vector<std::size_t>& selectedNoteIndices,
                                              const ContentTimelineMapping& ownMapping,
                                              const std::vector<TimelineNote>& references,
                                              const ScaleSnapConfig& scale,
                                              float tuningHz,
                                              const CopyPitchOptions& options = {});

} // namespace OpenTune::HarmonyTools
