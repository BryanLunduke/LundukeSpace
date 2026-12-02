#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Steam Deck / SteamOS build of Lunduke Space: a Linux x86_64 tarball, made
# the way the Lunduke City 2 Deck test build was made.
#
#   packaging/deck/build-deck.sh [WORK_DIR]        (default: ./build-deck)
#
# For a build that also runs inside the Steam Runtime 3 "sniper" container
# (glibc 2.31), use packaging/deck/build-sniper.sh, which runs this script
# inside the sniper SDK with SDL_SYSTEM=1.
#
# - SDL3 is built from source with its defaults, so video and audio back
#   ends (X11, Wayland, PipeWire, Pulse, ALSA) are dlopen'd from SteamOS.
#   Set SDL_SRC to an unpacked SDL3 source tree to skip the download.
# - The game is a meson release build with static libstdc++/libgcc.
# Needs: cmake, meson, ninja, patchelf, curl (unless SDL_SRC is set).
# - SDL_SYSTEM=1 uses the SDL3 found by pkg-config instead (the sniper SDK's)
#   and bundles that; without patchelf the RPATH from the link stays
#   ($ORIGIN/../lib) and the launcher's LD_LIBRARY_PATH finds the rest.
# - lib/ bundles SDL3, cairo and cairo's own dependencies (RPATH $ORIGIN).
#   glibc, X11/xcb and graphics drivers come from SteamOS.
# - steam_input/ holds the Steam Input layouts (gamepad emulation).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
work=$(mkdir -p "${1:-build-deck}" && cd "${1:-build-deck}" && pwd)
jobs=${JOBS:-4}
version=$(sed -n "s/^  version: '\(.*\)',/\1/p" "$src/meson.build")
sdl_version=${SDL_VERSION:-3.2.30}

sdl_system=${SDL_SYSTEM:-0}
if [ "$sdl_system" = 1 ]; then
  :
elif [ -z "${SDL_SRC:-}" ]; then
  SDL_SRC="$work/SDL3-$sdl_version"
  if [ ! -d "$SDL_SRC" ]; then
    curl -fsSL -o "$work/sdl.tar.gz" \
      "https://github.com/libsdl-org/SDL/releases/download/release-$sdl_version/SDL3-$sdl_version.tar.gz"
    tar -C "$work" -xzf "$work/sdl.tar.gz"
  fi
fi
if [ "$sdl_system" != 1 ] && [ ! -f "$work/sdl-inst/lib/libSDL3.so.0" ]; then
  cmake -S "$SDL_SRC" -B "$work/sdl-bld" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$work/sdl-inst" -DCMAKE_INSTALL_LIBDIR=lib \
    -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF
  cmake --build "$work/sdl-bld" -j "$jobs"
  cmake --install "$work/sdl-bld"
fi

export PKG_CONFIG_PATH="$work/sdl-inst/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
if [ ! -f "$work/build/build.ninja" ]; then
  meson setup "$work/build" "$src" --buildtype=release -Dstrip=true \
    -Dcpp_link_args="['-static-libstdc++','-static-libgcc','-Wl,-rpath,\$ORIGIN/../lib']"
fi
ninja -C "$work/build" -j "$jobs"
LD_LIBRARY_PATH="$work/sdl-inst/lib" meson test -C "$work/build" --print-errorlogs

pkg="$work/pkg/LundukeSpace"
rm -rf "$work/pkg"
mkdir -p "$pkg/bin" "$pkg/lib" "$pkg/steam_input"
cp "$work/build/src/lunduke-space" "$pkg/bin/"
[ "$sdl_system" = 1 ] || cp -L "$work/sdl-inst/lib/libSDL3.so.0" "$pkg/lib/"

