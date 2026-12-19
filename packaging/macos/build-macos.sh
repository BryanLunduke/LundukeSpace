#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Native macOS build of Lunduke Space: a self-contained Lunduke Space.app,
# made when a milestone release asks for it (not on every commit or PR).
#
#   packaging/macos/build-macos.sh [WORK_DIR]        (default: ./build-macos)
#
# BUILD_DIR=/path/to/meson-build   reuse an existing Meson build instead of
#                                 configuring a new one under WORK_DIR.
# LUNDUKE_MAC_TESTS=0             skip meson test (the suite still runs by default).
# MACOS_DMG=1                     also write the optional .dmg.
# MACOS_SIGN_IDENTITY='Developer ID Application: …'
#                                 store signing: Hardened Runtime, secure
#                                 timestamp, and packaging/macos/steam.entitlements.
#                                 Default is ad-hoc signing for local test builds.
#
# Needs: meson, ninja, pkg-config, sdl3, cairo, python3, rsvg-convert
# (Homebrew librsvg), and the Xcode command-line tools (otool,
# install_name_tool, iconutil, codesign, ditto, hdiutil).
#
# Writes:
#   WORK_DIR/LundukeSpace-<version>-macos-<arch>.zip
#   WORK_DIR/LundukeSpace-<version>-macos-<arch>.zip.sha256
#   WORK_DIR/LundukeSpace-<version>-macos-<arch>.dmg      (when MACOS_DMG=1)
#   WORK_DIR/LundukeSpace-<version>-macos-<arch>.dmg.sha256
set -eu
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
work=$(mkdir -p "${1:-build-macos}" && cd "${1:-build-macos}" && pwd)
jobs=${JOBS:-4}
version=$(sed -n "s/^  version: '\(.*\)',/\1/p" "$src/meson.build")
arch=$(uname -m)
pkgname="LundukeSpace-$version-macos-$arch"

if [ "$(uname -s)" != Darwin ]; then
  echo "packaging/macos/build-macos.sh: this script packages a native macOS build." >&2
  exit 1
fi

need() {
  if ! command -v "$1" >/dev/null 2>&1; then
    echo "packaging/macos/build-macos.sh: $1 is required. $2" >&2
    exit 1
  fi
}
need meson "Install it with: brew install meson"
need ninja "Install it with: brew install ninja"
need pkg-config "Install it with: brew install pkgconf"
need python3 "Install the Xcode command-line tools."
need rsvg-convert "Install it with: brew install librsvg"
need otool "Install the Xcode command-line tools."
need install_name_tool "Install the Xcode command-line tools."
need iconutil "Install the Xcode command-line tools."
need codesign "Install the Xcode command-line tools."
need ditto "Install the Xcode command-line tools."
need zip "Install the Xcode command-line tools."
if ! pkg-config --exists sdl3 cairo; then
  echo "packaging/macos/build-macos.sh: sdl3 and cairo are required. Install them with: brew install sdl3 cairo" >&2
  exit 1
fi

if [ -n "${BUILD_DIR:-}" ]; then
  build=$(cd "$BUILD_DIR" && pwd)
else
  build=$work/build
fi
if [ ! -f "$build/build.ninja" ]; then
  meson setup "$build" "$src" --buildtype=release
fi
ninja -C "$build" -j "$jobs"

if [ "${LUNDUKE_MAC_TESTS:-1}" = 1 ]; then
  meson test -C "$build" --print-errorlogs
fi

iconset="$work/AppIcon.iconset"
rm -rf "$iconset"
mkdir -p "$iconset"
svg="$src/data/lunduke-space.svg"
for size in 16 32 128 256 512; do
  rsvg-convert -w "$size" -h "$size" -o "$iconset/icon_${size}x${size}.png" "$svg"
  twice=$((size * 2))
  rsvg-convert -w "$twice" -h "$twice" -o "$iconset/icon_${size}x${size}@2x.png" "$svg"
done
iconutil -c icns -o "$work/AppIcon.icns" "$iconset"

