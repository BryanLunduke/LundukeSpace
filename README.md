# Lunduke Space

Lunduke Space is a one-player arcade space shooter in the style of the early
1980s vector games. Everything on screen is drawn as glowing lines at run
time: wireframe ships and enemies, a starfield of points, and a stroke font
for every word and number. There are no sprites, bitmaps, textures or font
files in the game itself. The Windows package includes one generated `.ico`
for the executable, painted from the same vector ship model by `tools/make-icon`.

Targets: LCOS (Debian package), Windows x86_64 (cross-built zip), the
Steam Deck (Linux x86_64 with a Steam Input layout) and macOS (native
`.app` bundle).

## Play

Fly one ship, the Kestrel. Rotate, thrust with inertia, fire, and raise the shield. You, your shots
and the enemies wrap around the screen edges; enemy shots do not (one that leaves the screen is
gone, so nothing comes back in from the far edge unseen). Hits go by the drawn shapes, not circles. Big Cubes and Frames split into two smaller ones,
Spikers shatter into three hunting Shards, Hexes release two Darts, Gyros
curve, Prisms shoot back, and a Crate sometimes drifts across for 500 points
and half a shield. Each wave adds enemies and speed. Extra ships at 30,000,
100,000 and 200,000 points, then every 150,000, up to six in reserve (one
earned with every slot full pays 5,000 points instead: SHIPS FULL); the
shield recharges slowly, so it is for the moment, not the whole wave.
Scores are kept in a local top-ten table.

Scoring extras, all built on the same verbs (turn, thrust, fire, shield):

- **Graze**: fly close past an enemy or a hostile bullet without touching it
  for +200: once per bullet; an enemy you keep shaving pays again two
  seconds later at half, then a quarter, and then no more. No graze while
  shielded or just respawned, and none for pieces of a split, hunters or
  crates. Hang back without a kill for 20 seconds and grazes and crates
  stop, and hunting Darts warp in until you fight.
- **Split combo**: when Cubes and Frames split, shoot both pieces within 1.6
  seconds for a combo bonus (50 x chain). Chain the combos within 4 seconds
  and the chain grows, up to x5.
- **Wave clear**: wave number x 100, plus an accuracy bonus for your hit
  rate (45% = 250, 60% = 500, 75% = 1000, needing at least 8 shots).
- **Rest beat**: a short pause after each clear shows the tally and warps to
  the next wave, whose intro previews what is coming and names any enemy you
  have not met before. You keep flying and nothing can hurt you.
- **Sectors**: every five waves form a named sector (THE VECTOR BELT, THE
  CYAN DRIFT, RUST NEBULA, ...) with its own colour theme. A letterboxed
  card names each new sector; clearing a sector's last wave pays a sector
  bonus (1000 x sector) and jumps through a 3D hyperspace tunnel (the stick
  leans it, fire skips it).
- **Motherships**: the fifth wave of every sector is a boss. Its core sits
  behind a shield until every orbiting pod is shot off (pods peel away as
  small enemies); then the core takes damage. Ramming a part costs a ship.
  Wave 4 on, part of each wave warps in later through gates.
- **Telegraphs**: aimed shooters show a closing red ring and a dashed aim
  line before they fire, so a shot is never a surprise.
- **Cinematic hits**: big kills punch the camera in, a boss kill or losing
  your last ship drops into brief slow motion, and on your last ship the
  screen tints red (LAST SHIP). All of it follows the shake/flicker toggle.
- **Modes**: left/right on PLAY picks **ENDLESS** (the classic run),
  **SCORE ATTACK** (two and a half minutes, plus 8 seconds per wave cleared;
  each ship lost costs 15 seconds; combos count double and each cleared wave
  adds its clear bonuses x your accuracy x 10; the clock stops between waves), **GAUNTLET** (waves 1-10 and two motherships, starting with one ship)
  or **BOSS RUSH** (the first four motherships back to back, starting with
  three ships). Each mode keeps
  its own high-score table.
- **Story**: a skippable vector intro plays before the first game each time
  the game is started (and in the attract loop). A run that wins its course
  or downs a mothership ends with a short epilogue scaled to how far you got
  (after the first one in a session, a run that only downed motherships gets
  it again for a new best).
- **Mission computer**: a faint instrument strip along the bottom shows the
  sector and its five wave pips (the mothership pip is a hexagon), threat
  pips, hostiles left and the mode's readout (hit rate, time left, course or
  mothership count). The shield gauge is a lattice bar. A new high score is
  signed on a console in front of the parked Kestrel.
