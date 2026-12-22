#!/usr/bin/env bash
# Builds and tests the client on Linux. Fetches vcpkg and Qt into .tools on first use.
# README.md lists the system packages this needs.
#
# With OPENSPEAK_TRIPLET=x64-linux-release, dependencies are built without their debug
# variant, which takes half the time.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)

# One commit instead of the whole history: the one vcpkg.json asks for.
export VCPKG_ROOT="$root/.tools/vcpkg"
baseline=$(sed -n 's/.*"builtin-baseline": "\([0-9a-f]*\)".*/\1/p' "$root/client/vcpkg.json")
if ! git -C "$VCPKG_ROOT" rev-parse --verify --quiet "$baseline^{commit}" >/dev/null 2>&1; then
    git init --quiet "$VCPKG_ROOT"
    git -C "$VCPKG_ROOT" fetch --quiet --depth 1 https://github.com/microsoft/vcpkg "$baseline"
    git -C "$VCPKG_ROOT" checkout --quiet --detach FETCH_HEAD
fi
if [ ! -x "$VCPKG_ROOT/vcpkg" ]; then
    "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics
fi

# The Qt of many distributions is too old.
# Looks for qsb, so that an older installation without the shader tools is completed.
if [ ! -e "$root/.tools/qt/6.10.3/gcc_64/bin/qsb" ]; then
    python3 -m venv "$root/.tools/aqt"
    "$root/.tools/aqt/bin/pip" install --quiet --require-hashes -r "$root/scripts/build-client.requirements.txt"
    # qtdeclarative is for lupdate, which collects the texts to translate, and for capturing screens.
    "$root/.tools/aqt/bin/aqt" install-qt linux desktop 6.10.3 linux_gcc_64 -O "$root/.tools/qt" \
        -m qtmultimedia qtshadertools --archives qtbase qtsvg qttools qttranslations qtdeclarative icu qtmultimedia \
        qtshadertools
fi

cd "$root/client"
cmake --preset linux ${OPENSPEAK_TRIPLET:+"-DVCPKG_TARGET_TRIPLET=$OPENSPEAK_TRIPLET"}
cmake --build --preset linux
# The tests need neither a screen nor a sound card.
QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen} ctest --preset linux
