#!/usr/bin/env bash
# Build the Moder VST3 instrument and install it into the user's VST3 folder.
#
# Usage: ./build-vst3.sh [Release|Debug]   (default: Release)

set -euo pipefail

CONFIG="${1:-Release}"
case "$CONFIG" in
    Release|Debug|RelWithDebInfo) ;;
    *) echo "error: unknown config '$CONFIG' (use Release, Debug or RelWithDebInfo)" >&2; exit 1 ;;
esac

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$ROOT/build"
DEST="$HOME/Library/Audio/Plug-Ins/VST3"
PLUGIN_NAME="Moder"

# cmake isn't always on PATH (e.g. Homebrew on Apple Silicon in a non-login shell).
if ! command -v cmake >/dev/null 2>&1; then
    for dir in /opt/homebrew/bin /usr/local/bin /Applications/CMake.app/Contents/bin; do
        if [[ -x "$dir/cmake" ]]; then
            export PATH="$dir:$PATH"
            break
        fi
    done
fi
command -v cmake >/dev/null 2>&1 || { echo "error: cmake not found" >&2; exit 1; }

JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 8)"

echo "==> Configuring ($CONFIG)"
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$CONFIG" -DMODER_COPY_PLUGIN=OFF

echo "==> Building ${PLUGIN_NAME}_VST3"
cmake --build "$BUILD_DIR" --config "$CONFIG" --target "${PLUGIN_NAME}_VST3" -j "$JOBS"

# Presets: empty the installed folder first so removed / renamed files don't linger, then copy
# presets/ fresh. The folder is whatever CMake was configured with (MODER_PRESET_DIR).
PRESET_DIR="$(sed -n 's/^MODER_PRESET_DIR:PATH=//p' "$BUILD_DIR/CMakeCache.txt")"
case "$PRESET_DIR" in
    "$HOME"/?*/?*) ;;   # sanity: at least two levels below $HOME, never $HOME or / itself
    *) echo "error: refusing to empty unexpected preset dir '$PRESET_DIR'" >&2; exit 1 ;;
esac
echo "==> Refreshing presets in $PRESET_DIR"
rm -rf "$PRESET_DIR"
cmake --build "$BUILD_DIR" --config "$CONFIG" --target moder_presets

SRC="$BUILD_DIR/plugin/${PLUGIN_NAME}_artefacts/$CONFIG/VST3/${PLUGIN_NAME}.vst3"
[[ -d "$SRC" ]] || { echo "error: build output not found at $SRC" >&2; exit 1; }

echo "==> Installing to $DEST"
mkdir -p "$DEST"
rm -rf "$DEST/${PLUGIN_NAME}.vst3"
cp -R "$SRC" "$DEST/"

# JUCE regenerates moduleinfo.json after its ad-hoc signing step, which invalidates the seal.
# Re-sign ad-hoc so hosts that verify signatures will load it.
echo "==> Signing (ad-hoc)"
codesign --force --sign - "$DEST/${PLUGIN_NAME}.vst3"
codesign --verify --strict "$DEST/${PLUGIN_NAME}.vst3"

echo "==> Done: $DEST/${PLUGIN_NAME}.vst3"
echo "    Rescan plugins in your DAW to pick up the new build."
