#!/bin/bash
# Open a shell (or run a command) in the build container with <src> and the toolchain mounted.
#   run.sh <source-dir> [cmd...]
set -euo pipefail
SCRIPTS="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
# Shared state (deps/, ccache/, build.lock, home/): OPENTUNE_LINUX_HOME, else the script dir,
# unless the scripts live inside an OpenTune checkout (scripts/linux/), then ~/.cache/opentune-linux.
if [ -n "${OPENTUNE_LINUX_HOME:-}" ]; then TOOL="${OPENTUNE_LINUX_HOME}"
elif [ -f "${SCRIPTS}/../../CMakeLists.txt" ]; then TOOL="${XDG_CACHE_HOME:-${HOME}/.cache}/opentune-linux"
else TOOL="${SCRIPTS}"; fi
mkdir -p "${TOOL}"; TOOL="$(cd "${TOOL}" && pwd)"
IMAGE="${OPENTUNE_IMAGE:-localhost/opentune-linux-build:latest}"
SRC="$(cd "${1:?usage: run.sh <source-dir> [cmd...]}" && pwd)"; shift
MOUNTS=(-v "${SRC}:${SRC}" -v "${TOOL}:${TOOL}")
[ "${SCRIPTS}" = "${TOOL}" ] || MOUNTS+=(-v "${SCRIPTS}:${SCRIPTS}:ro")
if [ -f "${SRC}/.git" ]; then
    common="$(git -C "${SRC}" rev-parse --git-common-dir 2>/dev/null || true)"
    [ -n "${common}" ] && common="$(cd "${SRC}" && cd "${common}" && pwd)" && MOUNTS+=(-v "${common}:${common}:ro")
fi
mkdir -p "${TOOL}/home"
TTY=(); [ -t 0 ] && TTY=(-it)
[ $# -gt 0 ] || set -- bash
exec podman run --rm --init "${TTY[@]}" --userns=keep-id --security-opt label=disable \
    "${MOUNTS[@]}" -w "${SRC}" -e HOME="${TOOL}/home" "${IMAGE}" "$@"
