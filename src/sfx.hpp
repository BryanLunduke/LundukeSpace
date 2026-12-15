// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// The deep sound-effect set: low, rich, short sounds built in code (no
// assets). Sine and triangle bodies at about 30-330 Hz with pitch drops,
// low-passed noise for texture, soft saturation for warmth and a gentle
// low-pass so almost nothing sits above 4 kHz. Each effect is rendered once
// into a mono buffer (cached), then played back by the Synth with its pan,
// Doppler pitch and distance gain.

#pragma once

#include "game.hpp"

#include <vector>

namespace space {

// Menu cues are not game events; the App raises them while in menus.
enum class MenuCue { Move, Select, Back };

// The rendered mono samples of a game event's effect (44100 Hz).
const std::vector<float> &sfx_samples(Event e);
// The rendered mono samples of a menu cue.
const std::vector<float> &sfx_samples(MenuCue c);

inline constexpr int kSfxRate = 44100;

}  // namespace space
