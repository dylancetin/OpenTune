#!/bin/bash
# Smoke-run a Control-API-enabled Standalone build headlessly (Xvfb) and drive it with
# otcp_smoke.py: import a generated WAV with note generation, wait for F0 analysis,
# shift +2 st (vocoder render), export a WAV, take a screenshot.
#   smoke/run-smoke.sh <source-dir> [OpenTune-binary] [out-dir]
# Build first:  OPENTUNE_BUILD_DIR=build-linux-ctl build.sh <src> -DOPENTUNE_ENABLE_CONTROL_API=ON --target OpenTuneStandalone_Standalone
set -euo pipefail
S="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
SRC="$(cd "${1:?usage: run-smoke.sh <source-dir> [binary] [out-dir]}" && pwd)"
APP="$(readlink -f "${2:-${SRC}/build-linux-ctl/OpenTuneStandalone_artefacts/RelWithDebInfo/Standalone/OpenTune}")"
OUT="${3:-${SRC}/build-linux-ctl/smoke}"; mkdir -p "${OUT}"; OUT="$(cd "${OUT}" && pwd)"
D="${OUT}/data-$(date +%s)"; mkdir -p "$D"
"$S/../run.sh" "$SRC" xvfb-run -a -s "-screen 0 1920x1080x24 -noreset" bash -c '
  S="$0"; APP="$1"; D="$2"; OUT="$3"
  python3 -I "$S/../xvfb-intern-atoms.py"
  OPENTUNE_DATA_DIR="$D" OPENTUNE_CONTROL_API=1 "$APP" > "$OUT/app.log" 2>&1 & pid=$!
  timeout 400 python3 -I "$S/otcp_smoke.py" "$D" "$OUT/smoke.wav" > "$OUT/otcp-result.json" 2> "$OUT/otcp-err.txt"; echo "client rc=$?"
  sleep 2; import -window root "$OUT/screenshot.png"
  if kill -0 $pid; then echo "app ALIVE after smoke"; kill $pid; wait $pid || true; else wait $pid; echo "app DIED rc=$?"; fi
' "$S" "$APP" "$D" "$OUT"
echo "results in ${OUT} (otcp-result.json, screenshot.png, smoke-shifted.wav)"