app="$work/Lunduke Space.app"
python3 "$here/bundle.py" \
  --src "$src" \
  --binary "$build/src/lunduke-space" \
  --app "$app" \
  --version "$version" \
  --icon "$work/AppIcon.icns"

identity=${MACOS_SIGN_IDENTITY:-}
if [ -n "$identity" ]; then
  # Store signing: nested dylibs first, then the bundle. Hardened Runtime
  # and a secure timestamp are required for notarization.
  for dylib in "$app/Contents/Frameworks/"*.dylib; do
    codesign --force --options runtime --timestamp --sign "$identity" "$dylib"
  done
  codesign --force --options runtime --timestamp \
    --entitlements "$here/steam.entitlements" \
    --sign "$identity" "$app"
else
  codesign --force --deep --sign - "$app"
fi
codesign --verify --deep --strict "$app"

# Smoke the packaged binary from another cwd, with no Homebrew on the
# library search path, the way a player would start the app.
smoke_home=$(mktemp -d)
(cd / && env -u DYLD_LIBRARY_PATH -u DYLD_FALLBACK_LIBRARY_PATH HOME="$smoke_home" \
  SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy SDL_RENDER_DRIVER=software \
  LUNDUKE_SPACE_SMOKE=1 "$app/Contents/MacOS/lunduke-space")
rm -rf "$smoke_home"

python3 - "$app" <<'PY'
import os, subprocess, sys
from pathlib import Path
app = Path(sys.argv[1])
for path in app.rglob("*"):
    if not path.is_file():
        continue
    kind = subprocess.check_output(["file", "-b", str(path)], text=True)
    if "Mach-O" not in kind:
        continue
    blob = subprocess.check_output(["otool", "-L", str(path)], text=True)
    blob += subprocess.check_output(["otool", "-l", str(path)], text=True)
    if "/opt/homebrew" in blob or "/usr/local" in blob:
        raise SystemExit(f"packaging/macos/build-macos.sh: {path} still references Homebrew or /usr/local")
print("otool check: zero /opt/homebrew and /usr/local references")
PY

stage="$work/stage"
rm -rf "$stage"
mkdir -p "$stage"
ditto "$app" "$stage/Lunduke Space.app"
cp "$src/COPYING" "$stage/COPYING"
cat > "$stage/README-macos.txt" <<TXT
Lunduke Space $version for macOS ($arch)

Open "Lunduke Space.app". Keep the bundle together: the game finds SDL3
and cairo in Contents/Frameworks.

This zip is an ad-hoc signed test build unless it was packaged with
MACOS_SIGN_IDENTITY. A downloaded ad-hoc build is blocked by Gatekeeper:
right-click the app, choose Open, then confirm. Or:

  xattr -dr com.apple.quarantine "Lunduke Space.app"

Keyboard: arrows or A/D rotate, Up/W thrust, Space/Ctrl fire, Down/S/Shift
shield, Esc/P pause, M sound, F11 fullscreen. Gamepads work too.

High scores and settings go to ~/Library/Application Support/lunduke-space/.
TXT

zip="$work/$pkgname.zip"
rm -f "$zip"
(cd "$stage" && ditto -c -k --keepParent "Lunduke Space.app" "$zip")
# ditto --keepParent only archives the app. Add the notes next to it.
(cd "$stage" && zip -q "$zip" README-macos.txt COPYING)

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1"
  else
    shasum -a 256 "$1"
  fi
}
(cd "$work" && sha256 "$pkgname.zip" > "$pkgname.zip.sha256")

if [ "${MACOS_DMG:-0}" = 1 ]; then
  need hdiutil "Install the Xcode command-line tools."
  dmg="$work/$pkgname.dmg"
  rm -f "$dmg"
  hdiutil create -volname "Lunduke Space" -srcfolder "$stage" -ov -format UDZO "$dmg"
  (cd "$work" && sha256 "$pkgname.dmg" > "$pkgname.dmg.sha256")
fi

echo "packaged $app"
ls -l "$work/$pkgname".*
