// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Gamepad mapping, button names and frame pacing, kept free of SDL so the
// tests can drive them. main.cpp reads SDL's gamepads into RawPad and
// feeds the real clock to FramePacer.

#pragma once

#include "game.hpp"

#include <string>
#include <vector>

namespace space {

// Which face-button names to show. SteamDeck is picked when the game runs
// on a Deck (SteamDeck=1), whatever Steam Input reports the pad as.
enum class PadKind { Generic, Xbox, PlayStation, Switch, SteamDeck };
const char *pad_kind_name(PadKind k);  // "GAMEPAD", "XBOX", "PLAYSTATION", "SWITCH", "STEAM DECK"

enum class PadButton { South, East, West, North, LeftShoulder, RightShoulder, LeftTrigger, RightTrigger, Start, Back };
// The label printed on that button for the pad kind ("A", "CROSS", "L1", "MENU"...).
const char *button_label(PadKind k, PadButton b);

// One gamepad's state for a logic step (axes -1..1, triggers 0..1).
struct RawPad {
    double lx = 0, ly = 0, lt = 0, rt = 0;
    double rx = 0, ry = 0;  // right stick (on the Deck, also the right trackpad: see packaging/steam)
    bool south = false, east = false, west = false, north = false;
    bool lb = false, rb = false;
    bool dup = false, ddown = false, dleft = false, dright = false;
};

// Left stick: a round dead zone (no diagonal bias), rescaled so turning
// starts from zero at its edge.
inline constexpr double kStickDeadzone = 0.25;
inline constexpr double kStickCurve = 0.65;     // stick turn response exponent past the dead zone (C3)
// Stick-up thrust needs a firm push inside a cone around straight up, so a
// diagonal turn does not also thrust.
inline constexpr double kStickThrust = 0.6;
inline constexpr double kStickThrustCone = 0.7853981633974483;  // 45 degrees (was 30: thrusting halved the turn)
inline constexpr double kTriggerOn = 0.35;
double stick_turn(double lx, double ly);
bool stick_thrust(double lx, double ly);
// Menu direction from the stick: -1 up, 1 down, -2 left, 2 right, 0 none.
int stick_menu_dir(double lx, double ly);

// Held game input from every connected pad together (buttons OR'd, the
// strongest stick wins) on top of the keyboard's.
// point: OPTIONS > STEERING: POINT. Either stick (or the Deck's right trackpad)
// then sets the heading to turn toward (Input::steer) and no longer thrusts.
Input merge_pads(const std::vector<RawPad> &pads, Input keyboard, bool point = false);
// The heading a stick points at (screen up is -pi/2), or NaN inside the deadzone.
double stick_heading(double x, double y);
// The strongest left stick of all pads (for menus).
void strongest_stick(const std::vector<RawPad> &pads, double *lx, double *ly);

// The CONTROLS screen rows for a pad kind.
struct ControlRow {
    std::string what, keys, pad;
};
std::vector<ControlRow> control_rows(PadKind k, bool point = false);

// Fixed-step pacing for the frame loop. Each frame passes the real seconds
// since the last one; advance() says how many logic steps to run. A gap
// longer than kStallGap (suspend, the Steam overlay, a long hitch) runs no
// catch-up at all and reports stalled(), so the caller can pause the game.
// alpha() is how far real time is past the last step, 0..1, for drawing
// between the last two steps.
inline constexpr double kStallGap = 0.25;
inline constexpr int kMaxStepsPerFrame = 8;
//
// Vsync lock: on a display that refreshes at (or very near) 60 Hz, or 30, the
// frames come a whole number of steps apart. Once the average frame time sits
// within kLockTolerance of that, each frame runs exactly that many steps
// (snapped: no 0/1/2-step stutter from timer noise) and locked() is true, so
// the caller draws the newest step as is (no blend, no added frame of lag).
// A frame far off (a hitch) drops the lock and the accumulator takes over.
inline constexpr double kLockTolerance = 0.00025;  // seconds, on the average frame time
inline constexpr double kLockHitch = 0.002;        // seconds, on a single frame
class FramePacer {
public:
    int advance(double dt);
    bool stalled() const { return stalled_; }
    bool locked() const { return locked_; }
    double alpha() const { return locked_ ? 1.0 : acc_ / kStep; }

private:
    double acc_ = 0.0;
    double avg_ = 0.0;  // smoothed frame time
    int seen_ = 0;
    bool stalled_ = false;
    bool locked_ = false;
};

}  // namespace space
