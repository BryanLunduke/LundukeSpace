// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Game rules for Lunduke Space. No SDL or drawing here, so the tests can
// drive every rule (wrap, collisions, splitting, scoring, waves) directly.

#pragma once

#include "vec.hpp"

#include <array>
#include <vector>

namespace space {

inline constexpr double kStep = 1.0 / 60.0;  // fixed logic step, seconds
inline constexpr double kWorldH = 900.0;      // world height; width follows the screen

enum class Mode { Solo, Linked };

// Enemy names are Lunduke Space's own.
enum class Kind { Cube, Frame, Spiker, Shard, Hex, Dart, Gyro, Prism, Crate };
inline constexpr int kKindCount = 9;

enum class Phase { WaveIntro, Playing, Respawn, Dying, GameOver };

enum class Event {
    PlayerShot,
    EnemyShot,
    HitSmall,
    HitLarge,
    ShipLost,
    ExtraLife,
    WaveStart,
    WaveClear,
    ShieldBump,
    CrateCaught,
};

struct Input {
    double turn = 0.0;  // -1 left .. +1 right
    bool thrust = false;
    bool fire = false;  // held; the game fires on the press edge and auto-repeats slowly
    bool shield = false;
};

struct Ship {
    Vec2 pos;
    Vec2 vel;
    double angle = -1.5707963267948966;  // facing up
    double fire_cool = 0.0;
    bool alive = true;
    bool thrusting = false;
};

struct Enemy {
    Kind kind = Kind::Cube;
    int size = 3;  // 3 large, 2 medium, 1 small (only Cube and Frame use 3 sizes)
    Vec2 pos;
    Vec2 vel;
    double radius = 10.0;
    double rx = 0, ry = 0, rz = 0;     // tumble angles (renderer projects 3D models)
    double vrx = 0, vry = 0, vrz = 0;  // tumble rates
    double timer = 0.0;                // kind-specific: fire timer, curve phase, lifetime
    bool alive = true;
};

struct Bullet {
    Vec2 pos;
    Vec2 vel;
    double life = 0.0;
    bool hostile = false;
    int owner = 0;  // ship index for player shots
};

// A line fragment left behind by an explosion.
struct Shard {
    Vec2 pos;
    Vec2 vel;
    double angle = 0, spin = 0, len = 6;
    double life = 0, max_life = 1;
    int color = 0;  // palette index, see render
};

// An expanding shock ring drawn around a big explosion.
struct Ring {
    Vec2 pos;
    double life = 0, max_life = 0.6, radius = 60;
    int color = 0;
};

struct WavePlan {
    int cubes = 0, frames = 0, spikers = 0, hexes = 0, gyros = 0, prisms = 0;
    double speed = 1.0;          // enemy speed multiplier
    double prism_fire = 4.0;     // seconds between Prism shots
    double crate_chance = 0.0;   // chance per second a bonus Crate drifts across
    int total() const { return cubes + frames + spikers + hexes + gyros + prisms; }
};

WavePlan wave_plan(int wave);

double kind_radius(Kind k, int size);
int kind_points(Kind k, int size);
bool kind_counts_for_wave(Kind k);

// Palette slots. The renderer turns these into colours.
enum Pal { kWhite, kGreen, kRed, kBlue, kCyan, kYellow, kOrange, kPalCount };
int kind_color(Kind k);

inline constexpr int kStartLives = 3;
inline constexpr int kMaxLives = 9;
inline constexpr long kExtraLifeEvery = 10000;
inline constexpr int kMaxPlayerBullets = 5;  // per ship
inline constexpr double kShipRadius = 14.0;
inline constexpr double kTetherLength = 96.0;

class Game {
public:
    Game(double world_w, double world_h, Mode mode, uint64_t seed);

    void step(const Input &in);  // one kStep

    // Setup helpers (tests, the attract demo).
    void start_wave(int wave);
    void clear_enemies() { enemies_.clear(); }
    void add_enemy(const Enemy &e) { enemies_.push_back(e); }
    Enemy make_enemy(Kind k, int size, Vec2 pos, Vec2 vel);
    void set_invulnerable(double s) { invuln_ = s; }
    void set_phase(Phase p) { phase_ = p; }

    // Rules exposed for tests.
    void add_score(long points);
    void destroy_enemy(size_t index);  // splits / releases children, scores
    void lose_ship();

    // State.
    Mode mode() const { return mode_; }
    Phase phase() const { return phase_; }
    double phase_time() const { return phase_t_; }
    long score() const { return score_; }
    int lives() const { return lives_; }
    int wave() const { return wave_; }
    double shield() const { return shield_; }
    bool shield_on() const { return shield_on_; }
    double invulnerable() const { return invuln_; }
    double world_w() const { return w_; }
    double world_h() const { return h_; }
    int ship_count() const { return mode_ == Mode::Linked ? 2 : 1; }
    const Ship &ship(int i) const { return ships_[size_t(i)]; }
    Ship &ship_mut(int i) { return ships_[size_t(i)]; }
    Vec2 pair_center() const { return pair_pos_; }
    double pair_angle() const { return pair_angle_; }
    const std::vector<Enemy> &enemies() const { return enemies_; }
    const std::vector<Bullet> &bullets() const { return bullets_; }
    const std::vector<Shard> &shards() const { return shards_; }
    const std::vector<Ring> &rings() const { return rings_; }
    const std::vector<Event> &events() const { return events_; }
    int enemies_left() const;  // enemies that must die to clear the wave
    long hits() const { return hits_; }
    long shots() const { return shots_; }
    double play_time() const { return play_time_; }
    void resize(double w, double h);

private:
    void spawn_wave_enemies();
    void update_ships(const Input &in);
    void update_enemies();
    void update_bullets();
    void collide();
    void burst(Vec2 at, Vec2 vel, int color, int count, double size, double speed = 1.0);
    bool center_clear() const;
    void place_ships_at_center();
    void fire_from(int ship_index);
    void sync_pair();
    WavePlan plan_{};

    double w_, h_;
    Mode mode_;
    Rng rng_;
    Phase phase_ = Phase::WaveIntro;
    double phase_t_ = 0.0;
    long score_ = 0;
    long next_extra_ = kExtraLifeEvery;
    int lives_ = kStartLives;
    int wave_ = 0;
    double shield_ = 1.0;
    bool shield_on_ = false;
    double invuln_ = 0.0;
    bool fire_held_ = false;
    double crate_timer_ = 0.0;
    long hits_ = 0, shots_ = 0;
    double play_time_ = 0.0;

    std::array<Ship, 2> ships_{};
    Vec2 pair_pos_{};
    Vec2 pair_vel_{};
    double pair_angle_ = 0.0;

    std::vector<Enemy> enemies_;
    std::vector<Bullet> bullets_;
    std::vector<Shard> shards_;
    std::vector<Ring> rings_;
    std::vector<Event> events_;
};

// Simple pilot for the title-screen attract demo and the UI self-test:
// turn toward the closest threat, shoot, and shield when something is close.
Input autopilot(const Game &g, double t);

}  // namespace space
