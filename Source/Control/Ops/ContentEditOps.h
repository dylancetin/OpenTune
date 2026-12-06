// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "OpsRegistry.h"

namespace OpenTune {

/**
 * The note edits and the pitch shift of capability edit.v1, on the message thread:
 * - content.editNotes: ops setTargetPitch, shiftCents, snapToScale and
 *   setParams on notes selected by index (at expectedRevision), by a content-clock range or all of them. snapToScale
 *   takes optional retuneSpeed/vibratoDepth/vibratoRateHz: explicit values take effect, absent members use the
 *   protocol defaults, the same knobs the UI submits. Each op
 *   that changes a note is committed as one gesture of the piano roll: the notes it changed, the correction
 *   segments rebuilt over their frame range by ContentEditCommands::planNoteCorrectionInRanges(), committed as one native
 *   piano-roll undo action with the UI's description (LOC_RAW keys "Move note", "Pitch snap", "Edit note",
 *   "Drift correction", in the language of the window). The action's description is the first changed op's. dryRun
 *   predicts the same changes and side effects and commits nothing.
 * - content.editNotesMulti: content.editNotes over 1 to 12 contents in one call ({edits: [{contentId,
 *   expectedRevision, expectedKeyRevision?, ops}], dryRun?}). Every content is resolved, gated and checked against its
 *   tokens, then planned with the same planner as content.editNotes, before anything changes; a content named twice is
 *   refused (a content shared by two tracks has one contentId). The edits are committed by the product command
 *   ContentEditCommands::commitMultiContentUndoable(): all or nothing, ONE undo entry (undo.undoId) whose inner
 *   actions are one PianoRollEditAction per changed content. dryRun predicts every content's changes.
 * - content.setPitchShift: ContentEditCommands::commitPitchShiftEdit()
 *   commits the pitch shift and pushes its native PitchShiftEditAction; the returned pointer identifies the
 *   history entry OpenTune gave it. The
 *   key is not transposed (warning KEY_NOT_TRANSPOSED); the content revision stays fixed while the pitchShift
 *   revision token changes. The current shift, or one
 *   OpenTune refuses as equal (the same total cents), is a no-op.
 *
 * Both check, in order: the handle, the busy state, the readiness gate, the expected
 * tokens (editNotes), then their own validation. The shared content owner handles the completed-edit notification.
 */
void registerContentEditOps(ControlMethodTable& table);

} // namespace OpenTune