- **Run debrief**: Game Over draws a vector card with accuracy, grazes, best
  chain, sector, time, waves cleared, motherships down and the hit-rate medal
  the wave tally already uses (MARKSMAN 45%, SHARPSHOOTER 60%, ACE 75%). Fire
  still continues to the ending or the high-score initials.
- **Gravity well**: wave 3 of sector 3 and later non-boss sectors can hold a
  faint wireframe singularity. It bends shots, enemies and the ship, capped
  well below thrust so a wave stays flyable.
- **Hit-stop**: a large Cube or Frame split, or a pod dying, holds the picture
  for two frames and brightens the beam. Simulation, timing and input keep
  running.
- **Tethered twins**: from wave 2 of sector 3, a pair of cyan wireframe bodies
  joined by a glowing line. Each takes two hits; shooting one spins the other
  faster around the line.
- **Apex mothership**: from sector 7 the boss is THE APEX and combines two
  earlier signature moves, both telegraphed. Apex hunting pods come one at a
  time.
- **Gold crate**: from wave 3, 4% of crates (rising to 8%) are gold and give an extra
  ship (or 5,000 points at the ship cap). A fuse ring around a fresh ship
  shows how long the respawn protection lasts.
- **Respawn**: a new ship waits for the centre to clear; after 2.5 seconds
  it comes in at the clearest spot instead, with longer protection if even
  that is crowded, and the protection does not run out while it still
  overlaps anything. After RESUME the field holds for a moment under READY.

| Action | Keyboard | Gamepad / Steam Deck |
| --- | --- | --- |
| Rotate | Left / Right, A / D | Left stick, D-pad |
| Thrust | Up, W | R2, RB, D-pad up, stick pushed straight up |
| Fire | Space, Ctrl | A, X |
| Shield | Down, S, Shift | B, L2, LB, D-pad down |
| Pause | Esc, P | Menu (Start) |
| Sound on/off | M | OPTIONS |
| Display (Vector / CRT Color TV / CRT B&W TV) | C (in menus) | Y (in menus), or OPTIONS |
| Shake and flicker on/off | F (in menus) | OPTIONS |
| Beam look (XY / flat) | | OPTIONS |
| Music and effects volume | | OPTIONS (music starts off; effects start at 8) |
| Fullscreen (remembered) | F11 | OPTIONS |
| Menus with a mouse | Wheel to choose, left button to select, right button for back | |
| Threat HUD (incoming-shot chevrons, aim brackets) on/off | | OPTIONS (on by default) |
| Steering: ROTATE (default) or POINT (the ship faces the stick) | | OPTIONS |

Every connected gamepad works at once (a docked Steam Deck with a pad
plugged in, say), and the CONTROLS screen and prompts name the buttons of
the pad pressed last: Xbox, PlayStation (CROSS, CIRCLE...), Switch or Steam
Deck. The left stick has a round dead zone; it thrusts only when pushed
within 45 degrees of straight up. The game pauses itself when the window
loses focus, is hidden or covered (the Steam overlay), when a pad is
unplugged, and after a suspend.

Settings live on the **OPTIONS** screen, from the title menu or the pause menu.

With **STEERING: POINT** the ship turns to face whichever stick is pushed
(on the Steam Deck the right trackpad works as the right stick) at the same
top turn speed as ROTATE; stick-up no longer thrusts, so thrust with R2, RB
or D-pad up. The **THREAT HUD** draws a chevron on a faint ring round the ship
for each hostile shot that will pass close within 0.9 s (red under 0.35 s),
and brackets with a lead diamond on whatever the nose points at.

Each sector's mothership has one signature move, always signalled at least
1.2 s ahead and named on its WARNING card: DREADNOUGHT VESTA reverses its
ring (arrows), HIVE OF KORR splits into two halves at half strength (a
crack), WARDEN NOX has a mirror image across the wrap that joins every other
volley (its own sight lines), THE OBSERVER sends a marked pod hunting (a red
ring and a dashed line, at most two at once), and SOLAR TYRANT warps to a
marked ring well clear of the ship. CARRIER ARGUS, the first, fights plain
with three pods.

