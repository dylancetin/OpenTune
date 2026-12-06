<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->

# Changes in this fork (multitrack note editing)

This is a modified version of OpenTune. As required by the GNU Affero General Public License v3,
section 5(a), this file states that the work was modified and summarises the changes, relative to
upstream commit `ee7cf16a`. The modified files carry their original license (AGPL-3.0-or-later);
third-party notices are in `NOTICE.txt` / `NOTICE.zh-CN.txt`. Modified in December 2026.

## Multitrack note editing (Melodyne Studio–style)

- **Ghost tracks.** Placement roles (Active / Editable / Reference) and track identities in the piano
  roll; other tracks' notes, and optionally their pitch curves (new preference, off by default), are
  drawn behind the edited track in their track colour. A click on a ghost note activates its track.
  - Standalone: per-track "show in note editor" / "editable" flags, saved as optional attributes of
    the project's Track node (no format version change; older projects read them as off), an eye
    button on the track card (click cycles hidden → shown → editable) and track menu items, and a
    warning on track cards that share audio with the active track.
  - VST3 / ARA2: a track list side panel with per-track pins (reference / editable / hidden), saved in
    an optional editor view-state chunk of the processor state; hidden region sequences; Capture mode
    shows the other segments of the same capture (never cross-editable).
- **Cross-track selection and editing.** Click, Ctrl/Cmd-click, Shift-click, marquee and Select All
  select notes on the active and every Editable track; vertical drag, Up/Down, Delete, AUTO/SNAP and
  the parameter knobs (with a "Mixed" readout) apply to the whole selection as one undo step.
  Single-content tools narrow the selection to the active track first.
- **Product layer.** `ContentEditCommands::commitMultiContentUndoable()` (atomic commit of several
  contents, one undo entry), edit batches, ARA document-scoped undo routing,
  `Utils/MultiContentNoteEdit` (multi-content note operations planned with the existing
  single-content planners) and an atomic multi-content TimeGrid commit
  (`commitTimeGridEditsUndoable()`).
- **Harmony tools.** `Utils/HarmonyTools`: shift by scale degree (algorithm adapted from Sonaria,
  see the notices), copy pitch from a reference track, align timing to a reference, quantize timing
  across tracks — one product implementation (`HarmonyCommands`) shared by the piano roll's Harmony
  menu, Edit → Harmony, the Shift+Up/Down shortcuts and the Control API; on a cross-track selection
  every tool acts on the selected notes of every selected track as one undo step.
- **Control API / MCP.** `track.set` `showInEditor` / `editableInEditor` (also reported by
  `project.get`), `content.editNotesMulti`, `harmony.shiftScaleDegree`, `harmony.copyPitchFromReference`,
  `harmony.alignTimingToReference`, `harmony.quantizeTiming` (capability `harmony.v1`) and matching
  MCP tools; a fix for undo ids of single-digit history entries.
- **Localisation.** Every new string in Chinese, English, Japanese, Russian and Spanish.

## Build, CI and platforms

- Linux port: GCC 13 / LP64 compile fixes, ONNX Runtime 1.24.4 CPU branch, `$ORIGIN` RUNPATH, Linux
  bundle copies, podman toolchain scripts (`scripts/linux/`), headless test runs under Xvfb; lifecycle
  tests run their scenarios in child processes.
- CI: the release workflow is replaced by a single unsigned macOS build
  (`.github/workflows/macos-build.yml`, `.github/macos/INSTALL-macOS.txt`).
- Tests: headless unit, processor-level and piano-roll tests for all of the above.

## Not changed

The audio engine, pitch analysis, vocoder, rendering and the single-track editing workflow behave as
upstream when no other track is shown in the note editor.
