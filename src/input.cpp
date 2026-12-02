// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "input.hpp"

#include <algorithm>
#include <cmath>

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
    const double k = std::min(1.0, (m - kStickDeadzone) / (1.0 - kStickDeadzone)) / m;
    return std::clamp(lx * k, -1.0, 1.0);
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

Input merge_pads(const std::vector<RawPad> &pads, Input keyboard)
{
    Input in = keyboard;
    double lx = 0, ly = 0;
    strongest_stick(pads, &lx, &ly);
    double turn = in.turn + stick_turn(lx, ly);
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
    in.thrust = in.thrust || stick_thrust(lx, ly);
    in.turn = std::clamp(turn, -1.0, 1.0);
    return in;
}

std::vector<ControlRow> control_rows(PadKind k)
{
    auto b = [k](PadButton x) { return std::string(button_label(k, x)); };
    return {
        {"ROTATE", "LEFT RIGHT / A D", "STICK / D-PAD"},
        {"THRUST", "UP / W", b(PadButton::RightTrigger) + " / " + b(PadButton::RightShoulder) + " / D-PAD UP / STICK UP"},
        {"FIRE", "SPACE / CTRL", b(PadButton::South) + " / " + b(PadButton::West)},
        {"SHIELD", "DOWN / S / SHIFT", b(PadButton::East) + " / " + b(PadButton::LeftTrigger) + " / " + b(PadButton::LeftShoulder) + " / D-PAD DOWN"},
        {"PAUSE", "ESC / P", b(PadButton::Start)},
        {"SOUND", "M", "IN OPTIONS"},
        {"DISPLAY", "C (IN MENUS)", b(PadButton::North) + " (IN MENUS)"},
        {"SHAKE/FLICKER", "F", "IN OPTIONS"},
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
        return 0;
    }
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
