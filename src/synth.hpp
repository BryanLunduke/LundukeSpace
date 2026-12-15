// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Tiny synthesizer for the optional sound. Sound starts muted; nothing is
// opened until the player turns it on. Every sample is generated, nothing
// is loaded: square, pulse and triangle oscillators and POKEY-style
// polynomial-counter noise, mixed in stereo.
//
// Three parts:
//  * effects (one voice stack per event, panned and pitch-shifted by where
//    the sound came from: left/right by screen position, Doppler by how
//    fast the source closes on the ship);
//  * two held tones: the engine drone while thrusting and the shield hum;
//  * a four-channel chip-music sequencer (bass, arpeggio, lead, drums) that
//    follows the sector (key and progression), the threat (tempo, which
//    channels play, drum density), the boss and the last-ship alert.
// Music and effects have their own volume.

#pragma once

#include "game.hpp"
#include "sfx.hpp"

#include <cstdint>
#include <mutex>
#include <vector>

namespace space {

enum class Wave { Square, Triangle, Noise, Pulse, Poly4, Poly5 };

struct Voice {
    Wave wave = Wave::Square;
    double f0 = 440, f1 = 440;  // frequency sweep, Hz
    double dur = 0.1;           // seconds
    double vol = 0.2;
    double delay = 0.0;         // seconds before it starts
    double duty = 0.5;          // pulse width (Pulse)
    double pan = 0.0;           // -1 left .. 1 right
    double curve = 1.0;         // envelope exponent (>1 = sharper decay)
    bool music = false;         // music bus (else effects)
    double t = 0.0;
    double phase = 0.0;
    uint32_t noise = 0x1234567u;
    double hold = 0.0;          // noise sample-and-hold
    int prio = 0;               // effects: 0 shots and hits, 1 feedback, 2 cues that must be heard
};

// Where a sound sits: stereo pan, Doppler pitch factor and distance gain.
struct Cue {
    double pan = 0.0;
    double pitch = 1.0;
    double gain = 1.0;
};
// Pan from the source's place on screen (the playfield is the screen), and
// Doppler from its speed toward (higher) or away from (lower) the ship.
Cue spatial_cue(Vec2 src, Vec2 src_vel, Vec2 ear, Vec2 ear_vel, double world_w, double world_h);
Cue event_cue(const Game &g, size_t event_index);

// What the music should play right now.
struct Mood {
    int sector = 1;
    double threat = 0.0;  // 0..1, see threat_level()
    bool boss = false;
    bool alert = false;   // last ship
    bool calm = false;    // between waves, the tunnel, menus
};
Mood mood_of(const Game &g);

// Tempo in beats per minute for a mood.
double music_bpm(const Mood &m);
// Which of the four channels (bass, arp, lead, drums) play for a mood.
struct ChannelMask {
    bool bass, arp, lead, drums;
};
ChannelMask music_channels(const Mood &m);
// MIDI note of the bass root for a sector's key at bar `bar` of its progression.
int music_root(int sector, int bar);

class Synth {
public:
    explicit Synth(int rate = 44100) : rate_(rate) {}
    void trigger(Event e, Cue c = {});
    // Menu move / select / back (deep, short).
    void trigger_menu(MenuCue c);
    void add(const Voice &v);
    // Mix n mono samples (the stereo mix folded down; thread safe).
    void render(float *out, int n);
    // Mix n interleaved stereo frames (2n floats).
    void render_stereo(float *lr, int frames);
    size_t active() const;  // effect voices playing
    // A rendered deep effect being played back (resampled for Doppler pitch).
    struct Clip {
        const std::vector<float> *data = nullptr;
        double pos = 0.0;   // fractional sample index
        double step = 1.0;  // playback rate (pitch)
        double gl = 1.0, gr = 1.0;
        int prio = 0;
    };
    // Effect voices are capped at kMaxEffectVoices; a new one past the cap takes
    // over the most finished voice of the same or lower priority.
    static constexpr size_t kMaxEffectVoices = 32;
    // For tests: effect voices of at least this priority playing.
    size_t active_with_prio(int prio) const;
    int rate() const { return rate_; }

    // 0..1 each. Music is also gated by set_music().
    void set_volumes(double music, double sfx);
    void set_music(bool on);
    void set_mood(const Mood &m);
    // Engine drone (thrust 0..1, speed 0..1) and shield hum (energy 0..1, hit flash 0..1).
    void set_drone(double thrust, double speed);
    void set_hum(bool on, double energy, double flash);
    // For tests: sixteenth-notes the sequencer has played and the music voices alive.
    long music_steps() const;
    size_t music_voices() const;

private:
    void add_locked(const Voice &v);
    void sequencer_step();
    double voice_sample(Voice &v, double dt);
    int rate_;
    mutable std::mutex mu_;
    std::vector<Voice> voices_;
    std::vector<Clip> clips_;
    std::vector<Voice> music_;
    std::vector<float> mono_scratch_;  // render()'s stereo mix, reused
    double music_vol_ = 0.7, sfx_vol_ = 0.8;
    bool music_on_ = false;
    Mood mood_;
    double step_clock_ = 0.0;  // seconds until the next sixteenth
    long steps_ = 0;
    // Held tones (smoothed toward their targets per sample).
    double drone_target_ = 0, drone_ = 0, drone_speed_ = 0, drone_phase_ = 0, drone_lp_ = 0;
    uint32_t drone_noise_ = 0xACE1u;
    double hum_target_ = 0, hum_ = 0, hum_flash_ = 0, hum_p0_ = 0, hum_p1_ = 0, hum_p2_ = 0, hum_lfo_ = 0;
};

}  // namespace space
