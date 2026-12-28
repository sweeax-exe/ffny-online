#!/bin/bash
# Build the game-free macOS setup (Apple Silicon): FFNY Online Setup.app inside a disk image.
# Never analyzes or builds a dump. Needs the Xcode Command Line Tools and Python 3.11+;
# pass --development for a local prototype from a dirty checkout (release workflows must not).
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
DEVELOPMENT=()
[ "${1:-}" = "--development" ] && DEVELOPMENT=(--development)
VERSION=$(sed -n 's/^project(defjam_recomp VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
OUT="$ROOT/build/setup-macos"
rm -rf "$OUT"
mkdir -p "$OUT"
# Python 3.11 or newer (the system's python3 is older): $PYTHON, or the first one found.
if [ -z "${PYTHON:-}" ]; then
    for candidate in python3.14 python3.13 python3.12 python3.11 python3; do
        if command -v "$candidate" > /dev/null && "$candidate" -c 'import sys; sys.exit(sys.version_info < (3, 11))'; then
            PYTHON="$candidate"; break
        fi
    done
fi
[ -n "${PYTHON:-}" ] || { echo "Python 3.11 or newer is required" >&2; exit 1; }

# Our icon, from the picture the project already ships.
mkdir -p "$OUT/ffny.iconset"
for size in 16 32 128 256 512; do
    sips -z $size $size ffny-branding/icon-1024.png --out "$OUT/ffny.iconset/icon_${size}x${size}.png" > /dev/null
    sips -z $((size * 2)) $((size * 2)) ffny-branding/icon-1024.png --out "$OUT/ffny.iconset/icon_${size}x${size}@2x.png" > /dev/null
done
iconutil -c icns -o "$OUT/ffny.icns" "$OUT/ffny.iconset"

# 1. The launcher app that setup copies next to the game.
LAUNCHER="$OUT/launcher/FFNY Online.app"
mkdir -p "$LAUNCHER/Contents/MacOS" "$LAUNCHER/Contents/Resources"
sed "s/@VERSION@/$VERSION/g" setup/macos/Launcher/Info.plist > "$LAUNCHER/Contents/Info.plist"
cp "$OUT/ffny.icns" "$LAUNCHER/Contents/Resources/ffny.icns"
swiftc -O -target arm64-apple-macos11.0 setup/macos/Launcher/main.swift -o "$LAUNCHER/Contents/MacOS/DefJamLauncher"
codesign --force --sign - "$LAUNCHER"

# 2. The payload: source, Python, CMake, Ninja, the runtime libraries and that launcher.
"$PYTHON" scripts/package-setup.py --platform macos-arm64 --launcher "$LAUNCHER" \
    --output "$OUT/setup-payload.zip" "${DEVELOPMENT[@]+"${DEVELOPMENT[@]}"}"

# 3. The wizard app, carrying the payload and its digest.
APP="$OUT/image/FFNY Online Setup.app"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
SHA=$(shasum -a 256 "$OUT/setup-payload.zip" | cut -d' ' -f1)
echo "let payloadSHA256 = \"$SHA\"" > "$OUT/PayloadDigest.swift"
swiftc -O -target arm64-apple-macos11.0 setup/macos/Setup/*.swift "$OUT/PayloadDigest.swift" \
    -o "$APP/Contents/MacOS/DefJamSetup"
cp "$OUT/setup-payload.zip" "$APP/Contents/Resources/payload.zip"
sed "s/@VERSION@/$VERSION/g" setup/macos/Setup/Info.plist > "$APP/Contents/Info.plist"
cp "$OUT/ffny.icns" "$APP/Contents/Resources/ffny.icns"
# Anton, for the headlines (SIL Open Font License, OFL.txt beside it).
cp ffny-branding/fonts/Anton-Regular.ttf ffny-branding/fonts/OFL.txt "$APP/Contents/Resources/"
codesign --force --sign - "$APP"

# 4. The disk image: the app, the first-run notes and the third-party licenses.
cp setup/macos/README-FIRST.txt "$OUT/image/READ ME FIRST.txt"
mkdir "$OUT/image/Licenses"
unzip -q -o "$OUT/setup-payload.zip" 'licenses/*' -d "$OUT/licenses-unpacked"
cp "$OUT"/licenses-unpacked/licenses/* "$OUT/image/Licenses/"
cp LICENSE "$OUT/image/Licenses/FFNY-Online.txt"
cp NOTICE "$OUT/image/Licenses/FFNY-Online-NOTICE.txt"
cp LICENSES/GPL-3.0.txt "$OUT/image/Licenses/GPL-3.0.txt"
cp ffny-branding/fonts/OFL.txt "$OUT/image/Licenses/Anton-OFL.txt"
# Leave filesystem metadata/headroom in the temporary image; hdiutil can
# underestimate a small srcfolder containing an already-compressed payload.
IMAGE_KIB=$(du -sk "$OUT/image" | cut -f1)
IMAGE_MIB=$(( (IMAGE_KIB + 1023) / 1024 + 128 ))
df -h "$OUT"
hdiutil create -size "${IMAGE_MIB}m" -volname "FFNY Online Setup" -srcfolder "$OUT/image" -ov -format UDZO "$OUT/DefJamSetup.dmg" > /dev/null

# 5. Inventory, checksum and provenance of exactly what a release would attach.
"$PYTHON" scripts/check-setup-assets.py --payload "$OUT/setup-payload.zip" --installer "$OUT/DefJamSetup.dmg" \
    --output-dir "$OUT/setup-assets" "${DEVELOPMENT[@]+"${DEVELOPMENT[@]}"}"
echo "Built $OUT/setup-assets"
