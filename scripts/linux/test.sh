#!/bin/bash
# Run ctest for a checkout built with `build.sh <source-dir> --tests`, inside the
# container under xvfb-run (some tests paint JUCE components headlessly). Xvfb runs
# with -noreset and pre-interned WM atoms (xvfb-intern-atoms.py), since there is no WM.
#   test.sh <source-dir> [ctest args...]     e.g. test.sh . -R PianoRoll -V
set -euo pipefail
SCRIPTS="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
# Shared state (deps/, ccache/, build.lock, home/): OPENTUNE_LINUX_HOME, else the script dir,
# unless the scripts live inside an OpenTune checkout (scripts/linux/), then ~/.cache/opentune-linux.
if [ -n "${OPENTUNE_LINUX_HOME:-}" ]; then TOOL="${OPENTUNE_LINUX_HOME}"
elif [ -f "${SCRIPTS}/../../CMakeLists.txt" ]; then TOOL="${XDG_CACHE_HOME:-${HOME}/.cache}/opentune-linux"
else TOOL="${SCRIPTS}"; fi
mkdir -p "${TOOL}"; TOOL="$(cd "${TOOL}" && pwd)"
IMAGE="${OPENTUNE_IMAGE:-localhost/opentune-linux-build:latest}"
[ $# -ge 1 ] || { sed -n '2,5p' "$0"; exit 2; }
SRC="$(cd "$1" && pwd)"; shift
BUILD="${OPENTUNE_BUILD_DIR:-${SRC}/build-linux}"
case "${BUILD}" in /*) ;; *) BUILD="${SRC}/${BUILD}" ;; esac
[ -f "${BUILD}/CTestTestfile.cmake" ] || { echo "no test build in ${BUILD}; run build.sh ${SRC} --tests first" >&2; exit 2; }
MOUNTS=(-v "${SRC}:${SRC}" -v "${TOOL}:${TOOL}")
[ "${SCRIPTS}" = "${TOOL}" ] || MOUNTS+=(-v "${SCRIPTS}:${SCRIPTS}:ro")
case "${BUILD}" in "${SRC}"/*) ;; *) mkdir -p "${BUILD}"; MOUNTS+=(-v "${BUILD}:${BUILD}") ;; esac
if [ -f "${SRC}/.git" ]; then
    common="$(git -C "${SRC}" rev-parse --git-common-dir 2>/dev/null || true)"
    [ -n "${common}" ] && common="$(cd "${SRC}" && cd "${common}" && pwd)" && MOUNTS+=(-v "${common}:${common}:ro")
fi
mkdir -p "${TOOL}/home"
# Same lock as build.sh: keeps CPU/RAM use to one heavy job on this box.
exec 9>"${TOOL}/build.lock"
flock 9
ARGS=("$@")
[ ${#ARGS[@]} -gt 0 ] || ARGS=(--output-on-failure -j4)
podman run --rm --init --userns=keep-id --security-opt label=disable \
    "${MOUNTS[@]}" -w "${BUILD}" -e HOME="${TOOL}/home" \
    "${IMAGE}" xvfb-run -a -s "-screen 0 1920x1080x24 -noreset" \
    bash -c 'python3 -I "$0" && exec ctest --test-dir "$1" "${@:2}"' \
    "${SCRIPTS}/xvfb-intern-atoms.py" "${BUILD}" "${ARGS[@]}"
