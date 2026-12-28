#!/bin/bash
# Build the game-free Linux setup (x86-64, Steam Deck included):
# DefJamSetup-<version>-linux-x64.AppImage, one file holding the window (src/app_linux), our source,
# Python, the compiler and the libraries the game links. Never analyzes or builds a dump.
# Needs Python 3.11+ with pip, mksquashfs and readelf; DEFJAM_TOOLCHAIN_HEADERS=host uses this computer's
# X11, Wayland and sound headers for SDL3, else a container has them (docker or podman).
# --development for a local prototype from a dirty checkout (release workflows must not).
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
DEVELOPMENT=()
[ "${1:-}" = "--development" ] && DEVELOPMENT=(--development)
OUT="$ROOT/build/setup-linux"
rm -rf "$OUT"
mkdir -p "$OUT"
PYTHON="${PYTHON:-python3}"
"$PYTHON" -c 'import sys; sys.exit(sys.version_info < (3, 11))' || { echo "Python 3.11 or newer is required" >&2; exit 1; }

# 1. The payload: source, Python, the engine, the launcher script and the compiler.
"$PYTHON" scripts/package-setup.py --platform linux-x64 --output "$OUT/setup-payload.zip" \
    "${DEVELOPMENT[@]+"${DEVELOPMENT[@]}"}"

# 2. The payload unpacked (execute bits kept), the window built with its compiler, and both in one AppImage.
"$PYTHON" - "$OUT/setup-payload.zip" "$OUT/payload" <<'EOF'
import importlib.util, sys
spec = importlib.util.spec_from_file_location('macos_payload', 'scripts/macos_payload.py')
helpers = importlib.util.module_from_spec(spec)
spec.loader.exec_module(helpers)
helpers.unpack(sys.argv[1], sys.argv[2])
EOF
bash scripts/build-app-linux.sh "$OUT/payload" "$OUT/app"
"$PYTHON" scripts/package-appimage.py --program "$OUT/app/ffny-setup" --payload "$OUT/payload" --out "$OUT/DefJamSetup.AppImage"

# 3. Inventory, checksum and provenance of exactly what a release would attach.
"$PYTHON" scripts/check-setup-assets.py --payload "$OUT/setup-payload.zip" --installer "$OUT/DefJamSetup.AppImage" \
    --output-dir "$OUT/setup-assets" "${DEVELOPMENT[@]+"${DEVELOPMENT[@]}"}"
echo "Built $OUT/setup-assets"
