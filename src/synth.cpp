// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "synth.hpp"

#include <algorithm>
#include <cmath>

namespace space {

namespace {

constexpr double kPi = 3.14159265358979323846;

double midi_hz(double n) { return 440.0 * std::pow(2.0, (n - 69.0) / 12.0); }

// Sector keys: a mode (scale), a bass root and a four-bar progression of
// scale degrees. The theme index matches the sector's colour theme.
struct Key {
    int scale[7];
    int root;
    int prog[4];
    int motif;  // which lead motif
};
const Key kKeys[kThemeCount] = {
    {{0, 2, 3, 5, 7, 8, 10}, 45, {0, 5, 2, 6}, 0},   // A aeolian: i VI III VII
    {{0, 2, 3, 5, 7, 9, 10}, 38, {0, 3, 0, 6}, 1},   // D dorian: i IV i VII
    {{0, 1, 3, 5, 7, 8, 10}, 40, {0, 1, 0, 6}, 0},   // E phrygian: i bII i bVII
    {{0, 2, 3, 5, 7, 8, 11}, 36, {0, 5, 3, 4}, 1},   // C harmonic minor: i VI iv V
    {{0, 2, 4, 5, 7, 9, 10}, 43, {0, 6, 3, 0}, 0},   // G mixolydian: I bVII IV I
    {{0, 2, 3, 5, 7, 8, 10}, 42, {0, 2, 5, 4}, 1},   // F# aeolian: i III VI v
};

// Lead motifs over sixteen steps, in scale degrees above the chord root (-99 rest).
const int kMotif[2][16] = {
    {7, -99, 9, -99, 11, 9, 7, -99, 4, -99, 6, 7, -99, -99, 2, -99},
    {4, 4, -99, 7, -99, 6, 4, -99, 9, -99, 8, 7, -99, 4, -99, -99},
};
// Boss ostinato (semitones above the root) and the last-ship alarm.
const int kBossLead[16] = {12, -99, 13, -99, 12, -99, 10, -99, 12, 13, 15, -99, 13, -99, 12, -99};
const int kAlarm[16] = {24, -99, 19, -99, 24, -99, 19, -99, 24, -99, 19, -99, 24, 22, 19, -99};

int degree_note(const Key &k, int root, int deg)
{
    const int oct = deg >= 0 ? deg / 7 : -((-deg + 6) / 7);
    const int d = deg - oct * 7;
    return root + k.scale[d] + 12 * oct;
}

const Key &key_for(int sector) { return kKeys[sector_theme(sector) % kThemeCount]; }

double wrap01(double p) { return p - std::floor(p); }

}  // namespace

Cue spatial_cue(Vec2 src, Vec2 src_vel, Vec2 ear, Vec2 ear_vel, double world_w, double world_h)
{
    Cue c;
    c.pan = std::clamp((src.x / std::max(1.0, world_w)) * 2.0 - 1.0, -1.0, 1.0) * 0.85;
    const Vec2 d = torus_delta(ear, src, world_w, world_h);
    const double dist = length(d);
    if (dist > 1e-6) {
        const Vec2 dir = d * (1.0 / dist);
        const double away = dot(src_vel - ear_vel, dir);  // > 0: moving apart
        constexpr double kSound = 1100.0;                 // "speed of sound" in world units per second
        c.pitch = std::clamp(kSound / (kSound + away), 0.82, 1.22);
    }
    c.gain = 1.0 - 0.35 * std::min(1.0, dist / (0.6 * std::max(1.0, world_w)));
    return c;
}

Cue event_cue(const Game &g, size_t i)
{
    const EventSource s = g.event_source(i);
    if (!s.positional) {
        Cue c;
        c.pan = std::clamp((g.ship().pos.x / std::max(1.0, g.world_w())) * 2.0 - 1.0, -1.0, 1.0) * 0.5;
        return c;
    }
    return spatial_cue(s.pos, s.vel, g.ship().pos, g.ship().vel, g.world_w(), g.world_h());
}

Mood mood_of(const Game &g)
{
    Mood m;
    m.sector = g.sector();
    m.threat = threat_level(g);
    m.boss = g.boss_active();
    m.alert = g.red_alert();
    m.calm = g.phase() == Phase::Rest || g.phase() == Phase::Tunnel || g.phase() == Phase::GameOver;
    return m;
}

double music_bpm(const Mood &m)
{
    if (m.calm) return 84.0;
    double b = 104.0 + 36.0 * std::clamp(m.threat, 0.0, 1.0);
    if (m.boss) b += 10.0;
    if (m.alert) b += 8.0;
    return std::min(160.0, b);
}

ChannelMask music_channels(const Mood &m)
{
    if (m.calm) return {true, true, false, false};
    const double t = m.threat;
    return {true, t >= 0.25 || m.boss, t >= 0.45 || m.boss || m.alert, t >= 0.15 || m.boss};
}

int music_root(int sector, int bar)
{
    const Key &k = key_for(sector);
    return degree_note(k, k.root, k.prog[((bar % 4) + 4) % 4]);
}

void Synth::add_locked(const Voice &v)
{
    if (v.music) {
        if (music_.size() < 16) music_.push_back(v);
    } else if (voices_.size() < kMaxEffectVoices) {
        voices_.push_back(v);
    } else {
        // Full: replace the voice nearest its end among those that matter no more than
        // this one, so a busy moment never drops a 1UP, WARNING or the last-ship alarm.
        size_t pick = voices_.size();
        double best = -1e9;
        for (size_t i = 0; i < voices_.size(); ++i) {
            const Voice &o = voices_[i];
            if (o.prio > v.prio) continue;
            const double done = (o.prio < v.prio ? 10.0 : 0.0) + (o.t - o.delay) / std::max(1e-6, o.dur);
            if (done > best) {
                best = done;
                pick = i;
            }
        }
        if (pick < voices_.size()) voices_[pick] = v;
    }
}

size_t Synth::active_with_prio(int prio) const
{
    std::lock_guard<std::mutex> lock(mu_);
    size_t n = 0;
    for (const auto &v : voices_) n += v.prio >= prio;
    return n;
}

void Synth::add(const Voice &v)
{
    std::lock_guard<std::mutex> lock(mu_);
    add_locked(v);
}

void Synth::trigger(Event e, Cue c)
{
    std::lock_guard<std::mutex> lock(mu_);
    int prio = 0;
    switch (e) {
    case Event::ExtraLife:
    case Event::RedAlert:
    case Event::BossDown:
    case Event::WaveStart:
    case Event::WaveClear:
    case Event::TimeUp:
    case Event::LifeBanked:
    case Event::ShipLost:
    case Event::Charge:
    case Event::Bonus:
    case Event::CrateCaught:
    case Event::TunnelStart: prio = 2; break;
    case Event::ShieldBump:
    case Event::Graze:
    case Event::Combo:
    case Event::BossShield:
    case Event::PodDown:
    case Event::WarpIn: prio = 1; break;
    default: break;
    }
    auto v = [&](Wave w, double f0, double f1, double dur, double vol, double delay = 0.0, double curve = 1.0, double duty = 0.5,
                 double pan_off = 0.0) {
        Voice x;
        x.wave = w;
        x.f0 = f0 * c.pitch;
        x.f1 = f1 * c.pitch;
        x.dur = dur;
        x.vol = vol * c.gain;
        x.delay = delay;
        x.curve = curve;
        x.duty = duty;
        x.pan = std::clamp(c.pan + pan_off, -1.0, 1.0);
        x.noise = 0x1234567u + uint32_t(voices_.size()) * 2654435761u;
        x.prio = prio;
        add_locked(x);
    };
    switch (e) {
    case Event::PlayerShot:
        v(Wave::Pulse, 1250, 380, 0.08, 0.09, 0, 1.6, 0.25);
        v(Wave::Square, 2500, 900, 0.03, 0.03);
        break;
    case Event::EnemyShot:
        v(Wave::Square, 260, 620, 0.12, 0.08);
        v(Wave::Poly4, 900, 1400, 0.1, 0.04);
        break;
    case Event::HitSmall:
        v(Wave::Noise, 2400, 900, 0.16, 0.2, 0, 1.5);
        v(Wave::Poly5, 1800, 600, 0.1, 0.06);
        break;
    case Event::HitLarge:
        v(Wave::Noise, 1300, 260, 0.38, 0.26, 0, 1.4);
        v(Wave::Triangle, 180, 50, 0.3, 0.2, 0, 1.5);
        v(Wave::Poly5, 700, 200, 0.25, 0.06, 0.02);
        break;
    case Event::ShipLost:
        v(Wave::Noise, 900, 120, 0.9, 0.3, 0, 1.3);
        v(Wave::Square, 220, 40, 0.7, 0.09);
        v(Wave::Triangle, 110, 30, 1.0, 0.18, 0.05, 1.2);
        break;
    case Event::ExtraLife:
        for (int i = 0; i < 4; ++i) v(Wave::Triangle, 660 * (1 + i * 0.25), 660 * (1 + i * 0.25), 0.09, 0.2, i * 0.09);
        for (int i = 0; i < 4; ++i) v(Wave::Pulse, 1320 * (1 + i * 0.25), 1320 * (1 + i * 0.25), 0.06, 0.04, i * 0.09 + 0.02, 1, 0.125);
        break;
    case Event::WaveStart:
        v(Wave::Triangle, 220, 440, 0.3, 0.18);
        v(Wave::Pulse, 110, 220, 0.3, 0.05, 0, 1, 0.25);
        break;
    case Event::WaveClear:
        v(Wave::Triangle, 440, 880, 0.25, 0.18);
        v(Wave::Triangle, 660, 1320, 0.25, 0.1, 0.1);
        break;
    case Event::ShieldBump:
        v(Wave::Triangle, 160, 120, 0.1, 0.2);
        v(Wave::Poly4, 3000, 2200, 0.06, 0.04);
        break;
    case Event::CrateCaught: v(Wave::Square, 520, 1040, 0.2, 0.11); v(Wave::Triangle, 1040, 2080, 0.18, 0.06, 0.05); break;
    case Event::Graze: v(Wave::Triangle, 900, 1300, 0.05, 0.1); break;
    case Event::Combo:
        v(Wave::Square, 660, 990, 0.08, 0.11);
        v(Wave::Square, 990, 1320, 0.1, 0.11, 0.08);
        break;
    case Event::BossShield:
        v(Wave::Triangle, 1400, 1800, 0.05, 0.08);
        v(Wave::Poly4, 5000, 4000, 0.04, 0.03);
        break;
    case Event::PodDown:
        v(Wave::Noise, 1600, 200, 0.5, 0.26, 0, 1.3);
        v(Wave::Square, 330, 110, 0.3, 0.09);
        v(Wave::Poly5, 400, 120, 0.45, 0.07);
        break;
    case Event::BossDown:
        v(Wave::Noise, 1200, 60, 2.2, 0.32, 0, 1.2);
        v(Wave::Square, 160, 30, 1.6, 0.1);
        v(Wave::Triangle, 440, 55, 1.8, 0.15, 0.2);
        v(Wave::Poly5, 300, 60, 1.6, 0.08, 0.1, 1.1, 0.5, -0.4);
        v(Wave::Poly5, 330, 70, 1.6, 0.08, 0.15, 1.1, 0.5, 0.4);
        break;
    case Event::WarpIn:
        v(Wave::Triangle, 1800, 300, 0.5, 0.09);
        v(Wave::Poly4, 6000, 1500, 0.45, 0.025);
        break;
    case Event::Charge: v(Wave::Pulse, 140, 520, 0.7, 0.06, 0, 0.7, 0.125); break;
    case Event::RedAlert:
        for (int i = 0; i < 3; ++i) v(Wave::Square, 880, 660, 0.14, 0.09, i * 0.22);
        break;
    case Event::TunnelStart:
        v(Wave::Noise, 300, 2400, 1.6, 0.11, 0, 0.8);
        v(Wave::Triangle, 110, 880, 1.8, 0.13, 0, 0.8);
        v(Wave::Poly5, 80, 640, 1.8, 0.04, 0.1, 0.8, 0.5, -0.5);
        v(Wave::Poly5, 84, 660, 1.8, 0.04, 0.1, 0.8, 0.5, 0.5);
        break;
    case Event::TimeUp:
        for (int i = 0; i < 4; ++i) v(Wave::Square, 990 - 110 * i, 990 - 110 * i, 0.16, 0.09, i * 0.18);
        v(Wave::Triangle, 220, 110, 0.9, 0.14, 0.72);
        break;
    case Event::Bonus:
        v(Wave::Triangle, 660, 1320, 0.18, 0.15);
        v(Wave::Triangle, 880, 1760, 0.2, 0.13, 0.12);
        break;
    case Event::DryFire:
        // Every shot is out: a dull, quiet click, so a mashed button is not silent.
        v(Wave::Square, 180, 140, 0.025, 0.05, 0, 2.0, 0.25);
        break;
    case Event::LifeBanked:
        // An extra ship paid as points: the extra-ship run, then a coin.
        for (int i = 0; i < 3; ++i) v(Wave::Triangle, 660 * (1 + i * 0.25), 660 * (1 + i * 0.25), 0.08, 0.18, i * 0.08);
        v(Wave::Square, 1975, 2637, 0.16, 0.06, 0.26);
        break;
    }
}

size_t Synth::active() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return voices_.size();
}

