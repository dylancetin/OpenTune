// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "OpsRegistry.h"

namespace OpenTune {

/**
 * The harmony tools of capability harmony.v1, on the message thread. Each method is a protocol adapter over
 * the one product implementation, Utils/HarmonyTools/HarmonyCommands (the piano roll's Harmony menu calls the
 * same functions), and each commit is one undo step whose history entry id is the result's undo.undoId:
 *
 * - harmony.shiftScaleDegree: shift the selected notes (select; all notes without it) by scale steps of the key
 *   (interval: 2 = a second ... 8 = an octave, negative = down; or scaleSteps + octaves). key is an explicit
 *   {root, scale} or "clipKey" (the default: the content's own key, as Pitch snap uses it). Notes whose pitch was
 *   not a scale tone are listed in harmony.outOfScale and warned (OUT_OF_SCALE).
 * - harmony.copyPitchFromReference: each selected note takes the pitch of the reference note it overlaps most on
 *   the timeline, moved by interval (default unison = double), in whole semitones or exactly (matchExactCents).
 *   References are the clips of referenceTrackIds, or by default of every visible track shown in the note editor
 *   (track.set showInEditor) except the target's own track, the ghost tracks the piano roll draws. Notes without an
 *   overlapping reference are listed in harmony.skipped and warned (NOTES_SKIPPED).
 * - harmony.alignTimingToReference: moves the selected note starts (and with alignEnds their ends) strength x toward
 *   the best-overlap reference note, as one time-grid edit (content's grid; it does not need to be seeded).
 * - harmony.quantizeTiming: quantizes the selected note starts of every target (1 to 16 contents) to the project grid
 *   (division sixteenth/bar/second; default the snap setting, sixteenth when snap is off) or to the reference note
 *   starts (to: "referenceStarts"), one time-grid edit per content, all or nothing, ONE undo step.
 *
 * A content is addressed with contentId (and expectedRevision for the pitch tools, expectedGridRevision for the
 * timing tools); placementId picks one of its placements on the timeline (default: its first live placement).
 * Note indexes count in start-time order, as content.getNotes. dryRun predicts the same plan and commits nothing.
 */
void registerHarmonyOps(ControlMethodTable& table);

} // namespace OpenTune
