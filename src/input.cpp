// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "input.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace space {

const char *pad_kind_name(PadKind k)
{
    switch (k) {
    case PadKind::Xbox: return "XBOX";
    case PadKind::PlayStation: return "PLAYSTATION";
    case PadKind::Switch: return "SWITCH";
    case PadKind::SteamDeck: return "STEAM DECK";
    case PadKind::Generic: break;
    }
    return "GAMEPAD";
}

const char *button_label(PadKind k, PadButton b)
{
    // Positions follow SDL: South is the bottom face button, and so on.
    static const char *const xbox[] = {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "MENU", "VIEW"};
    static const char *const ps[] = {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L1", "R1", "L2", "R2", "OPTIONS", "CREATE"};
    static const char *const sw[] = {"B", "A", "Y", "X", "L", "R", "ZL", "ZR", "PLUS", "MINUS"};
    static const char *const deck[] = {"A", "B", "X", "Y", "L1", "R1", "L2", "R2", "MENU", "VIEW"};
    const int i = int(b);
    switch (k) {
    case PadKind::PlayStation: return ps[i];
    case PadKind::Switch: return sw[i];
    case PadKind::SteamDeck: return deck[i];
    case PadKind::Xbox:
    case PadKind::Generic: break;
    }
    return xbox[i];
}

double stick_turn(double lx, double ly)
{
    const double m = std::hypot(lx, ly);
    if (m <= kStickDeadzone) return 0.0;
    const double lin = std::min(1.0, (m - kStickDeadzone) / (1.0 - kStickDeadzone));
    // Response curve (C3): rises faster just past the dead zone, so fine aiming
    // needs only a light push, and still reaches full turn at full deflection.
    const double out = std::pow(lin, kStickCurve);
    return std::clamp(lx / m * out, -1.0, 1.0);
}

bool stick_thrust(double lx, double ly)
{
    if (ly >= -kStickThrust) return false;
    return std::fabs(lx) <= -ly * std::tan(kStickThrustCone);
}

int stick_menu_dir(double lx, double ly)
{
    if (std::hypot(lx, ly) < 0.6) return 0;
    if (std::fabs(ly) >= std::fabs(lx)) return ly < 0 ? -1 : 1;
    return lx < 0 ? -2 : 2;
}

void strongest_stick(const std::vector<RawPad> &pads, double *lx, double *ly)
{
    double best = -1;
    *lx = *ly = 0;
    for (const auto &p : pads) {
        const double m = std::hypot(p.lx, p.ly);
        if (m > best) {
            best = m;
            *lx = p.lx;
            *ly = p.ly;
        }
    }
}

double stick_heading(double x, double y)
{
    if (std::hypot(x, y) <= kStickDeadzone) return std::numeric_limits<double>::quiet_NaN();
    return std::atan2(y, x);
}

Input merge_pads(const std::vector<RawPad> &pads, Input keyboard, bool point)
{
    Input in = keyboard;
    double lx = 0, ly = 0;
    strongest_stick(pads, &lx, &ly);
    double turn = in.turn + stick_turn(lx, ly);
    if (point) {
        // Point-to-steer: the stick pushed furthest, left or right (or the Deck's
        // right trackpad, which Steam sends as the right stick), sets the heading.
        double best = kStickDeadzone, hx = 0, hy = 0;
        for (const auto &p : pads) {
            const double ml = std::hypot(p.lx, p.ly), mr = std::hypot(p.rx, p.ry);
            if (ml > best) { best = ml; hx = p.lx; hy = p.ly; }
            if (mr > best) { best = mr; hx = p.rx; hy = p.ry; }
        }
        if (best > kStickDeadzone) in.steer = stick_heading(hx, hy);
    }
    bool dl = false, dr = false;
    for (const auto &p : pads) {
        dl = dl || p.dleft;
        dr = dr || p.dright;
        in.thrust = in.thrust || p.rt > kTriggerOn || p.rb || p.dup;
        in.fire = in.fire || p.south || p.west;
        in.shield = in.shield || p.lt > kTriggerOn || p.east || p.lb || p.ddown;
    }
    if (dl) turn -= 1;
    if (dr) turn += 1;
    if (!point) in.thrust = in.thrust || stick_thrust(lx, ly);
    in.turn = std::clamp(turn, -1.0, 1.0);
    return in;
}

std::vector<ControlRow> control_rows(PadKind k, bool point)
{
    auto b = [k](PadButton x) { return std::string(button_label(k, x)); };
    const std::string thrust = b(PadButton::RightTrigger) + " / " + b(PadButton::RightShoulder) + " / D-PAD UP";
    if (point) {
        // STEERING: POINT. The stick sets the heading; thrust is on the buttons only.
        return {
            {"STEER", "LEFT RIGHT / A D", k == PadKind::SteamDeck ? "POINT STICK / RIGHT PAD" : "POINT EITHER STICK"},
            {"THRUST", "UP / W", thrust},
            {"FIRE", "SPACE / CTRL", b(PadButton::South) + " / " + b(PadButton::West)},
            {"SHIELD", "DOWN / S / SHIFT", b(PadButton::East) + " / " + b(PadButton::LeftTrigger) + " / " + b(PadButton::LeftShoulder) + " / D-PAD DOWN"},
            {"PAUSE", "ESC / P", b(PadButton::Start)},
            {"SOUND", "M", "IN OPTIONS"},
            {"DISPLAY", "C (IN MENUS)", b(PadButton::North) + " (IN MENUS)"},
            {"STEERING", "IN OPTIONS", "IN OPTIONS"},
            {"FULLSCREEN", "F11", "IN OPTIONS"},
        };
    }
    return {
        {"ROTATE", "LEFT RIGHT / A D", "STICK / D-PAD"},
        {"THRUST", "UP / W", thrust + " / STICK UP"},
        {"FIRE", "SPACE / CTRL", b(PadButton::South) + " / " + b(PadButton::West)},
        {"SHIELD", "DOWN / S / SHIFT", b(PadButton::East) + " / " + b(PadButton::LeftTrigger) + " / " + b(PadButton::LeftShoulder) + " / D-PAD DOWN"},
        {"PAUSE", "ESC / P", b(PadButton::Start)},
        {"SOUND", "M", "IN OPTIONS"},
        {"DISPLAY", "C (IN MENUS)", b(PadButton::North) + " (IN MENUS)"},
        {"SHAKE/FLICKER", "F (IN MENUS)", "IN OPTIONS"},
        {"FULLSCREEN", "F11", "IN OPTIONS"},
    };
}

int FramePacer::advance(double dt)
{
    stalled_ = false;
    if (!(dt >= 0.0)) dt = 0.0;
    if (dt > kStallGap) {
        // Coming back from a suspend or a long stall: no burst of unseen play.
        acc_ = 0.0;
        stalled_ = true;
        locked_ = false;
        seen_ = 0;
        return 0;
    }
    avg_ = seen_ == 0 ? dt : avg_ + (dt - avg_) * 0.1;
    ++seen_;
    const double whole = std::round(avg_ / kStep);
    const bool steady = seen_ >= 8 && whole >= 1.0 && whole <= 4.0 && std::fabs(avg_ - whole * kStep) < kLockTolerance;
    if (steady && std::fabs(dt - whole * kStep) < kLockHitch) {
        locked_ = true;
        acc_ = 0.0;
        return int(whole);
    }
    locked_ = false;
    acc_ += dt;
    int n = 0;
    while (acc_ >= kStep && n < kMaxStepsPerFrame) {
        acc_ -= kStep;
        ++n;
    }
    if (acc_ >= kStep) acc_ = std::fmod(acc_, kStep);  // too slow to keep up: drop the backlog
    return n;
}

}  // namespace space
