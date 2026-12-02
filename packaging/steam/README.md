# Steam Input layouts

These files give Steam an official controller layout for Lunduke Space that
matches the game's own pad controls. Like Lunduke City 2, the game does
**not** use the Steam Input API and does not link the Steamworks SDK. Steam
uses *gamepad emulation*: it turns any controller (Steam Deck, Steam
Controller, PlayStation, Switch Pro, generic pads) into an Xbox-style pad,
and the game reads that pad through SDL. The files are plain text data.

| File | What it is |
| --- | --- |
| `steam_input_manifest.vdf` | Action Manifest. Lists which layout each controller type loads. One legacy action set (`legacy_set 1`). |
| `lunduke_space_deck.vdf` | Steam Deck layout (`controller_neptune`), also used for the Steam Controller. |
| `lunduke_space_gamepad.vdf` | Layout for Xbox, PlayStation, Switch Pro and generic pads. |

## Controls

Each physical control sends the same Xbox control; the meaning comes from
`Controls::step_pad` and `Controls::event` in `src/main.cpp`.

| Control | In play | In menus |
| --- | --- | --- |
| Left stick / D-pad left-right | Rotate | Move |
| Left stick up, D-pad up, R2, RB | Thrust | Move up |
| A, X | Fire | Confirm (A) |
| B, L2, LB, D-pad down | Shield | Back (B) |
| Menu (Start) | Pause | Confirm |
| Y | Cycle display (Vector / CRT Color TV / CRT B&W TV) | Cycle display |
| View (Back) | | Back |
| Right stick, Deck right trackpad | Point-to-steer (with STEERING: POINT) | |
| Deck left trackpad click | D-pad | D-pad |

OPTIONS > STEERING picks the scheme. ROTATE (the default) is the table
above. POINT turns the ship to face whichever stick is pushed (on the Deck the
right trackpad acts as the right stick), at the same top turn speed; stick-up
no longer thrusts, so thrust is R2, RB or D-pad up.

`tests/steam_input_test.py` checks the files parse and that the manifest
points at layouts that exist.