Sound is fully synthesized (nothing is loaded) and starts **on** for new
settings files (a saved SOUND choice is kept). Effects start at volume 8.
The chip music starts **off** (volume 0); raise MUSIC on OPTIONS to turn
the score on. A saved music or effects volume is kept, including a music
volume from an earlier version that started at 6. The effects are low,
deep and short: booms and thumps built from sine and triangle bodies with
pitch drops and low-passed noise, with almost nothing above 4 kHz. Menus
play a soft low tick when the highlight moves, a deeper knock on select,
and a rising low tone on back. Effects are panned left/right by where they
happen on screen and pitch-shift (Doppler) with how fast the source moves
toward or away from the ship. Thrusting plays an engine drone and holding the
shield a hum that flares when it is hit. The music is a four-channel chip
score in the spirit of the Atari POKEY (pulse bass, square arpeggio, triangle
lead, polynomial-noise drums): every sector has its own key and chord
progression, the tempo and the busier channels and drums rise with the
threat, a mothership gets its own ostinato and the last ship an alarm motif.
Music and effects have separate volumes (0-10, saved). The picture is clean
vector by default. Optional CRT Color TV and CRT B&W TV filters are a
full-screen post-process (the same approach and parameters as Lunduke
Video's CRT shaders), applied to the already-drawn vector frame. No image
assets are added, so the 100% vector rule still holds. The choice is saved
with the other settings. The filter is tiled and multithreaded (a small worker
pool, no per-frame allocation) and costs about 2 ms at 1920x1080 on 8 cores;
`tests/crt_reference.cpp` keeps the original filter so a test can check the
fast one still matches it to within 3 levels.

Look: phosphor afterglow trails, screen shake and line debris on explosions,
impact sparks, a crackling shield when it runs low, a hyperspace starfield
between waves, subtle per-object intensity flicker, beam jitter and brighter
fast movers, and a colour-cycling title. For accessibility the **Shake /
flicker** option (F in the menus, or OPTIONS) turns off screen shake, flicker,
beam jitter, the crackle flashing and the CRT brightness flicker. The
afterglow stays because it is a fade, not a flash. The choice is saved.

Beam: the default **XY** beam look imitates a real vector monitor's single
beam. Long, fast spans draw thinner and dimmer, short strokes thicker and
hotter, and every corner and end point, where the beam stops for a moment,
gets a hot dot. **BEAM: FLAT** (OPTIONS, saved) draws even strokes. The
ship has an engine plume that grows with thrust, runs hotter with speed and
flares when you let go. Holding the shield shows a turning geodesic cage that
flashes when it is hit. When a Cube or Frame splits, its glowing core tears in
two and the halves fly into the pieces. Like a vector tube's spot-killer, a
score or lives readout that has not changed for a while dims slowly (and
breathes gently with motion effects on), then comes back to full brightness
when it changes. Lines are drawn in horizontal bands on the CRT worker pool,
so big frames stay well inside 60 fps.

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
- macOS: `packaging/macos/build-macos.sh` (native `.app` with bundled SDL3
  and cairo; zip in `build-macos/`). Run it for a milestone Mac build, not
  on every commit. See `packaging/macos/README.md`.

To regenerate the Windows icon from the vector ship model:

    meson compile -C build make-icon
    ./build/tools/make-icon data/windows/lunduke-space.ico

Scores and settings live in `~/.local/share/lunduke-space/` on Linux,
`%APPDATA%\lunduke-space\` on Windows, and
`~/Library/Application Support/lunduke-space/` on macOS.

## Licence

GPL-3.0-or-later; see `COPYING`. All shapes, names and the font are original
to Lunduke Space.

## Self-tests

The game binary has two headless self-test modes, used by `meson test` and
by the `windows-smoke` CI job: `LUNDUKE_SPACE_SMOKE=1` (draw title and play
frames, quit) and `LUNDUKE_SPACE_UI_TEST=1` (drive title, controls, play,
pause, game over, initials and high scores with scripted input). Neither
writes scores or settings. `LUNDUKE_SPACE_FPS=1` prints the frame rate, paint
time and skipped paints every five seconds.

Between the fixed 60 Hz logic steps the game is drawn posed between the last
two steps, so 120 and 144 Hz displays move smoothly; screens with nothing new
to show are not repainted. On displays above 2560x1600 (4K and up) the CRT
modes paint at half size (or less) and the GPU scales the picture up, which
keeps them at 60 fps; `LUNDUKE_SPACE_CRT_FULLRES=1` paints at full size.
