// SPDX-License-Identifier: AGPL-3.0-or-later
import { z, obj, opaque, revision, sec, bool, track, tuneKey, contentRange, unique, tool } from './common.js';

const select = z.union([
  obj({ indices: z.array(z.number().int().min(0).max(9e15)).min(1).max(1000).refine(unique, 'Indices must be unique.') }),
  obj({ range: contentRange }), obj({ all: z.literal(true) }),
]).optional().describe('Notes to edit (indices in content.getNotes order, a content range, or all). Default: all notes.');
const interval = z.number().int().min(-15).max(15)
  .describe('Musical interval: 1 unison, 2 second, 3 third, 5 fifth, 6 sixth, 8 octave; negative = down.');
const steps = {
  interval: interval.optional(),
  scaleSteps: z.number().int().min(-21).max(21).optional().describe('Scale steps (instead of interval).'),
  octaves: z.number().int().min(-4).max(4).optional().describe('Whole octaves (with scaleSteps).'),
};
const noBoth = (v: { interval?: number; scaleSteps?: number; octaves?: number }) =>
  v.interval === undefined || (v.scaleSteps === undefined && v.octaves === undefined);
const referenceTrackIds = z.array(track).min(1).max(32).refine(unique, 'Track ids must be unique.').optional()
  .describe('Reference tracks. Default: every visible track shown in the note editor (track_set showInEditor) except the target\'s own track.');
const strength = z.number().min(0).max(1).optional().describe('0..1, default 1.');
const timingTarget = {
  contentId: opaque, placementId: opaque.optional().describe('Which placement of the content (default: its first).'),
  expectedGridRevision: revision, select,
};

export const harmonyTools = [
  tool('harmony.shiftScaleDegree', 'harmony.v1', obj({
    contentId: opaque, expectedRevision: revision, expectedKeyRevision: revision.optional(), select, ...steps,
    key: tuneKey.optional().describe('Scale to walk; default clipKey (the content\'s own key, as Pitch snap).'), dryRun: bool,
  }).refine(noBoth, 'Give interval or scaleSteps/octaves, not both.')
    .refine(v => v.interval !== undefined || v.scaleSteps !== undefined || v.octaves !== undefined, 'interval (or scaleSteps/octaves) is required.'),
  'Shift notes by scale degrees of the key (a third up: interval 3), keeping cents and in-note movement; one undo step. Out-of-scale notes are reported in harmony.outOfScale. dryRun previews.'),
  tool('harmony.copyPitchFromReference', 'harmony.v1', obj({
    contentId: opaque, placementId: opaque.optional(), expectedRevision: revision, expectedKeyRevision: revision.optional(),
    select, ...steps, matchExactCents: bool, referenceTrackIds, key: tuneKey.optional(), dryRun: bool,
  }).refine(noBoth, 'Give interval or scaleSteps/octaves, not both.'),
  'Make a harmony: each note takes the pitch of the best-overlapping reference (lead) note, moved by interval scale degrees (default unison = double; matchExactCents copies cents too). Notes without a reference are skipped and listed in harmony.skipped. One undo step; dryRun previews.'),
  tool('harmony.alignTimingToReference', 'harmony.v1', obj({
    ...timingTarget, strength, alignEnds: bool, referenceTrackIds, dryRun: bool,
  }), 'Align note starts (and with alignEnds their ends) toward the best-overlapping reference notes as one time-grid edit (VocAlign-like). Standalone only; one undo step; dryRun previews.'),
  tool('harmony.quantizeTiming', 'harmony.v1', obj({
    targets: z.array(obj(timingTarget)).min(1).max(16),
    to: z.enum(['grid', 'referenceStarts']).optional().describe('Default grid.'),
    division: z.enum(['sixteenth', 'bar', 'second']).optional().describe('Grid division; default the project snap setting (sixteenth when off).'),
    referenceTrackIds, maxDistanceSec: sec.max(10).optional(), strength, dryRun: bool,
  }).refine(v => v.to === 'referenceStarts' ? v.division === undefined : v.referenceTrackIds === undefined,
    'division applies to grid, referenceTrackIds to referenceStarts.'),
  'Quantize note starts of several contents to the project grid or to the reference notes\' starts: one time-grid edit per content, all or nothing, ONE undo step. dryRun previews.'),
];
