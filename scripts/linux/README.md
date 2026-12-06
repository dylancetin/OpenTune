# Linux build (podman container)

Builds OpenTune Standalone, the VST3 and the tests for Linux x86_64 inside an Ubuntu 24.04
container. The host needs only podman (rootless is fine), git, curl and python3.

    podman build -t localhost/opentune-linux-build:latest -f scripts/linux/Containerfile scripts/linux
    scripts/linux/fetch-deps.sh .           # once: JUCE 8.0.12 (patched), ARA SDK 2.3.0, SoundTouch,
                                            # ONNX Runtime 1.24.4 linux-x64 (CPU), FCPE + HiFiGAN models
    scripts/linux/build.sh . [--tests] [--target <name>]... [-k] [-DVAR=VALUE]...
    scripts/linux/test.sh  . [ctest args]   # ctest under xvfb-run
    scripts/linux/package.sh . OpenTune-linux-x86_64.tar.gz
    scripts/linux/run.sh   . [cmd...]       # shell in the container
    scripts/linux/smoke/run-smoke.sh .      # headless Control API smoke test (needs a
                                            # -DOPENTUNE_ENABLE_CONTROL_API=ON build in build-linux-ctl)

- Shared state (deps/, ccache/, build.lock) lives in `$OPENTUNE_LINUX_HOME`
  (default `~/.cache/opentune-linux`), so several checkouts/worktrees share one download and one ccache.
  Builds and test runs are serialised with `flock` on `build.lock`.
- Output goes to `build-linux/` (`OPENTUNE_BUILD_DIR` overrides; gitignored via `build-*/`).
  Default build type RelWithDebInfo with `-O2 -g1` (no LTO); `OPENTUNE_JOBS` (default 8).
- JUCE, ARA and ONNX Runtime are passed as CMake cache paths (`OPENTUNE_JUCE_DIR`, `ARA_SDK_PATH`,
  `ONNXRUNTIME_ROOT`); SoundTouch and the models are symlinked into gitignored paths of the checkout.
- ONNX Runtime comes from the official `Microsoft.ML.OnnxRuntime` NuGet package (linux-x64 natives),
  the same package the Windows CI uses. `libonnxruntime.so.1` is copied next to the binary
  (RUNPATH `$ORIGIN`); models go to `models/` next to the binary (VST3: `Contents/Resources/models`).
- Xvfb has no window manager, so `test.sh` starts it with `-noreset` and pre-interns the WM atoms JUCE
  needs (`xvfb-intern-atoms.py`); without that, JUCE windows abort with BadAtom.
- The package needs glibc >= 2.38 and GCC >= 13 libstdc++ (Ubuntu 24.04+, Debian 13+, Fedora 39+).
