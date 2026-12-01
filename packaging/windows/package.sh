#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Assemble a self-contained Windows x86_64 folder and zip for Lunduke Space.
#
#   packaging/windows/package.sh BUILD_DIR SYSROOT OUT_DIR
#
# OUT_DIR/lunduke-space/
#   bin/lunduke-space.exe + every DLL it needs (found by walking PE imports)
#   share/licenses/         licenses of everything shipped
# and OUT_DIR/lunduke-space-windows-x86_64.zip
# No fonts or images: the game draws everything, text included, as vectors.
set -eu
build=$(cd "$1" && pwd); sysroot=$(cd "$2" && pwd)/mingw64; out=$3
here=$(cd "$(dirname "$0")" && pwd); src=$(cd "$here/../.." && pwd)
objdump=${OBJDUMP:-x86_64-w64-mingw32-objdump}
strip=${STRIP:-x86_64-w64-mingw32-strip}
name=lunduke-space
root=$out/$name

rm -rf "$root"; mkdir -p "$root/bin" "$root/share/licenses/$name"
cp "$build/src/$name.exe" "$root/bin/"
"$strip" --strip-unneeded "$root/bin/$name.exe"

# DLL closure. Anything not in the sysroot must be a Windows system DLL.
queue="$root/bin/$name.exe"
while [ -n "$queue" ]; do
  next=""
  for f in $queue; do
    for dll in $("$objdump" -p "$f" | sed -n 's/^[[:space:]]*DLL Name: //p' | tr -d '\r'); do
      [ -e "$root/bin/$dll" ] && continue
      if [ -e "$sysroot/bin/$dll" ]; then
        cp "$sysroot/bin/$dll" "$root/bin/"
        next="$next $root/bin/$dll"
      fi
    done
  done
  queue=$next
done
for dll in "$root"/bin/*.dll; do "$strip" --strip-unneeded "$dll"; done

cp "$src/COPYING" "$src/README.md" "$root/share/licenses/$name/"
# One license directory per MSYS2 package that contributed a shipped DLL.
for pkgdir in "$sysroot/share/licenses"/*; do
  pkg=$(basename "$pkgdir")
  case $pkg in python-packaging|tzdata|wineditline|vulkan-loader|lzo2) continue ;; esac
  cp -r "$pkgdir" "$root/share/licenses/$pkg"
done
[ -f "$sysroot/../packages.json" ] && cp "$sysroot/../packages.json" "$root/share/licenses/msys2-packages.json"

cat > "$root/README-windows.txt" <<'TXT'
Lunduke Space for Windows (x86_64)

Run bin\lunduke-space.exe. Keep the folder together: the program finds its
DLLs in bin\.

Keyboard: arrows or A/D rotate, Up/W thrust, Space/Ctrl fire, Down/S/Shift
shield, Esc/P pause, M sound, F11 fullscreen. Xbox-style pads work too.

High scores and settings go to %APPDATA%\lunduke-space.
TXT

(
  cd "$out" && rm -f "$name-windows-x86_64.zip"
  if command -v zip >/dev/null 2>&1; then
    zip -qr9X "$name-windows-x86_64.zip" "$name"
  else
    python3 -m zipfile -c "$name-windows-x86_64.zip" "$name"
  fi
)
echo "packaged $root"
ls -l "$out/$name-windows-x86_64.zip"
