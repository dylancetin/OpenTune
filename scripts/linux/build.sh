#!/bin/bash
# Build any OpenTune checkout/worktree for Linux inside the shared podman image.
#   build.sh <source-dir> [--tests] [--target <name>]... [-k|--keep-going] [--reconfigure] [--clean] [-DVAR=VALUE]...
# -D arguments are passed to CMake configure (and force a reconfigure; cached values stick).
# Env: OPENTUNE_BUILD_DIR (default <source-dir>/build-linux), OPENTUNE_JOBS (default 8), OPENTUNE_BUILD_TYPE (default RelWithDebInfo),
#      OPENTUNE_IMAGE (default localhost/opentune-linux-build:latest)
set -euo pipefail
SCRIPTS="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
# Shared state (deps/, ccache/, build.lock, home/): OPENTUNE_LINUX_HOME, else the script dir,
# unless the scripts live inside an OpenTune checkout (scripts/linux/), then ~/.cache/opentune-linux.
if [ -n "${OPENTUNE_LINUX_HOME:-}" ]; then TOOL="${OPENTUNE_LINUX_HOME}"
elif [ -f "${SCRIPTS}/../../CMakeLists.txt" ]; then TOOL="${XDG_CACHE_HOME:-${HOME}/.cache}/opentune-linux"
else TOOL="${SCRIPTS}"; fi
mkdir -p "${TOOL}"; TOOL="$(cd "${TOOL}" && pwd)"
IMAGE="${OPENTUNE_IMAGE:-localhost/opentune-linux-build:latest}"
JOBS="${OPENTUNE_JOBS:-8}"
BUILD_TYPE="${OPENTUNE_BUILD_TYPE:-RelWithDebInfo}"
DEPS="${TOOL}/deps"
ORT_VER="1.24.4"

[ $# -ge 1 ] || { sed -n '2,6p' "$0"; exit 2; }
SRC="$(cd "$1" && pwd)"; shift
TESTS=OFF; TARGETS=(); RECONF=0; CLEAN=0; KEEP=""; CMAKE_ARGS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --tests) TESTS=ON ;;
        --target) TARGETS+=("$2"); shift ;;
        --reconfigure) RECONF=1 ;;
        --clean) CLEAN=1 ;;
        --keep-going|-k) KEEP="-k 0" ;;
        -D*) CMAKE_ARGS+=("$1"); RECONF=1 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done
[ -f "${SRC}/CMakeLists.txt" ] && [ -d "${SRC}/Source" ] || { echo "${SRC} is not an OpenTune checkout" >&2; exit 2; }
grep -q 'OPENTUNE_LINUX' "${SRC}/CMakeLists.txt" || {
    echo "${SRC} lacks the Linux CMake port; merge it first: git merge mt/linux-port" >&2; exit 2; }
[ -f "${DEPS}/juce-root/.patched" ] || { echo "shared deps missing; run ${SCRIPTS}/fetch-deps.sh <source-dir>" >&2; exit 2; }

# Wire in deps that CMake only looks for inside the source tree. All of these
# paths are gitignored (ThirdParty/, models/*, pc_nsf_hifigan_44.1k_ONNX/), so the
# git tree stays clean. Existing real files/dirs are left alone.
link() { [ -e "$2" ] || [ -L "$2" ] || ln -s "$1" "$2"; }
mkdir -p "${SRC}/ThirdParty" "${SRC}/models" "${SRC}/pc_nsf_hifigan_44.1k_ONNX"
link "${DEPS}/soundtouch-2.3.2" "${SRC}/ThirdParty/soundtouch-2.3.2"
link "${DEPS}/models-root/models/fcpe.onnx" "${SRC}/models/fcpe.onnx"
# Tests that run from the source dir resolve models via <source>/models (as on a dev box
# where the models are installed next to the sources), so also provide hifigan.onnx there.
link "${DEPS}/models-root/pc_nsf_hifigan_44.1k_ONNX/pc_nsf_hifigan_44.1k_hop512_128bin_2025.02.onnx" "${SRC}/models/hifigan.onnx"
link "${DEPS}/models-root/pc_nsf_hifigan_44.1k_ONNX/pc_nsf_hifigan_44.1k_hop512_128bin_2025.02.onnx" \
     "${SRC}/pc_nsf_hifigan_44.1k_ONNX/pc_nsf_hifigan_44.1k_hop512_128bin_2025.02.onnx"

