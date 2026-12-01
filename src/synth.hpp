// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Tiny synthesizer for the optional beeps. Sound starts muted; nothing is
// opened until the player turns it on. Samples are generated, not loaded.

#pragma once

#include "game.hpp"

#include <mutex>
#include <vector>

namespace space {

enum class Wave { Square, Triangle, Noise };

struct Voice {
    Wave wave = Wave::Square;
    double f0 = 440, f1 = 440;  // frequency sweep, Hz
    double dur = 0.1;           // seconds
    double vol = 0.2;
    double delay = 0.0;         // seconds before it starts
    double t = 0.0;
    double phase = 0.0;
    uint32_t noise = 0x1234567u;
    double hold = 0.0;          // noise sample-and-hold
};

class Synth {
public:
    explicit Synth(int rate = 44100) : rate_(rate) {}
    void trigger(Event e);
    void add(const Voice &v);
    // Mix n mono float samples (thread safe against trigger()).
    void render(float *out, int n);
    size_t active() const;
    int rate() const { return rate_; }

private:
    int rate_;
    mutable std::mutex mu_;
    std::vector<Voice> voices_;
};

}  // namespace space