long Synth::music_steps() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return steps_;
}

size_t Synth::music_voices() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return music_.size();
}

void Synth::set_volumes(double music, double sfx)
{
    std::lock_guard<std::mutex> lock(mu_);
    music_vol_ = std::clamp(music, 0.0, 1.0);
    sfx_vol_ = std::clamp(sfx, 0.0, 1.0);
}

void Synth::set_music(bool on)
{
    std::lock_guard<std::mutex> lock(mu_);
    if (on && !music_on_) step_clock_ = 0.0;
    music_on_ = on;
}

void Synth::set_mood(const Mood &m)
{
    std::lock_guard<std::mutex> lock(mu_);
    mood_ = m;
}

void Synth::set_drone(double thrust, double speed)
{
    std::lock_guard<std::mutex> lock(mu_);
    drone_target_ = std::clamp(thrust, 0.0, 1.0);
    drone_speed_ = std::clamp(speed, 0.0, 1.0);
}

void Synth::set_hum(bool on, double energy, double flash)
{
    std::lock_guard<std::mutex> lock(mu_);
    hum_target_ = on ? 0.6 + 0.4 * std::clamp(energy, 0.0, 1.0) : 0.0;
    hum_flash_ = std::max(hum_flash_, on ? std::clamp(flash, 0.0, 1.0) : 0.0);
}