BUILD="${OPENTUNE_BUILD_DIR:-${SRC}/build-linux}"
case "${BUILD}" in /*) ;; *) BUILD="${SRC}/${BUILD}" ;; esac
[ "${CLEAN}" = 1 ] && rm -rf "${BUILD}"
mkdir -p "${BUILD}" "${TOOL}/ccache" "${TOOL}/home"

# Worktrees keep their git metadata in the main repo's .git; mount it read-only.
MOUNTS=(-v "${SRC}:${SRC}" -v "${TOOL}:${TOOL}")
[ "${SCRIPTS}" = "${TOOL}" ] || MOUNTS+=(-v "${SCRIPTS}:${SCRIPTS}:ro")
case "${BUILD}" in "${SRC}"/*) ;; *) mkdir -p "${BUILD}"; MOUNTS+=(-v "${BUILD}:${BUILD}") ;; esac
if [ -f "${SRC}/.git" ]; then
    common="$(git -C "${SRC}" rev-parse --git-common-dir 2>/dev/null || true)"
    [ -n "${common}" ] && common="$(cd "${SRC}" && cd "${common}" && pwd)" && MOUNTS+=(-v "${common}:${common}:ro")
fi

INNER=$(cat <<'INNER_EOF'
set -euo pipefail
cd "$BUILD"
need=0
[ -f build.ninja ] && [ -f CMakeCache.txt ] || need=1
[ "$RECONF" = 1 ] && need=1
grep -q "^OPENTUNE_BUILD_TESTS:BOOL=$TESTS" CMakeCache.txt 2>/dev/null || { [ "$TESTS" = ON ] && need=1; }
if [ "$need" = 1 ]; then
    # --tests is sticky: only set the option when asked or on first configure.
    TESTS_ARG=""
    { [ "$TESTS" = ON ] || [ ! -f CMakeCache.txt ]; } && TESTS_ARG="-DOPENTUNE_BUILD_TESTS=$TESTS"
    cmake -S "$SRC" -B "$BUILD" -G Ninja \
        -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
        -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O2 -g1 -DNDEBUG" \
        -DCMAKE_C_FLAGS_RELWITHDEBINFO="-O2 -g1 -DNDEBUG" \
        -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
        -DOPENTUNE_JUCE_DIR="$DEPS/juce-root/JUCE-master" \
        -DARA_SDK_PATH="$DEPS/ARA_SDK-releases-2.3.0" \
        -DONNXRUNTIME_ROOT="$DEPS/onnxruntime-linux-x64-$ORT_VER" \
        $TESTS_ARG $CMAKE_ARGS
fi
ccache -M 20G >/dev/null
if [ -n "$TARGETS" ]; then
    # shellcheck disable=SC2086
    cmake --build "$BUILD" -j "$JOBS" --target $TARGETS -- $KEEP
else
    cmake --build "$BUILD" -j "$JOBS" -- $KEEP
fi
ccache -s | grep -iE "hits|misses" | head -3 || true
INNER_EOF
)

echo "[build.sh] waiting for ${TOOL}/build.lock ..." >&2
exec 9>"${TOOL}/build.lock"
flock 9
echo "[build.sh] building ${SRC} (tests=${TESTS}, targets=${TARGETS[*]:-all}, -j${JOBS})" >&2
podman run --rm --init --userns=keep-id --security-opt label=disable \
    "${MOUNTS[@]}" -w "${SRC}" \
    -e HOME="${TOOL}/home" -e CCACHE_DIR="${TOOL}/ccache" -e CCACHE_BASEDIR="${SRC}" \
    -e SRC="${SRC}" -e BUILD="${BUILD}" -e DEPS="${DEPS}" -e ORT_VER="${ORT_VER}" \
    -e TESTS="${TESTS}" -e RECONF="${RECONF}" -e JOBS="${JOBS}" -e BUILD_TYPE="${BUILD_TYPE}" \
    -e TARGETS="${TARGETS[*]:-}" -e CMAKE_ARGS="${CMAKE_ARGS[*]:-}" -e KEEP="${KEEP}" \
    "${IMAGE}" bash -c "${INNER}"
