<div align="center">

[中文](README.md) | English

## OpenTune – AI Pitch Correction Software
<img width="1672" height="941" alt="OpenTune main image" src="https://github.com/user-attachments/assets/822c7d23-9e12-4f26-afd7-5ae1587d46c7" />

Preserving formants, pitch shifting without distortion

OpenTune is an open-source pitch correction tool based on neural vocoders. Unlike traditional DSP algorithms that directly shift pitch, it uses the NSF-HiFiGAN vocoder to regenerate vocals while preserving the original formants, maintaining natural, solid sound quality even with extreme pitch adjustments.

</div>

<div align="center">

## ✨ Key Features

<img width="1672" height="941" alt="OpenTune features" src="https://github.com/user-attachments/assets/37c38b4a-040e-4ce2-96fc-053e46c35d05" />

**Per-note EQ processing: convenient, fine-grained editing that other DAW plugins can't deliver**

**Hybrid pitch shifting: By combining with DSP algorithms, it achieves more natural transposition within one octave — first-tier sound quality for small corrections, and industry-leading natural results for large shifts.**

Formants preserved: Changing pitch barely affects the timbre — a difference you can hear instantly

AI resynthesis: Deep learning-based vocoder, not traditional pitch shifting

Auto-Tune/Melodyne-like workflow: Hand-drawing, note, and anchor tools — everything you need to get into the flow fast

Built-in automatic key detection: Start correcting right away — accurate even without correction, and even more accurate after

Multi-scale correction: Chromatic, Major, Minor, Pentatonic, Dorian, Mixolydian, Harmonic Minor

Audio formats: WAV, FLAC, OGG, MP3 import

AI engine: FCPE pitch extraction + PC-NSF HifiGAN vocoder (ONNX Runtime inference)

Dual-format output: Standalone executable + VST3 plugin (with ARA2 extension support)

GPU-accelerated inference: Windows DirectML / macOS CoreML

Multi-language interface: Chinese / English / Japanese / Russian / Spanish

Open source and free: Permanently free, community-driven, continuously iterating

</div>

## 🎚 Multitrack Note Editing

Edit a lead and its harmonies together, in one note editor (Melodyne Studio–style).

- **Ghost tracks.** Click the eye button on a track card (standalone) or a row of the track list panel (VST3/ARA) to show that track's notes behind the edited track, in its colour (Preferences → "Show Pitch Curves of Other Tracks" adds their pitch curves). Click a ghost note to switch editing to its track.
- **Editable tracks.** Click the eye again: it cycles *hidden → shown (reference) → editable* (pencil badge), or use the track's right-click menu. Notes of editable tracks are selected together with the active track's notes: click, Ctrl/Cmd-click, Shift-click, marquee, Ctrl/Cmd+A. A vertical drag, Up/Down, Delete, AUTO/SNAP and the Retune/Vibrato knobs (they read "Mixed" when values differ) then apply to every selected note as **one undo step**. Double-click an editable note to make its track active; Esc clears the selection. Draw, time, split, resize, copy/paste and the other tools act on the active track only.
- **Harmony menu** (right-click in the note editor, or Edit → Harmony): shift by scale degree (Shift+Up/Down = one scale step), copy pitch from the reference track (unison, third, fifth, sixth or octave above/below; optional exact cents), align timing to the reference, quantize timing across tracks (grid or reference note starts). On a cross-track selection each tool acts on the selected notes of every selected track as one undo step; the reference is any shown track outside the selection.
- **Where it works.** Standalone: everything. VST3 with ARA2: ghost tracks and pins (saved with the host project), cross-track editing with document-wide undo, pitch harmony tools; timing tools (align/quantize) are not available because ARA plays an untimed copy. VST3 Capture mode: the other segments of the same capture are shown (click to activate) but are never cross-selected.
- **Automation.** The local Control API and MCP tools expose `track.set` `showInEditor`/`editableInEditor`, `content.editNotesMulti` (atomic multi-content note edit) and `harmony.*` (see [Integrations/opentune-mcp](Integrations/opentune-mcp/README.md)).
- **Known limitations.** Notes have no stable IDs: if a selected track is changed elsewhere (undo, another window, the Control API), its notes leave the selection. The `harmony.shiftScaleDegree` / `copyPitchFromReference` / `alignTimingToReference` API methods act on one content per call (`harmony.quantizeTiming` takes several). While dragging across tracks the preview shows notes; curves are rebuilt on release.

## 🧠 Project Philosophy
AI exists to help people, with a human-centered approach to provide a better creative experience.

In today's music production where AI is deeply involved, mixing and audio editing are still often limited by recording quality, consuming significant time. OpenTune aims to use open technology to enable every creator to process vocals more freely, focusing energy back on the music itself.


## 📥 Download and Usage
Please visit the [Releases](https://github.com/YuFeng926/OpenTune/releases) page to download the latest installation package.

For detailed per-platform installation steps (Windows ZIP, macOS DMG install script and Gatekeeper handling, VST3 install location) and the runtime file structure, see [INSTALL.en.md](INSTALL.en.md).

To control local OpenTune from OpenCode, Claude Code, or Codex CLI, see the [MCP setup guide (Chinese)](Integrations/opentune-mcp/README.md).


## 🔨 Build Instructions
For system requirements, third-party dependency preparation, build commands, build artifacts, and troubleshooting, see [BUILDING.en.md](BUILDING.en.md).


## 🙏 Acknowledgments

- **[OpenVPI Team / Diffsinger Community Vocoder](https://github.com/openvpi/vocoders)** — High-quality vocoder implementation, a core component of this project.
- **[yxlllc / RMVPE](https://github.com/yxlllc/RMVPE)** — RMVPE weights, significantly improving pitch extraction accuracy and robustness.
- **[吃土大佬 (CNChTu) / FCPE](https://github.com/CNChTu/FCPE)** — FCPE pitch model, the F0 extraction engine in the current version.
- **[JUCE Framework](https://github.com/juce-framework/JUCE)** — Cross-platform audio framework.
- **[avaneev / r8brain-free-src](https://github.com/avaneev/r8brain-free-src)** — Efficient resampling algorithm.
- **[Celemony / ARA SDK](https://github.com/Celemony/ARA_SDK)** — ARA2 extension support.

All projects follow their own open-source license agreements. Thanks to the open and sharing spirit of these project authors and teams.


## ☕ Support This Project

This project is primarily developed by 风语 @ DAYA STUDIO. We are currently dedicated to exploring the limits of acoustic synthesis models and building cutting-edge audio editing tools.
If OpenTune has helped your work, feel free to buy us a coffee!

<p align="center">
  <img src="assets/wechat-pay.png" alt="WeChat Pay" width="200" />
  <img src="assets/alipay.png" alt="Alipay" width="200" />
</p>

> Donations are voluntary support. They do not purchase feature priority and do not affect the handling order of issues.


## License
AGPL V3.0
