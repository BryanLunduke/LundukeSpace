// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "sfx.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>

namespace space {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSR = kSfxRate;

// Small deterministic noise source, so every run renders the same sounds.
struct SfxRng {
    uint32_t s;
    explicit SfxRng(uint32_t seed) : s(seed ? seed : 1u) {}
    uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    double uniform() { return next() / 4294967296.0; }
    double normal()
    {
        const double u1 = std::max(1e-12, uniform()), u2 = uniform();
        return std::sqrt(-2.0 * std::log(u1)) * std::cos(2 * kPi * u2);
    }
};

using Buf = std::vector<double>;

size_t len_of(double dur) { return size_t(std::lround(dur * kSR)); }

// Second-order section, transposed direct form II.
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1 = 0, z2 = 0;
    double run(double x)
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

Biquad lowpass(double fc, double q = 0.7071)
{
    Biquad bq;
    const double w = 2 * kPi * std::clamp(fc, 10.0, 0.45 * kSR) / kSR;
    const double al = std::sin(w) / (2 * q), c = std::cos(w);
    const double a0 = 1 + al;
    bq.b0 = (1 - c) / 2 / a0;
    bq.b1 = (1 - c) / a0;
    bq.b2 = bq.b0;
    bq.a1 = -2 * c / a0;
    bq.a2 = (1 - al) / a0;
    return bq;
}

Biquad highpass(double fc, double q = 0.7071)
{
    Biquad bq;
    const double w = 2 * kPi * std::clamp(fc, 5.0, 0.45 * kSR) / kSR;
    const double al = std::sin(w) / (2 * q), c = std::cos(w);
    const double a0 = 1 + al;
    bq.b0 = (1 + c) / 2 / a0;
    bq.b1 = -(1 + c) / a0;
    bq.b2 = bq.b0;
    bq.a1 = -2 * c / a0;
    bq.a2 = (1 - al) / a0;
    return bq;
}

void apply(Buf &x, Biquad bq)
{
    for (double &v : x) v = bq.run(v);
}

// Envelope: linear attack, exponential decay, 12 ms fade at the end.
Buf env_ad(double dur, double attack, double decay, double curve)
{
    Buf e(len_of(dur));
    for (size_t i = 0; i < e.size(); ++i) {
        const double t = i / kSR;
        const double a = std::clamp(t / std::max(attack, 1e-5), 0.0, 1.0);
        e[i] = a * std::exp(-curve * t / decay);
    }
    const size_t tail = size_t(0.012 * kSR);
    if (e.size() > tail)
        for (size_t k = 0; k < tail; ++k) e[e.size() - tail + k] *= 1.0 - double(k) / double(tail - 1);
    return e;
}

// Phase of a tone gliding from f0 to f1 (curve > 0 falls fast then settles).
Buf sweep_phase(double f0, double f1, double dur, double curve)
{
    const size_t n = len_of(dur);
    Buf ph(n);
    const double k0 = std::exp(-curve);
    double acc = 0;
    for (size_t i = 0; i < n; ++i) {
        const double t = i / kSR;
        const double k = std::exp(-curve * t / dur);
        const double f = f1 + (f0 - f1) * (k - k0) / (1 - k0);
        acc += f / kSR;
        ph[i] = 2 * kPi * acc;
    }
    return ph;
}

enum class Body { Sine, Tri };

double shape(Body b, double ph)
{
    return b == Body::Sine ? std::sin(ph) : (2 / kPi) * std::asin(std::sin(ph));
}

// A pitch-swept body with an attack/decay envelope.
Buf body(double dur, double f0, double f1, double attack = 0.003, double curve = 4.0, Body kind = Body::Sine,
         double decay = -1.0, double sweep_curve = 3.0)
{
    const Buf ph = sweep_phase(f0, f1, dur, sweep_curve);
    const Buf e = env_ad(dur, attack, decay < 0 ? dur : decay, curve);
    Buf x(ph.size());
    for (size_t i = 0; i < x.size(); ++i) x[i] = shape(kind, ph[i]) * e[i];
    return x;
}

// A steady low note with a little second harmonic.
Buf low_note(double f, double d, double attack = 0.006, double curve = 4.0, Body kind = Body::Tri)
{
    Buf x(len_of(d));
    const Buf e = env_ad(d, attack, d, curve);
    for (size_t i = 0; i < x.size(); ++i) {
        const double ph = 2 * kPi * f * i / kSR;
        x[i] = (shape(kind, ph) + 0.25 * std::sin(2 * ph)) * e[i];
    }
    return x;
}

Buf noise(double dur, SfxRng &r)
{
    Buf x(len_of(dur));
    for (double &v : x) v = r.normal();
    return x;
}

// Noise low-passed with a cutoff that glides from cut0 to cut1.
Buf lp_noise_sweep(double dur, double cut0, double cut1, SfxRng &r)
{
    Buf x = noise(dur, r);
    Biquad bq;
    for (size_t i = 0; i < x.size(); ++i) {
        const double frac = double(i) / double(std::max<size_t>(1, x.size()));
        if (i % 32 == 0) {
            Biquad n = lowpass(cut0 * std::pow(cut1 / cut0, frac), 0.8);
            n.z1 = bq.z1;
            n.z2 = bq.z2;
            bq = n;
        }
        x[i] = bq.run(x[i]);
    }
    return x;
}

void add_into(Buf &dst, const Buf &src, double gain = 1.0)
{
    if (dst.size() < src.size()) dst.resize(src.size(), 0.0);
    for (size_t i = 0; i < src.size(); ++i) dst[i] += gain * src[i];
}

void place(Buf &dst, const Buf &src, double at, double gain = 1.0)
{
    const size_t i0 = size_t(std::lround(at * kSR));
    if (dst.size() < i0 + src.size()) dst.resize(i0 + src.size(), 0.0);
    for (size_t i = 0; i < src.size(); ++i) dst[i0 + i] += gain * src[i];
}

Buf scaled(Buf x, const Buf &e, double gain = 1.0)
{
    x.resize(std::min(x.size(), e.size()));
    for (size_t i = 0; i < x.size(); ++i) x[i] *= gain * e[i];
    return x;
}

double peak_of(const Buf &x)
{
    double p = 0;
    for (double v : x) p = std::max(p, std::fabs(v));
    return p;
}

// Remove DC, gentle high-pass and low-pass, soft saturation, normalise peak.
std::vector<float> finish(Buf x, double peak_db = -3.0, double lo = 28, double hi = 3200, double drive = 1.6)
{
    if (x.empty()) return {};
    double mean = 0;
    for (double v : x) mean += v;
    mean /= double(x.size());
    for (double &v : x) v -= mean;
    apply(x, highpass(lo));
    apply(x, lowpass(hi));
    const double p0 = std::max(peak_of(x), 1e-9);
    for (double &v : x) v = std::tanh(drive * v / p0) / std::tanh(drive);
    apply(x, lowpass(hi * 1.15));
    const double p1 = std::max(peak_of(x), 1e-9);
    const double g = std::pow(10.0, peak_db / 20.0) / p1;
    std::vector<float> out(x.size());
    for (size_t i = 0; i < x.size(); ++i) out[i] = float(x[i] * g);
    const size_t f = std::min<size_t>(size_t(0.002 * kSR), out.size() / 2);
    for (size_t k = 0; k < f; ++k) {
        out[k] *= float(double(k) / double(f));
        out[out.size() - 1 - k] *= float(double(k) / double(f));
    }
    return out;
}

// ---------------- the sounds ----------------

std::vector<float> player_shot(SfxRng &r)
{
    const double d = 0.13;
    Buf x = body(d, 260, 95, 0.0015, 5.5, Body::Tri, -1, 4.0);
    add_into(x, body(d, 120, 60, 0.002, 5.0), 0.6);
    Buf n = noise(d, r);
    apply(n, lowpass(1400));
    apply(n, highpass(150));
    add_into(x, scaled(n, env_ad(d, 0.001, 0.025, 5), 0.25));
    return finish(x, -3.0, 28, 2600, 2.2);
}

std::vector<float> enemy_shot(SfxRng &r)
{
    const double d = 0.16;
    Buf x = body(d, 170, 70, 0.003, 4.5, Body::Tri);
    for (double &v : x) v *= 0.9;
    Buf n = noise(d, r);
    apply(n, lowpass(900));
    apply(n, highpass(120));
    add_into(x, scaled(n, env_ad(d, 0.002, 0.05, 5), 0.35));
    return finish(x, -3.0, 28, 2200, 1.8);
}

std::vector<float> enemy_hit(SfxRng &r)
{
    const double d = 0.11;
    Buf x = body(d, 190, 90, 0.001, 6.0, Body::Tri);
    Buf n = noise(d, r);
    apply(n, lowpass(1800));
    apply(n, highpass(300));
    add_into(x, scaled(n, env_ad(d, 0.0008, 0.02, 6), 0.45));
    return finish(x, -3.0, 28, 2800, 2.4);
}

std::vector<float> explosion(bool large, SfxRng &r)
{
    const double d = large ? 0.70 : 0.38;
    const double f0 = large ? 120 : 150, f1 = large ? 40 : 52;
    const double cut0 = large ? 1300 : 1500, cut1 = large ? 120 : 180;
    const double dec = large ? 0.55 : 0.30;
    Buf x = body(d, f0, f1, 0.002, 4.0, Body::Sine, dec, 3.5);
    add_into(x, body(d, f0 * 2.0, f1 * 1.8, 0.002, 5.0, Body::Tri, dec * 0.6), 0.35);
    add_into(x, scaled(lp_noise_sweep(d, cut0, cut1, r), env_ad(d, 0.0015, dec * 0.8, 4.5)), large ? 0.85 : 0.75);
    if (large) {
        place(x, body(0.45, 80, 36, 0.004, 3.5, Body::Sine, 0.4), 0.09, 0.55);
        place(x, body(0.12, 110, 60, 0.002, 5), 0.16, 0.25);
        place(x, body(0.12, 110, 60, 0.002, 5), 0.27, 0.18);
    }
    return finish(x, -3.0, 28, 2400, 2.0);
}

std::vector<float> player_death(SfxRng &r)
{
    const double d = 1.25;
    Buf x = body(d, 110, 32, 0.003, 3.2, Body::Sine, 1.1, 2.5);
    add_into(x, body(d, 165, 48, 0.003, 4.0, Body::Tri, 0.7), 0.4);
    add_into(x, scaled(lp_noise_sweep(d, 1600, 90, r), env_ad(d, 0.002, 0.9, 3.5)), 0.9);
    const double ats[] = {0.22, 0.41, 0.63}, gs[] = {0.45, 0.35, 0.25};
    for (int i = 0; i < 3; ++i) {
        place(x, body(0.3, 90, 38, 0.003, 4), ats[i], gs[i]);
        place(x, scaled(lp_noise_sweep(0.25, 900, 150, r), env_ad(0.25, 0.002, 0.2, 4)), ats[i], gs[i] * 0.6);
    }
    return finish(x, -3.0, 28, 2200, 2.0);
}

std::vector<float> shield_bump(SfxRng &r)
{
    const double d = 0.22;
    Buf x = body(d, 140, 85, 0.002, 4.5);
    const Buf e = env_ad(d, 0.002, 0.16, 4);
    for (size_t i = 0; i < x.size(); ++i) {
        const double t = i / kSR;
        x[i] += 0.45 * (std::sin(2 * kPi * 196 * t) + std::sin(2 * kPi * 233 * t)) * e[i];
    }
    Buf n = noise(d, r);
    apply(n, lowpass(1200));
    apply(n, highpass(200));
    add_into(x, scaled(n, env_ad(d, 0.001, 0.03, 5), 0.3));
    return finish(x, -3.0, 28, 2200, 1.8);
}

std::vector<float> graze(SfxRng &r)
{
    const double d = 0.14;
    Buf x = body(d, 330, 150, 0.004, 4.5, Body::Sine, -1, 3);
    add_into(x, scaled(lp_noise_sweep(d, 1800, 400, r), env_ad(d, 0.01, 0.09, 3), 0.5));
    return finish(x, -6.0, 28, 2400, 1.4);
}

std::vector<float> extra_life()
{
    Buf x;
    const double fs[] = {110.0, 138.6, 164.8, 220.0};
    for (int i = 0; i < 4; ++i) {
        place(x, low_note(fs[i], i < 3 ? 0.28 : 0.45, 0.005, 3.5), i * 0.1);
        place(x, low_note(fs[i] / 2, 0.3, 0.005, 3.5, Body::Sine), i * 0.1, 0.6);
    }
    x.resize(len_of(0.75), 0.0);
    return finish(x, -3.0, 28, 2000, 1.6);
}

std::vector<float> life_banked()
{
    // An extra ship paid as points: three rising low notes, then a low "coin".
    Buf x;
    const double fs[] = {110.0, 138.6, 164.8};
    for (int i = 0; i < 3; ++i) place(x, low_note(fs[i], 0.26, 0.005, 3.5), i * 0.09);
    place(x, low_note(220.0, 0.22, 0.003, 4.0), 0.28);
    place(x, low_note(293.7, 0.3, 0.003, 3.5), 0.34, 0.8);
    return finish(x, -3.0, 28, 2200, 1.6);
}

std::vector<float> crate()
{
    Buf x;
    place(x, body(0.16, 150, 80, 0.002, 5, Body::Tri), 0);
    place(x, low_note(196.0, 0.22, 0.004, 4), 0.08);
    x.resize(std::max(x.size(), len_of(0.32)), 0.0);
    return finish(x, -3.0, 28, 2000, 1.8);
}

std::vector<float> wave_start()
{
    Buf x;
    place(x, body(0.35, 55, 110, 0.01, 3.0, Body::Sine, -1, -2.5), 0);
    place(x, low_note(146.8, 0.3, 0.006, 3.5), 0.25);
    x.resize(std::max(x.size(), len_of(0.6)), 0.0);
    return finish(x, -3.0, 28, 2000, 1.7);
}

std::vector<float> wave_clear()
{
    Buf x;
    const double fs[] = {98.0, 123.5, 146.8};
    for (int i = 0; i < 3; ++i) {
        place(x, low_note(fs[i], i < 2 ? 0.35 : 0.55, 0.006, 3.2), i * 0.14);
        place(x, low_note(fs[i] / 2, 0.4, 0.006, 3.0, Body::Sine), i * 0.14, 0.7);
    }
    x.resize(std::max(x.size(), len_of(0.85)), 0.0);
    return finish(x, -3.0, 28, 2000, 1.6);
}

std::vector<float> boss_down(SfxRng &r)
{
    const double d = 1.9;
    Buf x = body(d, 100, 28, 0.003, 2.6, Body::Sine, 1.7, 2.2);
    add_into(x, body(d, 150, 42, 0.003, 3.2, Body::Tri, 1.2), 0.35);
    add_into(x, scaled(lp_noise_sweep(d, 1500, 70, r), env_ad(d, 0.002, 1.5, 2.8)), 1.0);
    const double ats[] = {0.25, 0.48, 0.75, 1.05, 1.35}, gs[] = {0.6, 0.5, 0.42, 0.32, 0.22};
    for (int i = 0; i < 5; ++i) {
        place(x, body(0.4, 85, 34, 0.003, 3.5), ats[i], gs[i]);
        place(x, scaled(lp_noise_sweep(0.35, 800, 120, r), env_ad(0.35, 0.002, 0.3, 3.5)), ats[i], gs[i] * 0.7);
    }
    return finish(x, -3.0, 28, 2200, 2.1);
}

std::vector<float> pod_down(SfxRng &r)
{
    const double d = 0.6;
    Buf x = body(d, 135, 45, 0.002, 3.8, Body::Sine, 0.5);
    add_into(x, scaled(lp_noise_sweep(d, 1400, 150, r), env_ad(d, 0.002, 0.45, 4)), 0.8);
    place(x, body(0.3, 80, 40, 0.003, 4), 0.12, 0.4);
    return finish(x, -3.0, 28, 2300, 2.0);
}

std::vector<float> boss_shield()
{
    const double d = 0.12;
    Buf x = body(d, 210, 120, 0.001, 6, Body::Tri);
    const Buf e = env_ad(d, 0.001, 0.06, 5);
    for (size_t i = 0; i < x.size(); ++i) x[i] += 0.4 * std::sin(2 * kPi * 290 * i / kSR) * e[i];
    return finish(x, -6.0, 28, 2400, 1.8);
}

std::vector<float> warp_in(SfxRng &r)
{
    const double d = 0.55;
    Buf x = body(d, 200, 55, 0.03, 2.5, Body::Sine, -1, 2.0);
    add_into(x, scaled(lp_noise_sweep(d, 1400, 200, r), env_ad(d, 0.08, 0.4, 2.5)), 0.6);
    return finish(x, -5.0, 28, 2200, 1.6);
}

std::vector<float> charge()
{
    const double d = 0.75;
    const Buf ph = sweep_phase(45, 120, d, -2.0);
    Buf x(ph.size());
    for (size_t i = 0; i < x.size(); ++i) {
        const double t = i / kSR;
        x[i] = std::sin(ph[i]) * std::pow(std::clamp(t / 0.5, 0.0, 1.0), 1.5) * (0.8 + 0.2 * std::sin(2 * kPi * 9 * t));
    }
    const size_t tail = size_t(0.05 * kSR);
    for (size_t k = 0; k < tail && k < x.size(); ++k) x[x.size() - tail + k] *= 1.0 - double(k) / double(tail);
    return finish(x, -6.0, 28, 1600, 1.8);
}

std::vector<float> red_alert()
{
    Buf x;
    for (int i = 0; i < 3; ++i) place(x, body(0.2, 120, 80, 0.01, 3.0, Body::Tri), i * 0.28);
    x.resize(std::max(x.size(), len_of(0.9)), 0.0);
    return finish(x, -5.0, 28, 1800, 1.8);
}

std::vector<float> tunnel(SfxRng &r)
{
    const double d = 1.6;
    Buf x = body(d, 40, 130, 0.2, 1.2, Body::Sine, -1, -1.5);
    Buf n = lp_noise_sweep(d, 150, 1200, r);
    for (size_t i = 0; i < n.size(); ++i) n[i] *= std::clamp((i / kSR) / 1.2, 0.0, 1.0);
    add_into(x, n, 0.6);
    const size_t tail = size_t(0.2 * kSR);
    for (size_t k = 0; k < tail && k < x.size(); ++k) x[x.size() - tail + k] *= 1.0 - double(k) / double(tail);
    return finish(x, -5.0, 28, 2200, 1.6);
}

std::vector<float> dry_fire()
{
    return finish(body(0.05, 110, 80, 0.001, 6, Body::Tri), -10.0, 28, 1500, 1.5);
}

std::vector<float> combo()
{
    Buf x;
    place(x, low_note(146.8, 0.12, 0.003, 4.5), 0);
    place(x, low_note(196.0, 0.2, 0.003, 4), 0.09);
    x.resize(std::max(x.size(), len_of(0.3)), 0.0);
    return finish(x, -5.0, 28, 2000, 1.6);
}

std::vector<float> bonus()
{
    Buf x;
    place(x, low_note(130.8, 0.18, 0.004, 4), 0);
    place(x, low_note(196.0, 0.3, 0.004, 3.5), 0.12);
    x.resize(std::max(x.size(), len_of(0.45)), 0.0);
    return finish(x, -5.0, 28, 2000, 1.6);
}

std::vector<float> time_up()
{
    Buf x;
    const double fs[] = {146.8, 130.8, 110.0, 98.0};
    for (int i = 0; i < 4; ++i) place(x, low_note(fs[i], 0.2, 0.006, 3.5), i * 0.2);
    place(x, body(0.4, 70, 40, 0.005, 3), 0.8);
    x.resize(std::max(x.size(), len_of(1.2)), 0.0);
    return finish(x, -3.0, 28, 1800, 1.6);
}

std::vector<float> menu_move()
{
    return finish(body(0.07, 150, 110, 0.002, 5, Body::Tri), -7.0, 28, 1800, 1.6);
}

std::vector<float> menu_select(SfxRng &r)
{
    const double d = 0.18;
    Buf x = body(d, 130, 70, 0.002, 4.5, Body::Tri);
    add_into(x, body(d, 65, 45, 0.003, 4), 0.5);
    Buf n = noise(d, r);
    apply(n, lowpass(1000));
    apply(n, highpass(200));
    add_into(x, scaled(n, env_ad(d, 0.001, 0.015, 6), 0.2));
    return finish(x, -5.0, 28, 2000, 2.0);
}

std::vector<float> menu_back()
{
    return finish(body(0.18, 90, 130, 0.003, 4.5, Body::Tri, -1, -3), -6.0, 28, 1800, 1.6);
}

std::vector<float> render_event(Event e)
{
    SfxRng r(0x5EED0000u + 7919u * uint32_t(e));
    switch (e) {
    case Event::PlayerShot: return player_shot(r);
    case Event::EnemyShot: return enemy_shot(r);
    case Event::HitSmall: return enemy_hit(r);
    case Event::HitLarge: return explosion(false, r);
    case Event::ShipLost: return player_death(r);
    case Event::ExtraLife: return extra_life();
    case Event::WaveStart: return wave_start();
    case Event::WaveClear: return wave_clear();
    case Event::ShieldBump: return shield_bump(r);
    case Event::CrateCaught: return crate();
    case Event::Graze: return graze(r);
    case Event::Combo: return combo();
    case Event::Bonus: return bonus();
    case Event::TunnelStart: return tunnel(r);
    case Event::BossShield: return boss_shield();
    case Event::PodDown: return pod_down(r);
    case Event::BossDown: return boss_down(r);
    case Event::WarpIn: return warp_in(r);
    case Event::Charge: return charge();
    case Event::RedAlert: return red_alert();
    case Event::TimeUp: return time_up();
    case Event::DryFire: return dry_fire();
    case Event::LifeBanked: return life_banked();
    }
    return {};
}

std::mutex g_mu;
std::array<std::shared_ptr<const std::vector<float>>, kEventCount> g_events;
std::array<std::shared_ptr<const std::vector<float>>, 3> g_menu;

}  // namespace

const std::vector<float> &sfx_samples(Event e)
{
    std::lock_guard<std::mutex> lock(g_mu);
    auto &slot = g_events[size_t(e)];
    if (!slot) slot = std::make_shared<const std::vector<float>>(render_event(e));
    return *slot;
}

const std::vector<float> &sfx_samples(MenuCue c)
{
    std::lock_guard<std::mutex> lock(g_mu);
    auto &slot = g_menu[size_t(c)];
    if (!slot) {
        SfxRng r(0x1234u + uint32_t(c));
        std::vector<float> v = c == MenuCue::Move ? menu_move() : c == MenuCue::Select ? menu_select(r) : menu_back();
        slot = std::make_shared<const std::vector<float>>(std::move(v));
    }
    return *slot;
}

}  // namespace space
