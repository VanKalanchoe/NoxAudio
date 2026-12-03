#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VENDORS_DIR="${ROOT_DIR}/vendors"

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "WARNING: This script is tailored for macOS (detected $(uname -s)). Continuing anyway..."
fi

ARCH="$(uname -m)"
if [[ "${ARCH}" == "arm64" ]]; then
    VCPKG_TRIPLET="${VCPKG_TRIPLET:-arm64-osx}"
else
    VCPKG_TRIPLET="${VCPKG_TRIPLET:-x64-osx}"
fi

mkdir -p "${VENDORS_DIR}"

echo "============================================================================"
echo "Installing NoxAudio dependencies (macOS, ${VCPKG_TRIPLET}) into:"
echo "  ${VENDORS_DIR}"
echo "============================================================================"

# ----------------------------------------------------------------------------
# 1. miniaudio (single-header audio I/O + built-in WAV/FLAC/MP3 + stb_vorbis)
# ----------------------------------------------------------------------------
MINIAUDIO_DIR="${VENDORS_DIR}/miniaudio"
if [[ ! -f "${MINIAUDIO_DIR}/miniaudio.h" ]]; then
    echo "[1/3] Cloning miniaudio into \"${MINIAUDIO_DIR}\"..."
    rm -rf "${MINIAUDIO_DIR}"
    git clone --depth 1 https://github.com/mackron/miniaudio.git "${MINIAUDIO_DIR}"
else
    echo "[1/3] miniaudio already present, skipping."
fi

# ----------------------------------------------------------------------------
# 2. Steam Audio SDK (v4.8.1 — ships universal x86_64 + arm64 lib/osx/libphonon.dylib)
# ----------------------------------------------------------------------------
STEAMAUDIO_VERSION="4.8.1"
STEAMAUDIO_URL="https://github.com/ValveSoftware/steam-audio/releases/download/v${STEAMAUDIO_VERSION}/steamaudio_${STEAMAUDIO_VERSION}.zip"
STEAMAUDIO_DIR="${VENDORS_DIR}/steamaudio"
STEAMAUDIO_ZIP="${TMPDIR:-/tmp}/noxaudio-steamaudio-${STEAMAUDIO_VERSION}.zip"

if [[ ! -f "${STEAMAUDIO_DIR}/include/phonon.h" || ! -f "${STEAMAUDIO_DIR}/lib/osx/libphonon.dylib" ]]; then
    echo "[2/3] Downloading Steam Audio SDK v${STEAMAUDIO_VERSION}..."
    curl -fSL "${STEAMAUDIO_URL}" -o "${STEAMAUDIO_ZIP}"
    rm -rf "${STEAMAUDIO_DIR}"
    echo "      Extracting Steam Audio SDK into \"${VENDORS_DIR}\"..."
    if command -v unzip >/dev/null 2>&1; then
        unzip -q -o "${STEAMAUDIO_ZIP}" -d "${VENDORS_DIR}"
    else
        tar -xf "${STEAMAUDIO_ZIP}" -C "${VENDORS_DIR}"
    fi
    rm -f "${STEAMAUDIO_ZIP}"
    if [[ ! -f "${STEAMAUDIO_DIR}/include/phonon.h" || ! -f "${STEAMAUDIO_DIR}/lib/osx/libphonon.dylib" ]]; then
        echo "ERROR: Steam Audio SDK extracted but include/phonon.h or lib/osx/libphonon.dylib was not found."
        exit 1
    fi
else
    echo "[2/3] Steam Audio SDK already present, skipping."
fi

# ----------------------------------------------------------------------------
# 3. vcpkg + glm, yaml-cpp
# ----------------------------------------------------------------------------
VCPKG_ROOT="${VENDORS_DIR}/vcpkg"
if [[ ! -x "${VCPKG_ROOT}/vcpkg" ]]; then
    if [[ ! -d "${VCPKG_ROOT}/.git" ]]; then
        echo "[3/3] Cloning vcpkg into \"${VCPKG_ROOT}\"..."
        rm -rf "${VCPKG_ROOT}"
        git clone https://github.com/Microsoft/vcpkg.git "${VCPKG_ROOT}"
    else
        echo "[3/3] vcpkg repository already cloned, bootstrapping..."
    fi
    (cd "${VCPKG_ROOT}" && ./bootstrap-vcpkg.sh -disableMetrics)
else
    echo "[3/3] vcpkg executable already present."
fi

VCPKG_CACHE_DIR="${TMPDIR:-/tmp}/vcpkg-cache"
mkdir -p "${VCPKG_CACHE_DIR}"
export VCPKG_BINARY_SOURCES="clear;files,${VCPKG_CACHE_DIR},readwrite"

echo "Ensuring glm and yaml-cpp (${VCPKG_TRIPLET}) are installed via vcpkg..."
"${VCPKG_ROOT}/vcpkg" install glm yaml-cpp --triplet="${VCPKG_TRIPLET}"

echo
echo "All NoxAudio dependencies are ready in \"${VENDORS_DIR}\"."