# Bundle the closure of cairo (and anything else not on SteamOS).
skip='^(linux-vdso|ld-linux|libc\.|libm\.|libdl\.|libpthread\.|librt\.|libgcc_s\.|libstdc\+\+\.|libX|libxcb|libGL|libEGL|libvulkan|libwayland|libdrm|libgbm|libasound|libpulse|libpipewire|libdbus|libsystemd|libudev)'
LD_LIBRARY_PATH="$work/sdl-inst/lib" ldd "$pkg/bin/lunduke-space" | awk '/=> \//{print $1" "$3}' | while read -r name path; do
  if ! echo "$name" | grep -Eq "$skip"; then
    [ -e "$pkg/lib/$name" ] || cp -L "$path" "$pkg/lib/$name"
  fi
done
# The build-tree binary also carries the SDL build path; the package must
# only look next to itself.
if command -v patchelf > /dev/null; then
  patchelf --set-rpath '$ORIGIN/../lib' "$pkg/bin/lunduke-space"
  for f in "$pkg"/lib/*.so*; do patchelf --set-rpath '$ORIGIN' "$f"; done
elif [ "$sdl_system" != 1 ]; then
  echo "build-deck.sh: patchelf is needed to drop the SDL build path from the RPATH" >&2
  exit 1
fi

# Smoke the package as Steam would start it: another cwd, empty HOME,
# SteamDeck=1, no LD_LIBRARY_PATH from this shell.
smoke_home=$(mktemp -d)
(cd / && env -u LD_LIBRARY_PATH HOME="$smoke_home" SteamDeck=1 SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
  SDL_RENDER_DRIVER=software LUNDUKE_SPACE_SMOKE=1 "$pkg/bin/lunduke-space")
if env -u LD_LIBRARY_PATH ldd "$pkg/bin/lunduke-space" | grep -E 'SDL3|cairo' | grep -v "$pkg/" ; then
  echo "build-deck.sh: SDL3 or cairo does not resolve inside the package" >&2
  exit 1
fi
rm -rf "$smoke_home"

cp "$src"/packaging/steam/*.vdf "$pkg/steam_input/"
cp "$src/COPYING" "$src/README.md" "$pkg/"
cp "$src/data/lunduke-space.svg" "$pkg/"

cat > "$pkg/LundukeSpace.sh" <<'SH'
#!/bin/sh
# Lunduke Space - Steam Deck launcher. Works from any working directory.
# Scores and settings go to ~/.local/share/lunduke-space, never in here.
HERE="$(CDPATH= cd -- "$(dirname -- "$(readlink -f -- "$0")")" && pwd)"
export LD_LIBRARY_PATH="$HERE/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
LOGDIR="${XDG_STATE_HOME:-$HOME/.local/state}/lunduke-space"
mkdir -p "$LOGDIR" 2>/dev/null
LOG="$LOGDIR/deck.log"
[ -f "$LOG" ] && mv -f "$LOG" "$LOG.old" 2>/dev/null
{
  echo "Lunduke Space started: $(date)  SteamDeck=${SteamDeck:-unset}  XDG_SESSION_TYPE=${XDG_SESSION_TYPE:-unset}"
  uname -a
} > "$LOG" 2>/dev/null
if [ -w "$LOG" ]; then
  "$HERE/bin/lunduke-space" "$@" >> "$LOG" 2>&1
else
  "$HERE/bin/lunduke-space" "$@"
fi
SH
chmod +x "$pkg/LundukeSpace.sh"

cat > "$pkg/README-DECK.txt" <<'TXT'
Lunduke Space for Steam Deck (Linux x86_64)

Add LundukeSpace.sh to Steam as a non-Steam game, or ship this folder as a
depot. It starts full screen when Steam sets SteamDeck=1 (pass --windowed to
override). Controller layouts for Steam Input are in steam_input/ (see
steam_input/README in the source tree: packaging/steam/README.md).

Deck controls: left stick or D-pad rotate, R2 thrust, A fire, L2 or B shield,
Menu pause. Logs: ~/.local/state/lunduke-space/deck.log
TXT

out="$work/LundukeSpace-$version-deck-linux-x86_64.tar.gz"
tar -C "$work/pkg" -czf "$out" LundukeSpace
sha256sum "$out" > "$out.sha256"
ls -l "$out"