// One sixteenth of the four-channel score.
void Synth::sequencer_step()
{
    const Mood m = mood_;
    const Key &k = key_for(m.sector);
    const long step = steps_++;
    const int s16 = int(step % 16);
    const int bar = int((step / 16) % 4);
    const double sec = 60.0 / music_bpm(m) / 4.0;
    const ChannelMask ch = music_channels(m);
    int root = degree_note(k, k.root, m.boss ? (bar == 2 ? 1 : 0) : k.prog[bar]);
    const int chord_deg = m.boss ? 0 : k.prog[bar];
    auto note = [&](Wave w, double midi, double dur, double vol, double pan, double duty = 0.5, double curve = 1.0) {
        Voice x;
        x.wave = w;
        x.f0 = x.f1 = midi_hz(midi);
        x.dur = dur;
        x.vol = vol;
        x.pan = pan;
        x.duty = duty;
        x.curve = curve;
        x.music = true;
        add_locked(x);
    };
    // 1. Bass: a pulse on the root; busier as the threat rises.
    if (ch.bass) {
        static const bool calm_hits[16] = {1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
        static const bool drive_hits[16] = {1, 0, 0, 1, 0, 0, 1, 0, 1, 0, 0, 1, 0, 0, 1, 0};
        const bool hit = (m.calm || m.threat < 0.3) ? calm_hits[s16] : drive_hits[s16];
        if (hit) note(Wave::Pulse, root + (s16 == 6 || s16 == 14 ? 12 : 0), sec * (m.calm ? 6.0 : 1.7), 0.15, -0.25, 0.25, 1.2);
    }
    // 2. Arpeggio: chord tones climbing (eighths when calm).
    if (ch.arp && (!m.calm || s16 % 2 == 0)) {
        static const int arp[4] = {0, 2, 4, 7};
        const int i = (m.calm ? s16 / 2 : s16) % 4;
        const int n = m.boss ? root + 12 + (i == 3 ? 12 : i * 3) : degree_note(k, k.root, chord_deg + arp[i]) + 12;
        note(Wave::Square, n, sec * 0.8, m.calm ? 0.035 : 0.05, 0.35, 0.5, 1.4);
    }
    // 3. Lead: the sector motif, the boss ostinato or the last-ship alarm.
    if (ch.lead) {
        if (m.alert) {
            if (kAlarm[s16] > -99) note(Wave::Pulse, k.root + 12 + kAlarm[s16], sec * 1.4, 0.07, 0.0, 0.125);
        } else if (m.boss) {
            if (kBossLead[s16] > -99) note(Wave::Triangle, k.root + 12 + kBossLead[s16], sec * 1.8, 0.13, -0.05);
        } else {
            const int d = kMotif[k.motif][s16];
            if (d > -99) note(Wave::Triangle, degree_note(k, k.root, chord_deg + d) + 24, sec * 1.8, 0.12, -0.05);
        }
    }
    // 4. Drums: triangle-sweep kick, polynomial-noise snare and hats.
    if (ch.drums) {
        const bool four = m.threat >= 0.6 || m.boss;
        if (s16 % 8 == 0 || (four && s16 % 4 == 0)) {
            Voice kick;
            kick.wave = Wave::Triangle;
            kick.f0 = 150;
            kick.f1 = 42;
            kick.dur = 0.13;
            kick.vol = 0.3;
            kick.curve = 2.0;
            kick.music = true;
            add_locked(kick);
        }
        if (m.threat >= 0.35 && (s16 == 4 || s16 == 12)) {
            Voice sn;
            sn.wave = Wave::Poly5;
            sn.f0 = 3200;
            sn.f1 = 1900;
            sn.dur = 0.11;
            sn.vol = 0.1;
            sn.curve = 1.6;
            sn.pan = 0.1;
            sn.music = true;
            add_locked(sn);
        }
        if (s16 % 2 == 0 || m.boss || m.threat > 0.8) {
            Voice hat;
            hat.wave = Wave::Noise;
            hat.f0 = hat.f1 = 11000;
            hat.dur = 0.03;
            hat.vol = s16 % 4 == 2 ? 0.05 : 0.035;
            hat.curve = 2.0;
            hat.pan = 0.25;
            hat.noise = 0x9E3779B9u ^ uint32_t(step);
            hat.music = true;
            add_locked(hat);
        }
    }
}

double Synth::voice_sample(Voice &v, double dt)
{
    const double k = v.t / v.dur;
    const double f = v.f0 + (v.f1 - v.f0) * k;
    const double before = v.phase;
    v.phase += f * dt;
    double s = 0.0;
    switch (v.wave) {
    case Wave::Square: s = wrap01(v.phase) < 0.5 ? 1.0 : -1.0; break;
    case Wave::Pulse: s = wrap01(v.phase) < v.duty ? 1.0 : -1.0; break;
    case Wave::Triangle: {
        const double p = wrap01(v.phase);
        s = p < 0.5 ? 4 * p - 1 : 3 - 4 * p;
        break;
    }
    case Wave::Noise:
        if (std::floor(v.phase) != std::floor(before)) {
            v.noise ^= v.noise << 13;
            v.noise ^= v.noise >> 17;
            v.noise ^= v.noise << 5;
            v.hold = (v.noise & 0xffff) / 32767.5 - 1.0;
        }
        s = v.hold;
        break;
    case Wave::Poly4:
    case Wave::Poly5: {
        // POKEY-style polynomial counters: a 4- or 5-bit shift register
        // clocked at the voice's frequency, giving buzzy, metallic tones.
        if (std::floor(v.phase) != std::floor(before)) {
            uint32_t n = v.noise;
            if (v.wave == Wave::Poly4) {
                n &= 0xF;
                if (!n) n = 1;
                const uint32_t bit = ((n >> 3) ^ (n >> 2)) & 1u;
                n = ((n << 1) | bit) & 0xF;
            } else {
                n &= 0x1F;
                if (!n) n = 1;
                const uint32_t bit = ((n >> 4) ^ (n >> 2)) & 1u;
                n = ((n << 1) | bit) & 0x1F;
            }
            v.noise = n;
            v.hold = (n & 1u) ? 1.0 : -1.0;
        }
        s = v.hold;
        break;
    }
    }
    double env = (1.0 - k) * std::min(1.0, v.t * 400.0);
    if (v.curve != 1.0) env = std::pow(std::max(0.0, 1.0 - k), v.curve) * std::min(1.0, v.t * 400.0);
    v.t += dt;
    return s * env * v.vol;
}

void Synth::render_stereo(float *lr, int frames)
{
    std::lock_guard<std::mutex> lock(mu_);
    const double dt = 1.0 / rate_;
    for (int i = 0; i < 2 * frames; ++i) lr[i] = 0.0f;
    auto mix = [&](std::vector<Voice> &list, double gain) {
        for (auto &v : list) {
            const double a = (std::clamp(v.pan, -1.0, 1.0) + 1.0) * kPi * 0.25;
            const double gl = std::cos(a) * 1.41421356 * gain, gr = std::sin(a) * 1.41421356 * gain;
            for (int i = 0; i < frames; ++i) {
                if (v.delay > 0) {
                    v.delay -= dt;
                    continue;
                }
                if (v.t >= v.dur) break;
                const double s = voice_sample(v, dt);
                lr[2 * i] += float(s * gl);
                lr[2 * i + 1] += float(s * gr);
            }
        }
        list.erase(std::remove_if(list.begin(), list.end(), [](const Voice &v) { return v.delay <= 0 && v.t >= v.dur; }), list.end());
    };
    // The sequencer: schedule each sixteenth at its sample, then mix.
    if (music_on_ && music_vol_ > 0.0) {
        // Each step that falls inside this block starts at its own sample
        // (its voices wait out the offset), so the groove does not swing
        // with the audio block size.
        const double block = frames * dt;
        double at = 0.0;
        while (at + std::max(0.0, step_clock_) <= block) {
            at += std::max(0.0, step_clock_);
            const size_t before = music_.size();
            sequencer_step();
            for (size_t i = before; i < music_.size(); ++i) music_[i].delay += at;
            step_clock_ = 60.0 / music_bpm(mood_) / 4.0;
        }
        step_clock_ -= block - at;
        mix(music_, 0.55 * music_vol_);
    } else {
        music_.clear();
    }
    mix(voices_, sfx_vol_);
    // Held tones: engine drone and shield hum.
    const double drone_k = 1.0 - std::exp(-dt / 0.03), hum_k = 1.0 - std::exp(-dt / 0.05);
    if (drone_ > 1e-5 || drone_target_ > 0.0 || hum_ > 1e-5 || hum_target_ > 0.0) {
        for (int i = 0; i < frames; ++i) {
            drone_ += (drone_target_ - drone_) * drone_k;
            hum_ += (hum_target_ - hum_) * hum_k;
            double l = 0, r = 0;
            if (drone_ > 1e-5) {
                drone_phase_ += (40.0 + 34.0 * drone_speed_) * dt;
                const double pulse = wrap01(drone_phase_) < 0.3 ? 1.0 : -1.0;
                drone_noise_ ^= drone_noise_ << 13;
                drone_noise_ ^= drone_noise_ >> 17;
                drone_noise_ ^= drone_noise_ << 5;
                const double white = (drone_noise_ & 0xffff) / 32767.5 - 1.0;
                drone_lp_ += (white - drone_lp_) * (0.03 + 0.05 * drone_speed_);
                const double s = (0.28 * pulse + 1.5 * drone_lp_) * drone_ * 0.09;
                l += s;
                r += s;
            }
            if (hum_ > 1e-5 || hum_flash_ > 1e-4) {
                hum_p0_ += 98.0 * dt;
                hum_p1_ += 99.4 * dt;
                hum_p2_ += (196.0 + 60.0 * hum_flash_) * dt;
                hum_lfo_ += 5.5 * dt;
                auto tri = [](double p) {
                    p = wrap01(p);
                    return p < 0.5 ? 4 * p - 1 : 3 - 4 * p;
                };
                const double trem = 0.8 + 0.2 * std::sin(2 * kPi * hum_lfo_);
                const double a = hum_ * 0.035 * trem, fl = hum_flash_ * 0.06;
                l += tri(hum_p0_) * a + tri(hum_p2_) * (a * 0.5 + fl);
                r += tri(hum_p1_) * a + tri(hum_p2_) * (a * 0.5 + fl);
                hum_flash_ *= std::exp(-dt * 7.0);
            }
            lr[2 * i] += float(l * sfx_vol_);
            lr[2 * i + 1] += float(r * sfx_vol_);
        }
    }
    for (int i = 0; i < 2 * frames; ++i) lr[i] = std::clamp(lr[i], -0.9f, 0.9f);
}

void Synth::render(float *out, int n)
{
    // A kept scratch buffer: render is called from one audio thread.
    std::vector<float> &lr = mono_scratch_;
    if (lr.size() < size_t(2 * n)) lr.resize(size_t(2 * n));
    render_stereo(lr.data(), n);
    for (int i = 0; i < n; ++i) out[i] = 0.5f * (lr[size_t(2 * i)] + lr[size_t(2 * i + 1)]);
}

}  // namespace space
