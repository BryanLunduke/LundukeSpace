# Lunduke Space

Lunduke Space is a one-player arcade space shooter in the style of the early
1980s vector games. Everything on screen is drawn as glowing lines at run
time: wireframe ships and enemies, a starfield of points, and a stroke font
for every word and number. There are no sprites, bitmaps, textures or font
files in the game itself. The Windows package includes one generated `.ico`
for the executable, painted from the same vector ship model by `tools/make-icon`.

Targets: LCOS (Debian package), Windows x86_64 (cross-built zip) and the
Steam Deck (Linux x86_64 with a Steam Input layout).

## Play

Fly one ship, the Kestrel. Rotate, thrust with inertia, fire, and raise the shield. Everything wraps
around the screen edges. Big Cubes and Frames split into two smaller ones,
Spikers shatter into three hunting Shards, Hexes release two Darts, Gyros
curve, Prisms shoot back, and a Crate sometimes drifts across for 500 points
and a full shield. Each wave adds enemies and speed. An extra ship every
10,000 points. Scores are kept in a local top-ten table.

| Action | Keyboard | Gamepad / Steam Deck |
| --- | --- | --- |
| Rotate | Left / Right, A / D | Left stick, D-pad |
| Thrust | Up, W | R2, RB, stick up |
| Fire | Space, Ctrl | A, X |
| Shield | Down, S, Shift | B, L2, LB |
| Pause | Esc, P | Menu (Start) |
| Sound on/off | M | Title menu |
| Display (Vector / CRT Color TV / CRT B&W TV) | C | Y, or the title menu |
| Fullscreen | F11 | |

Sound is a few synthesized beeps and starts **off**. The picture is clean
vector by default. Optional CRT Color TV and CRT B&W TV filters are a
full-screen post-process (the same approach and parameters as Lunduke
Video's CRT shaders), applied to the already-drawn vector frame. No image
assets are added, so the 100% vector rule still holds. The choice is saved
with the other settings.

## Build

Same stack as Lunduke City 2: C++17, Meson and Ninja, SDL3 and cairo.

    meson setup build --buildtype=release
    meson compile -C build
    meson test -C build

- LCOS package: `packaging/build-deb.sh` (writes `packaging/debs/`).
- Windows: `packaging/windows/build-windows.sh` (MinGW-w64 cross build with
  an MSYS2 sysroot, tests under Wine, zip in `build-windows/dist/`).
- Steam Deck: `packaging/deck/build-deck.sh` (tarball with bundled SDL3 and
  cairo, Steam Input layouts in `steam_input/`).

To regenerate the Windows icon from the vector ship model:

    meson compile -C build make-icon
    ./build/tools/make-icon data/windows/lunduke-space.ico

Scores and settings live in `~/.local/share/lunduke-space/` on Linux and
`%APPDATA%\lunduke-space\` on Windows.

## Licence

GPL-3.0-or-later; see `COPYING`. All shapes, names and the font are original
to Lunduke Space.

## Self-tests

The game binary has two headless self-test modes, used by `meson test` and
by the `windows-smoke` CI job: `LUNDUKE_SPACE_SMOKE=1` (draw title and play
frames, quit) and `LUNDUKE_SPACE_UI_TEST=1` (drive title, controls, play,
pause, game over, initials and high scores with scripted input). Neither
writes scores or settings. `LUNDUKE_SPACE_FPS=1` prints the frame rate every
five seconds.
