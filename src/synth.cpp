// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "synth.hpp"

#include <algorithm>
#include <cmath>

namespace space {

void Synth::add(const Voice &v)
{
    std::lock_guard<std::mutex> lock(mu_);
    if (voices_.size() < 24) voices_.push_back(v);
}

void Synth::trigger(Event e)
{
    auto v = [](Wave w, double f0, double f1, double dur, double vol, double delay = 0.0) {
        Voice x;
        x.wave = w;
        x.f0 = f0;
        x.f1 = f1;
        x.dur = dur;
        x.vol = vol;
        x.delay = delay;
        return x;
    };
    switch (e) {
    case Event::PlayerShot: add(v(Wave::Square, 1100, 420, 0.07, 0.10)); break;
    case Event::EnemyShot: add(v(Wave::Square, 260, 620, 0.12, 0.10)); break;
    case Event::HitSmall: add(v(Wave::Noise, 2400, 900, 0.16, 0.22)); break;
    case Event::HitLarge: add(v(Wave::Noise, 1300, 300, 0.34, 0.28)); break;
    case Event::ShipLost:
        add(v(Wave::Noise, 900, 120, 0.9, 0.32));
        add(v(Wave::Square, 220, 40, 0.7, 0.10));
        break;
    case Event::ExtraLife:
        for (int i = 0; i < 4; ++i) add(v(Wave::Triangle, 660 * (1 + i * 0.25), 660 * (1 + i * 0.25), 0.09, 0.22, i * 0.09));
        break;
    case Event::WaveStart: add(v(Wave::Triangle, 220, 440, 0.3, 0.2)); break;
    case Event::WaveClear: add(v(Wave::Triangle, 440, 880, 0.25, 0.2)); break;
    case Event::ShieldBump: add(v(Wave::Triangle, 160, 120, 0.08, 0.2)); break;
    case Event::CrateCaught: add(v(Wave::Square, 520, 1040, 0.2, 0.12)); break;
    case Event::Graze: add(v(Wave::Triangle, 900, 1300, 0.05, 0.10)); break;
    case Event::Combo:
        add(v(Wave::Square, 660, 990, 0.08, 0.12));
        add(v(Wave::Square, 990, 1320, 0.1, 0.12, 0.08));
        break;
    case Event::BossShield: add(v(Wave::Triangle, 1400, 1800, 0.05, 0.08)); break;
    case Event::PodDown:
        add(v(Wave::Noise, 1600, 200, 0.5, 0.28));
        add(v(Wave::Square, 330, 110, 0.3, 0.1));
        break;
    case Event::BossDown:
        add(v(Wave::Noise, 1200, 60, 2.2, 0.34));
        add(v(Wave::Square, 160, 30, 1.6, 0.12));
        add(v(Wave::Triangle, 440, 55, 1.8, 0.16, 0.2));
        break;
    case Event::WarpIn: add(v(Wave::Triangle, 1800, 300, 0.5, 0.1)); break;
    case Event::Charge: add(v(Wave::Square, 140, 520, 0.7, 0.06)); break;
    case Event::RedAlert:
        for (int i = 0; i < 3; ++i) add(v(Wave::Square, 880, 660, 0.14, 0.1, i * 0.22));
        break;
    case Event::TunnelStart:
        add(v(Wave::Noise, 300, 2400, 1.6, 0.12));
        add(v(Wave::Triangle, 110, 880, 1.8, 0.14));
        break;
    case Event::Bonus:
        add(v(Wave::Triangle, 660, 1320, 0.18, 0.16));
        add(v(Wave::Triangle, 880, 1760, 0.2, 0.14, 0.12));
        break;
    }
}

size_t Synth::active() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return voices_.size();
}

void Synth::render(float *out, int n)
{
    std::lock_guard<std::mutex> lock(mu_);
    const double dt = 1.0 / rate_;
    for (int i = 0; i < n; ++i) out[i] = 0.0f;
    for (auto &v : voices_) {
        for (int i = 0; i < n; ++i) {
            if (v.delay > 0) {
                v.delay -= dt;
                continue;
            }
            if (v.t >= v.dur) break;
            const double k = v.t / v.dur;
            const double f = v.f0 + (v.f1 - v.f0) * k;
            v.phase += f * dt;
            double s = 0.0;
            if (v.wave == Wave::Square) {
                s = std::fmod(v.phase, 1.0) < 0.5 ? 1.0 : -1.0;
            } else if (v.wave == Wave::Triangle) {
                const double p = std::fmod(v.phase, 1.0);
                s = p < 0.5 ? 4 * p - 1 : 3 - 4 * p;
            } else {
                if (v.phase >= 1.0) {
                    v.phase -= std::floor(v.phase);
                    v.noise ^= v.noise << 13;
                    v.noise ^= v.noise >> 17;
                    v.noise ^= v.noise << 5;
                    v.hold = (v.noise & 0xffff) / 32767.5 - 1.0;
                }
                s = v.hold;
            }
            const double env = (1.0 - k) * std::min(1.0, v.t * 400.0);
            out[i] += float(s * env * v.vol);
            v.t += dt;
        }
    }
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(), [](const Voice &v) { return v.delay <= 0 && v.t >= v.dur; }),
                  voices_.end());
    for (int i = 0; i < n; ++i) out[i] = std::clamp(out[i], -0.9f, 0.9f);
}

}  // namespace space
