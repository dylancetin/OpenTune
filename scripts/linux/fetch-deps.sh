#!/bin/bash
# Fetch the shared OpenTune Linux build dependencies once into deps/.
# Sources: the same upstream URLs/pins the project's CI scripts use
# (scripts/github_actions/fetch-macos-deps.sh, fetch-models.py) plus the
# official ONNX Runtime GitHub release tarball for linux-x64.
#   fetch-deps.sh <opentune-source-dir>   (used for the JUCE patch + model script)
set -euo pipefail
SCRIPTS="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
# Shared state (deps/, ccache/, build.lock, home/): OPENTUNE_LINUX_HOME, else the script dir,
# unless the scripts live inside an OpenTune checkout (scripts/linux/), then ~/.cache/opentune-linux.
if [ -n "${OPENTUNE_LINUX_HOME:-}" ]; then TOOL="${OPENTUNE_LINUX_HOME}"
elif [ -f "${SCRIPTS}/../../CMakeLists.txt" ]; then TOOL="${XDG_CACHE_HOME:-${HOME}/.cache}/opentune-linux"
else TOOL="${SCRIPTS}"; fi
mkdir -p "${TOOL}"; TOOL="$(cd "${TOOL}" && pwd)"
SRC="$(cd "${1:?usage: fetch-deps.sh <opentune-source-dir>}" && pwd)"
DEPS="${TOOL}/deps"
mkdir -p "${DEPS}"
# Do not swap deps under a running build.
exec 9>"${TOOL}/build.lock"; flock 9

JUCE_REF="8.0.12";   JUCE_COMMIT="29396c22c93392d6738e021b83196283d6e4d850"
ARA_REF="releases/2.3.0"; ARA_COMMIT="0005c532bb03eb210e7bb490329fc6d7ba1792c7"
ST_REF="2.3.2";      ST_COMMIT="29fba832a7920a04eab956b3990c50e13d8c93f9"
ORT_VER="1.24.4"

# --- JUCE (patched). patch-juce-ara.py resolves JUCE-master relative to its own
# location (<root>/scripts/github_actions/..), so stage it inside deps/juce-root.
JR="${DEPS}/juce-root"
if [ ! -f "${JR}/.patched" ]; then
    rm -rf "${JR}"; mkdir -p "${JR}/scripts/github_actions"
    git clone --depth 1 --branch "${JUCE_REF}" https://github.com/juce-framework/JUCE.git "${JR}/JUCE-master"
    [ "$(git -C "${JR}/JUCE-master" rev-parse HEAD)" = "${JUCE_COMMIT}" ] || { echo "JUCE pin mismatch" >&2; exit 1; }
    cp "${SRC}/scripts/github_actions/patch-juce-ara.py" "${SRC}/scripts/github_actions/juce-opentune.patch" "${JR}/scripts/github_actions/"
    python3 -I "${JR}/scripts/github_actions/patch-juce-ara.py"
    touch "${JR}/.patched"
fi

# --- ARA SDK
ARA="${DEPS}/ARA_SDK-releases-2.3.0"
if [ ! -f "${ARA}/.ok" ]; then
    rm -rf "${ARA}"
    git clone --depth 1 --branch "${ARA_REF}" https://github.com/Celemony/ARA_SDK.git "${ARA}"
    [ "$(git -C "${ARA}" rev-parse HEAD)" = "${ARA_COMMIT}" ] || { echo "ARA pin mismatch" >&2; exit 1; }
    git -C "${ARA}" submodule update --init --recursive
    touch "${ARA}/.ok"
fi

# --- SoundTouch
ST="${DEPS}/soundtouch-2.3.2"
if [ ! -f "${ST}/source/SoundTouch/SoundTouch.cpp" ]; then
    rm -rf "${ST}"
    git clone --depth 1 --branch "${ST_REF}" https://codeberg.org/soundtouch/soundtouch.git "${ST}"
    [ "$(git -C "${ST}" rev-parse HEAD)" = "${ST_COMMIT}" ] || { echo "SoundTouch pin mismatch" >&2; exit 1; }
fi

# --- ONNX Runtime (official Microsoft.ML.OnnxRuntime NuGet package, CPU; the same
# package scripts/github_actions/fetch-windows-deps.ps1 uses). It ships
# runtimes/linux-x64/native/libonnxruntime.so and build/native/include. (The
# github.com/microsoft/onnxruntime release URLs return 404 from this network.)
ORT="${DEPS}/onnxruntime-linux-x64-${ORT_VER}"
if [ ! -f "${ORT}/include/onnxruntime_cxx_api.h" ] || [ ! -f "${ORT}/lib/libonnxruntime.so.1" ] || [ ! -f "${ORT}/LICENSE" ]; then
    tmp="$(mktemp -d)"
    curl -fL --retry 5 -o "${tmp}/ort.nupkg" \
        "https://www.nuget.org/api/v2/package/Microsoft.ML.OnnxRuntime/${ORT_VER}"
    sha256sum "${tmp}/ort.nupkg" | tee "${DEPS}/microsoft.ml.onnxruntime.${ORT_VER}.nupkg.sha256"
    mkdir -p "${tmp}/x"
    python3 -I -c 'import sys,zipfile; z=zipfile.ZipFile(sys.argv[1]); [z.extract(n, sys.argv[2]) for n in z.namelist() if (n.startswith("build/native/include/") or n.startswith("runtimes/linux-x64/native/") or n in ("LICENSE", "LICENSE.txt", "ThirdPartyNotices.txt")) and ".." not in n]' "${tmp}/ort.nupkg" "${tmp}/x"
    rm -rf "${ORT}"; mkdir -p "${ORT}/include" "${ORT}/lib"
    cp "${tmp}"/x/build/native/include/*.h "${ORT}/include/"
    cp "${tmp}"/x/runtimes/linux-x64/native/* "${ORT}/lib/"
    for f in LICENSE LICENSE.txt; do [ -f "${tmp}/x/${f}" ] && cp "${tmp}/x/${f}" "${ORT}/LICENSE"; done
    [ -f "${tmp}/x/ThirdPartyNotices.txt" ] && cp "${tmp}/x/ThirdPartyNotices.txt" "${ORT}/ThirdPartyNotices.txt"
    [ -f "${ORT}/LICENSE" ] || { echo "ONNX Runtime package has no LICENSE" >&2; exit 1; }
    chmod 0644 "${ORT}"/lib/* "${ORT}"/include/* "${ORT}"/*.txt "${ORT}/LICENSE" 2>/dev/null || true
    # The library's SONAME is libonnxruntime.so.1: keep that as the real file and
    # provide the unversioned link-time name as a symlink (like the upstream tarball).
    mv "${ORT}/lib/libonnxruntime.so" "${ORT}/lib/libonnxruntime.so.1"
    ln -s libonnxruntime.so.1 "${ORT}/lib/libonnxruntime.so"
    ls -l "${ORT}/lib"
    rm -rf "${tmp}"
fi

# --- Models (project script, checksum-verified). It writes relative to its root.
MR="${DEPS}/models-root"
if [ ! -f "${MR}/models/fcpe.onnx" ] || [ ! -f "${MR}/pc_nsf_hifigan_44.1k_ONNX/pc_nsf_hifigan_44.1k_hop512_128bin_2025.02.onnx" ]; then
    mkdir -p "${MR}/scripts/github_actions"
    cp "${SRC}/scripts/github_actions/fetch-models.py" "${MR}/scripts/github_actions/"
    python3 -I "${MR}/scripts/github_actions/fetch-models.py"
fi
echo "deps ready in ${DEPS}"
