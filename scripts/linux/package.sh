#!/bin/bash
# Package a finished Linux build into a self-contained x86_64 tarball.
#   package.sh <source-dir> <out.tar.gz>
set -euo pipefail
SCRIPTS="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
# Shared state (deps/, ccache/, build.lock, home/): OPENTUNE_LINUX_HOME, else the script dir,
# unless the scripts live inside an OpenTune checkout (scripts/linux/), then ~/.cache/opentune-linux.
if [ -n "${OPENTUNE_LINUX_HOME:-}" ]; then TOOL="${OPENTUNE_LINUX_HOME}"
elif [ -f "${SCRIPTS}/../../CMakeLists.txt" ]; then TOOL="${XDG_CACHE_HOME:-${HOME}/.cache}/opentune-linux"
else TOOL="${SCRIPTS}"; fi
mkdir -p "${TOOL}"; TOOL="$(cd "${TOOL}" && pwd)"
SRC="$(cd "${1:?usage: package.sh <source-dir> <out.tar.gz>}" && pwd)"
OUT="$(readlink -f "${2:?usage: package.sh <source-dir> <out.tar.gz>}")"
BUILD="${SRC}/build-linux"
CFG="$(sed -n 's/^CMAKE_BUILD_TYPE:STRING=//p' "${BUILD}/CMakeCache.txt" 2>/dev/null)"
APPDIR="${BUILD}/OpenTuneStandalone_artefacts/${CFG}/Standalone"
VST3="${BUILD}/OpenTune_artefacts/${CFG}/VST3/OpenTune.vst3"
[ -x "${APPDIR}/OpenTune" ] || { echo "no standalone build at ${APPDIR}; run build.sh first" >&2; exit 1; }
VERSION="$(sed -n 's/^set(OPENTUNE_PRODUCT_VERSION "\(.*\)")/\1/p' "${SRC}/CMakeLists.txt")"
NAME="OpenTune-${VERSION}-linux-x86_64"

STAGE="$(mktemp -d)"; trap 'rm -rf "${STAGE}"' EXIT
D="${STAGE}/${NAME}"; mkdir -p "${D}"
cp -a "${APPDIR}/OpenTune" "${D}/"
cp -L "${APPDIR}"/libonnxruntime.so.1 "${D}/"
cp -rL "${APPDIR}/models" "${D}/"
[ -d "${APPDIR}/Demo" ] && cp -rL "${APPDIR}/Demo" "${D}/"
[ -d "${APPDIR}/docs" ] && cp -rL "${APPDIR}/docs" "${D}/"
[ -d "${VST3}" ] && cp -rL "${VST3}" "${D}/"
for f in LICENSE NOTICE.txt NOTICE.zh-CN.txt STATEMENTS.txt; do cp "${SRC}/${f}" "${D}/"; done
cp -r "${SRC}/LICENSES" "${D}/LICENSES"
ORT_DIR="$(sed -n 's/^ONNXRUNTIME_ROOT:[A-Z]*=//p' "${BUILD}/CMakeCache.txt")"
cp "${ORT_DIR}/LICENSE" "${D}/LICENSES/onnxruntime.LICENSE.txt"
[ -f "${ORT_DIR}/ThirdPartyNotices.txt" ] && cp "${ORT_DIR}/ThirdPartyNotices.txt" "${D}/LICENSES/onnxruntime.ThirdPartyNotices.txt"
# Strip debug info from the shipped binaries (the build keeps -g1).
podman run --rm --userns=keep-id --security-opt label=disable -v "${STAGE}:${STAGE}" \
    localhost/opentune-linux-build:latest bash -c '
    set -e; cd "'"${D}"'"
    strip --strip-debug OpenTune; find . -name "OpenTune.so" -exec strip --strip-debug {} +
    echo "== ldd OpenTune"; ldd OpenTune
    if ldd OpenTune | grep -E "not found|/home/|/opt/|/build"; then echo "BAD: unexpected library resolution" >&2; exit 1; fi
    for so in $(find . -name OpenTune.so); do echo "== ldd $so"; ldd "$so"
        ldd "$so" | grep -E "not found|/home/|/opt/|/build" && { echo "BAD: $so" >&2; exit 1; }; done
    for b in OpenTune $(find . -name OpenTune.so); do
        rp="$(readelf -d "$b" | sed -n "s/.*R\(UN\)\?PATH.*\[\(.*\)\]/\2/p")"
        echo "RUNPATH $b: $rp"
        [ "$rp" = "\$ORIGIN" ] || { echo "BAD: $b has RUNPATH $rp (expected \$ORIGIN only)" >&2; exit 1; }
    done
    echo "max symbol versions:"; objdump -T OpenTune | grep -o "GLIBC_[0-9.]*\|GLIBCXX_[0-9.]*" | sort -uV | awk -F_ "{v[\$1]=\$0} END {for (k in v) print \"  \" v[k]}"
    ldd OpenTune | awk "/=>/ {print \$1}" | grep -v -E "^(libonnxruntime|linux-vdso)" | sort > .needed-libs
'
cat > "${D}/README-linux.txt" <<TXT
OpenTune ${VERSION} for Linux x86_64 (standalone${VST3:+ + VST3})

Run:   ./OpenTune          (keep libonnxruntime.so.1 and models/ next to the binary)
VST3:  copy OpenTune.vst3 to ~/.vst3/ (if included). It contains its own ONNX Runtime and models.

Bundled: ONNX Runtime 1.24.4 (CPU), FCPE + PC-NSF-HiFiGAN models, demo project, user guide.
License: AGPL-3.0 (LICENSE); third-party notices in NOTICE.txt and LICENSES/.

Built on Ubuntu 24.04 (GCC 13): needs glibc >= 2.38 and libstdc++ from GCC >= 13, i.e.
Ubuntu 24.04+, Debian 13+, Fedora 39+, Arch/openSUSE Tumbleweed. (RHEL/Rocky 9 and Ubuntu 22.04
are too old.) Required system libraries:
  libasound2 (ALSA), libfreetype6, libfontconfig1, libX11, libXext, libXrandr, libXinerama,
  libXcursor, libXcomposite, libGL, libstdc++6 (GCC 13 runtime), libgcc-s1.
Optional: JACK (libjack) for JACK audio. Exact sonames linked by the binary:
TXT
sed 's/^/  /' "${D}/.needed-libs" >> "${D}/README-linux.txt"; rm -f "${D}/.needed-libs"
tar -C "${STAGE}" -czf "${OUT}" "${NAME}"
echo "wrote ${OUT} ($(du --apparent-size -h "${OUT}" | cut -f1))"
