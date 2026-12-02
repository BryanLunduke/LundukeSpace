// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "game.hpp"

#include <algorithm>
#include <cmath>

namespace space {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kTurnRate = 4.6;        // rad/s
constexpr double kThrust = 430.0;        // units/s^2
constexpr double kMaxSpeed = 540.0;
constexpr double kDrag = 0.42;           // velocity *= exp(-kDrag * dt)
constexpr double kBulletSpeed = 660.0;
constexpr double kBulletLife = 0.9;
constexpr double kFireGap = 0.12;        // minimum gap between presses
constexpr double kAutoFire = 0.26;       // gap while the button is held
constexpr double kShieldRadius = 27.0;
constexpr double kShieldDrain = 0.5;     // per second while held
constexpr double kShieldRecharge = 0.09;
constexpr double kDyingTime = 1.6;
constexpr double kRespawnInvuln = 2.5;
constexpr double kSafeRadius = 170.0;

double clamp(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

double angle_diff(double a, double b)
{
    double d = std::fmod(b - a, 2 * kPi);
    if (d > kPi) d -= 2 * kPi;
    if (d < -kPi) d += 2 * kPi;
    return d;
}
}  // namespace

WavePlan wave_plan(int wave)
{
    WavePlan p;
    const int w = std::max(1, wave);
    p.cubes = std::min(6, w == 1 ? 4 : 2 + (w + 1) / 3);
    p.frames = w >= 2 ? std::min(4, 1 + (w - 2) / 3) : 0;
    p.spikers = w >= 3 ? std::min(4, 1 + (w - 3) / 3) : 0;
    p.hexes = w >= 4 ? std::min(3, 1 + (w - 4) / 3) : 0;
    p.gyros = w >= 5 ? std::min(3, 1 + (w - 5) / 4) : 0;
    p.prisms = w >= 6 ? std::min(3, 1 + (w - 6) / 4) : 0;
    p.speed = std::min(2.0, 1.0 + 0.06 * (w - 1));
    p.prism_fire = std::max(1.2, 4.0 - 0.2 * (w - 6));
    p.crate_chance = w >= 2 ? std::min(0.05, 0.012 + 0.004 * (w - 2)) : 0.0;
    return p;
}

double kind_radius(Kind k, int size)
{
    switch (k) {
    case Kind::Cube: return size >= 3 ? 46 : size == 2 ? 30 : 17;
    case Kind::Frame: return size >= 3 ? 52 : size == 2 ? 34 : 19;
    case Kind::Spiker: return 36;
    case Kind::Shard: return 14;
    case Kind::Hex: return 30;
    case Kind::Dart: return 12;
    case Kind::Gyro: return 34;
    case Kind::Prism: return 30;
    case Kind::Crate: return size >= 2 ? 19 : 16;
    }
    return 10;
}

int kind_points(Kind k, int size)
{
    switch (k) {
    case Kind::Cube: return size >= 3 ? 20 : size == 2 ? 50 : 100;
    case Kind::Frame: return size >= 3 ? 30 : size == 2 ? 70 : 140;
    case Kind::Spiker: return 60;
    case Kind::Shard: return 120;
    case Kind::Hex: return 100;
    case Kind::Dart: return 150;
    case Kind::Gyro: return 200;
    case Kind::Prism: return 250;
    case Kind::Crate: return 500;
    }
    return 0;
}

bool kind_counts_for_wave(Kind k) { return k != Kind::Crate; }

int sector_of(int wave) { return (std::max(1, wave) - 1) / kWavesPerSector + 1; }
int wave_in_sector(int wave) { return (std::max(1, wave) - 1) % kWavesPerSector + 1; }
bool sector_start(int wave) { return wave_in_sector(wave) == 1; }
bool sector_end(int wave) { return wave_in_sector(wave) == kWavesPerSector; }
int sector_theme(int sector) { return (std::max(1, sector) - 1) % kThemeCount; }
long sector_bonus(int sector) { return 1000L * std::max(1, sector); }

std::string sector_name(int sector)
{
    static const char *names[kThemeCount] = {"THE VECTOR BELT", "THE CYAN DRIFT", "RUST NEBULA",
                                             "VIOLET DEEP",     "THE SCOPE",      "SOLAR GATE"};
    sector = std::max(1, sector);
    std::string n = names[(sector - 1) % kThemeCount];
    const int lap = (sector - 1) / kThemeCount;  // later laps get a roman numeral
    static const char *roman[] = {"", " II", " III", " IV", " V", " VI", " VII", " VIII", " IX", " X"};
    if (lap > 0) n += lap < 10 ? roman[lap] : " +";
    return n;
}

double life_crate_chance(int wave)
{
    if (wave < 3) return 0.0;
    return std::min(0.15, 0.06 + 0.01 * (wave - 3));
}

int accuracy_percent(long shots, long hits)
{
    if (shots <= 0) return 0;
    return int(std::min(100L, (hits * 100 + shots / 2) / shots));
}

long accuracy_bonus(long shots, long hits)
{
    if (shots < 8) return 0;
    const int pct = accuracy_percent(shots, hits);
    if (pct >= 80) return 1000;
    if (pct >= 65) return 500;
    if (pct >= 50) return 250;
    return 0;
}

int kind_color(Kind k)
{
    switch (k) {
    case Kind::Cube: return kWhite;
    case Kind::Frame: return kYellow;
    case Kind::Spiker:
    case Kind::Shard: return kGreen;
    case Kind::Hex: return kCyan;
    case Kind::Dart: return kRed;
    case Kind::Gyro: return kBlue;
    case Kind::Prism: return kGreen;
    case Kind::Crate: return kRed;
    }
    return kWhite;
}

Game::Game(double world_w, double world_h, uint64_t seed)
    : w_(world_w), h_(world_h), rng_(seed)
{
    place_ship_at_center();
    seen_[size_t(Kind::Cube)] = true;
    start_wave(1);
}

void Game::resize(double w, double h)
{
    if (w <= 0 || h <= 0) return;
    const double sx = w / w_, sy = h / h_;
    auto fix = [&](Vec2 &p) { p = wrap_point({p.x * sx, p.y * sy}, w, h); };
    fix(ship_.pos);
    for (auto &e : enemies_) fix(e.pos);
    for (auto &b : bullets_) fix(b.pos);
    for (auto &s : shards_) fix(s.pos);
    for (auto &d : debris_) fix(d.pos);
    for (auto &s : sparks_) fix(s.pos);
    for (auto &pp : popups_) fix(pp.pos);
    w_ = w;
    h_ = h;
}

void Game::place_ship_at_center()
{
    ship_ = Ship{};
    ship_.pos = {w_ * 0.5, h_ * 0.5};
}

void Game::start_wave(int wave)
{
    wave_ = std::max(1, wave);
    plan_ = wave_plan(wave_);
    phase_ = Phase::WaveIntro;
    phase_t_ = 0.0;
    families_.clear();
    new_kinds_.clear();
    const struct { Kind k; int n; } roster[] = {{Kind::Cube, plan_.cubes},   {Kind::Frame, plan_.frames}, {Kind::Spiker, plan_.spikers},
                                                {Kind::Hex, plan_.hexes},   {Kind::Gyro, plan_.gyros},   {Kind::Prism, plan_.prisms}};
    for (const auto &r : roster) {
        if (r.n > 0 && !seen_[size_t(r.k)]) {
            seen_[size_t(r.k)] = true;
            new_kinds_.push_back(r.k);
        }
    }
    events_.push_back(Event::WaveStart);
}

double Game::warp() const
{
    auto smooth = [](double x) {
        x = clamp(x, 0.0, 1.0);
        return x * x * (3.0 - 2.0 * x);
    };
    if (phase_ == Phase::Rest) return smooth((phase_t_ - kRestTime * 0.45) / (kRestTime * 0.55));
    if (phase_ == Phase::Tunnel) return 0.0;  // the tunnel draws its own streaks
    if (phase_ == Phase::WaveIntro && wave_ > 1) {
        const double k = clamp(1.0 - phase_t_ / 1.1, 0.0, 1.0);
        return k * k;
    }
    return 0.0;
}

double Game::tunnel() const { return phase_ == Phase::Tunnel ? clamp(phase_t_ / kTunnelTime, 0.0, 1.0) : 0.0; }

void Game::add_shake(double trauma) { shake_ = clamp(shake_ + trauma, 0.0, 1.0); }

void Game::spark(Vec2 at, int color, int count, double reach)
{
    if (sparks_.size() > 64) return;
    Spark s;
    s.pos = at;
    s.color = color;
    s.count = count;
    s.reach = reach;
    s.angle = rng_.range(0, 2 * kPi);
    sparks_.push_back(s);
}

void Game::debris(Vec2 at, Vec2 vel, int color, int count, double len)
{
    for (int i = 0; i < count; ++i) {
        Debris d;
        d.pos = at + from_angle(rng_.range(0, 2 * kPi)) * rng_.range(0, len * 0.3);
        d.vel = vel * 0.5 + from_angle(rng_.range(0, 2 * kPi)) * rng_.range(35, 130);
        d.angle = rng_.range(0, 2 * kPi);
        d.spin = rng_.range(-5, 5);
        d.len = rng_.range(len * 0.55, len * 1.0);
        d.max_life = rng_.range(1.0, 1.9);
        d.color = color;
        debris_.push_back(d);
    }
}

void Game::popup(Vec2 at, PopupKind kind, long value, int chain)
{
    if (popups_.size() > 12) popups_.erase(popups_.begin());
    // Popups born close together fan upwards so none of them sits on top of another.
    int crowd = 0;
    for (const auto &q : popups_) {
        if (q.life < 0.7 && std::fabs(q.pos.x - at.x) < 150 && std::fabs(q.pos.y - at.y) < 60 * (crowd + 1)) ++crowd;
    }
    at.y -= 26.0 * std::min(crowd, 3);
    Popup p;
    p.pos = at;
    p.kind = kind;
    p.value = value;
    p.chain = chain;
    p.max_life = kind == PopupKind::Combo ? 1.3 : 0.95;
    popups_.push_back(p);
}

void Game::spawn_crate()
{
    const bool life = lives_ < kMaxLives && rng_.unit() < life_crate_chance(wave_);
    const bool from_left = rng_.unit() < 0.5;
    const Vec2 pos{from_left ? -40.0 : w_ + 40.0, rng_.range(h_ * 0.15, h_ * 0.85)};
    Enemy c = make_enemy(Kind::Crate, life ? 2 : 1, {0, 0}, {from_left ? 120.0 : -120.0, rng_.range(-20, 20)});
    c.pos = pos;  // starts just off screen
    c.grazed = true;
    enemies_.push_back(c);
    if (life && !seen_life_crate_) {
        seen_life_crate_ = true;
        seen_crate_ = true;
        tip_ = 2;
        tip_t_ = 0.0;
    } else if (!life && !seen_crate_) {
        seen_crate_ = true;
        tip_ = 1;
        tip_t_ = 0.0;
    }
}

Enemy Game::make_enemy(Kind k, int size, Vec2 pos, Vec2 vel)
{
    Enemy e;
    e.kind = k;
    e.size = size;
    e.pos = wrap_point(pos, w_, h_);
    e.vel = vel;
    e.radius = kind_radius(k, size);
    e.rx = rng_.range(0, 2 * kPi);
    e.ry = rng_.range(0, 2 * kPi);
    e.rz = rng_.range(0, 2 * kPi);
    e.vrx = rng_.range(-1.6, 1.6);
    e.vry = rng_.range(-1.6, 1.6);
    e.vrz = rng_.range(-1.2, 1.2);
    if (k == Kind::Gyro) e.vrz = 5.0;
    if (k == Kind::Spiker || k == Kind::Shard) e.vrz = rng_.range(1.0, 2.0);
    if (k == Kind::Prism) e.timer = plan_.prism_fire * rng_.range(0.5, 1.0);
    return e;
}

void Game::spawn_wave_enemies()
{
    const Vec2 c = ship_.pos;
    auto spot = [&]() {
        for (int tries = 0; tries < 64; ++tries) {
            Vec2 p{rng_.range(0, w_), rng_.range(0, h_)};
            if (torus_distance(p, c, w_, h_) > 300) return p;
        }
        return wrap_point(c + Vec2{w_ * 0.5, h_ * 0.5}, w_, h_);
    };
    auto vel = [&](double lo, double hi) { return from_angle(rng_.range(0, 2 * kPi)) * (rng_.range(lo, hi) * plan_.speed); };
    for (int i = 0; i < plan_.cubes; ++i) enemies_.push_back(make_enemy(Kind::Cube, 3, spot(), vel(40, 70)));
    for (int i = 0; i < plan_.frames; ++i) enemies_.push_back(make_enemy(Kind::Frame, 3, spot(), vel(50, 80)));
    for (int i = 0; i < plan_.spikers; ++i) enemies_.push_back(make_enemy(Kind::Spiker, 2, spot(), vel(45, 65)));
    for (int i = 0; i < plan_.hexes; ++i) enemies_.push_back(make_enemy(Kind::Hex, 2, spot(), vel(55, 75)));
    for (int i = 0; i < plan_.gyros; ++i) enemies_.push_back(make_enemy(Kind::Gyro, 2, spot(), vel(100, 120)));
    for (int i = 0; i < plan_.prisms; ++i) enemies_.push_back(make_enemy(Kind::Prism, 2, spot(), vel(35, 50)));
}

int Game::enemies_left() const
{
    int n = 0;
    for (const auto &e : enemies_) {
        if (e.alive && kind_counts_for_wave(e.kind)) ++n;
    }
    return n;
}

void Game::add_score(long points)
{
    if (points <= 0) return;
    score_ += points;
    while (score_ >= next_extra_) {
        if (lives_ < kMaxLives) {
            ++lives_;
            events_.push_back(Event::ExtraLife);
        }
        next_extra_ += kExtraLifeEvery;
    }
}

void Game::burst(Vec2 at, Vec2 vel, int color, int count, double size, double speed)
{
    for (int i = 0; i < count; ++i) {
        Shard s;
        s.pos = at + from_angle(rng_.range(0, 2 * kPi)) * rng_.range(0, size * 0.5);
        s.vel = vel * 0.4 + from_angle(rng_.range(0, 2 * kPi)) * (rng_.range(40, 210) * speed);
        s.angle = rng_.range(0, 2 * kPi);
        s.spin = rng_.range(-9, 9);
        s.len = rng_.range(size * 0.18, size * 0.5);
        s.max_life = rng_.range(0.6, 1.3) * (speed > 1.0 ? 1.4 : 1.0);
        s.color = color;
        shards_.push_back(s);
    }
}

void Game::destroy_enemy(size_t index)
{
    if (index >= enemies_.size() || !enemies_[index].alive) return;
    Enemy dead = enemies_[index];
    enemies_[index].alive = false;
    ++hits_;
    add_score(kind_points(dead.kind, dead.size));
    const bool large = dead.radius >= 30;
    events_.push_back(large ? Event::HitLarge : Event::HitSmall);
    if (dead.kind == Kind::Crate) {
        shield_ = 1.0;
        events_.push_back(Event::CrateCaught);
        if (dead.size >= 2) {
            if (lives_ < kMaxLives) {
                ++lives_;
                events_.push_back(Event::ExtraLife);
            } else {
                add_score(1000);
            }
            popup(dead.pos, PopupKind::Life, 0);
        } else {
            popup(dead.pos, PopupKind::Crate, kind_points(Kind::Crate, 1));
        }
    }
    add_shake(dead.kind == Kind::Crate ? 0.0 : (large ? 0.34 : 0.12));
    debris(dead.pos, dead.vel, dead.kind == Kind::Crate && dead.size >= 2 ? kYellow : kind_color(dead.kind),
           large ? 7 : (dead.radius >= 17 ? 5 : 3), dead.radius * 0.95);
    burst(dead.pos, dead.vel, kind_color(dead.kind), large ? 18 : 10, dead.radius * 1.6);
    if (large) rings_.push_back({dead.pos, 0.0, 0.45, dead.radius * 1.8, kind_color(dead.kind)});
    if (dead.kind == Kind::Frame || dead.kind == Kind::Hex || dead.kind == Kind::Prism) {
        burst(dead.pos, dead.vel, kRed, large ? 6 : 3, dead.radius);
    }

    std::vector<Enemy> kids;
    const double speed = length(dead.vel);
    const double heading = speed > 1e-6 ? std::atan2(dead.vel.y, dead.vel.x) : rng_.range(0, 2 * kPi);
    if ((dead.kind == Kind::Cube || dead.kind == Kind::Frame) && dead.size > 1) {
        const double kid_speed = speed * 1.25 + 20.0;
        for (int side = -1; side <= 1; side += 2) {
            const double a = heading + side * rng_.range(0.35, 0.9);
            kids.push_back(make_enemy(dead.kind, dead.size - 1, dead.pos, from_angle(a) * kid_speed));
        }
    } else if (dead.kind == Kind::Spiker) {
        for (int i = 0; i < 3; ++i) {
            const double a = heading + i * (2 * kPi / 3) + rng_.range(-0.2, 0.2);
            kids.push_back(make_enemy(Kind::Shard, 1, dead.pos, from_angle(a) * (90 * plan_.speed)));
        }
    } else if (dead.kind == Kind::Hex) {
        for (int side = -1; side <= 1; side += 2) {
            const double a = heading + side * kPi * 0.5;
            kids.push_back(make_enemy(Kind::Dart, 1, dead.pos, from_angle(a) * (120 * plan_.speed)));
        }
    }
    family_kill(dead);
    if (kids.size() >= 2) {
        Family f;
        f.id = next_family_++;
        f.size = int(kids.size());
        families_.push_back(f);
        for (auto &k : kids) {
            k.family = f.id;
            k.grazed = true;  // pieces of a split never pay a graze
        }
    }
    for (auto &k : kids) {
        // Keep children apart so they read as two pieces at once.
        k.pos = wrap_point(k.pos + k.vel * (dead.radius * 0.5 / std::max(1.0, length(k.vel))), w_, h_);
        enemies_.push_back(k);
    }
}

// Split-family combo: kill every piece of one split within kComboWindow.
void Game::family_kill(const Enemy &dead)
{
    if (dead.family == 0) return;
    for (auto &f : families_) {
        if (f.id != dead.family || f.done) continue;
        if (f.kills == 0) f.first_t = play_time_;
        if (play_time_ - f.first_t > kComboWindow) {
            f.done = true;  // too slow
            return;
        }
        if (++f.kills >= f.size) {
            f.done = true;
            chain_ = (play_time_ - chain_t_ <= kChainWindow) ? std::min(chain_ + 1, kMaxChain) : 1;
            chain_t_ = play_time_;
            const long bonus = kComboBase * chain_;
            add_score(bonus);
            popup(dead.pos, PopupKind::Combo, bonus, chain_);
            events_.push_back(Event::Combo);
        }
        return;
    }
}

void Game::lose_ship()
{
    if (phase_ == Phase::Dying || phase_ == Phase::GameOver) return;
    if (ship_.alive) {
        ship_.alive = false;
        burst(ship_.pos, ship_.vel, kGreen, 34, 50, 1.6);
        burst(ship_.pos, ship_.vel, kWhite, 12, 34, 2.0);
        burst(ship_.pos, ship_.vel, kOrange, 10, 24, 1.2);
        rings_.push_back({ship_.pos, 0.0, 0.9, 150.0, kGreen});
        rings_.push_back({ship_.pos, -0.15, 0.7, 90.0, kWhite});
        debris(ship_.pos, ship_.vel, kGreen, 8, 30);
        debris(ship_.pos, ship_.vel, kWhite, 4, 22);
        add_shake(0.9);
    }
    shield_on_ = false;
    lives_ = std::max(0, lives_ - 1);
    events_.push_back(Event::ShipLost);
    phase_ = Phase::Dying;
    phase_t_ = 0.0;
}

bool Game::center_clear() const
{
    const Vec2 c{w_ * 0.5, h_ * 0.5};
    for (const auto &e : enemies_) {
        if (e.alive && torus_distance(c, e.pos, w_, h_) < kSafeRadius + e.radius) return false;
    }
    for (const auto &b : bullets_) {
        if (b.hostile && torus_distance(c, b.pos, w_, h_) < kSafeRadius) return false;
    }
    return true;
}

void Game::fire()
{
    int mine = 0;
    for (const auto &b : bullets_) {
        if (!b.hostile) ++mine;
    }
    if (mine >= kMaxPlayerBullets) return;
    const Vec2 dir = from_angle(ship_.angle);
    Bullet b;
    b.pos = wrap_point(ship_.pos + dir * (kShipRadius + 4), w_, h_);
    b.vel = dir * kBulletSpeed + ship_.vel * 0.5;
    b.life = kBulletLife;
    bullets_.push_back(b);
    ++shots_;
    if (phase_ == Phase::Playing) ++wave_shots_;
    events_.push_back(Event::PlayerShot);
}

void Game::update_ships(const Input &in)
{
    if (phase_ == Phase::Tunnel) {
        // Hyperspace: the ship holds the centre, nose up; the stick only leans the tunnel.
        shield_on_ = false;
        shield_ = std::min(1.0, shield_ + kShieldRecharge * kStep);
        lean_ += (clamp(in.turn, -1.0, 1.0) - lean_) * std::min(1.0, 4.0 * kStep);
        ship_.vel = {0, 0};
        ship_.pos = {w_ * 0.5, h_ * 0.5};
        ship_.angle += angle_diff(ship_.angle, -kPi * 0.5) * std::min(1.0, 6.0 * kStep);
        ship_.thrusting = true;
        fire_held_ = in.fire;
        return;
    }
    const bool can_fly = ship_.alive && phase_ != Phase::Dying && phase_ != Phase::GameOver && phase_ != Phase::Respawn;
    shield_on_ = can_fly && in.shield && shield_ > 0.02;
    if (shield_on_) {
        shield_ = std::max(0.0, shield_ - kShieldDrain * kStep);
    } else {
        shield_ = std::min(1.0, shield_ + kShieldRecharge * kStep);
    }
    if (!can_fly) {
        fire_held_ = in.fire;
        return;
    }
    const double turn = clamp(in.turn, -1.0, 1.0);
    const double drag = std::exp(-kDrag * kStep);
    bool want_fire = false;
    if (in.fire && (!fire_held_ ? ship_.fire_cool <= kAutoFire - kFireGap : ship_.fire_cool <= 0.0)) {
        want_fire = true;
    }
    fire_held_ = in.fire;

    ship_.angle += turn * kTurnRate * kStep;
    if (in.thrust) ship_.vel = ship_.vel + from_angle(ship_.angle) * (kThrust * kStep);
    ship_.vel = ship_.vel * drag;
    const double sp = length(ship_.vel);
    if (sp > kMaxSpeed) ship_.vel = ship_.vel * (kMaxSpeed / sp);
    ship_.pos = wrap_point(ship_.pos + ship_.vel * kStep, w_, h_);
    ship_.thrusting = in.thrust;
    ship_.fire_cool = std::max(0.0, ship_.fire_cool - kStep);
    if (want_fire) {
        fire();
        ship_.fire_cool = kAutoFire;
    }
}

void Game::update_enemies()
{
    // The live ship, for the enemies that hunt.
    auto target = [&](Vec2 from, Vec2 *out) {
        if (!ship_.alive || phase_ == Phase::Respawn || phase_ == Phase::Dying || phase_ == Phase::GameOver) return false;
        *out = ship_.pos;
        (void)from;
        return true;
    };

    const size_t count = enemies_.size();
    for (size_t i = 0; i < count; ++i) {
        Enemy &e = enemies_[i];
        if (!e.alive) continue;
        e.rx += e.vrx * kStep;
        e.ry += e.vry * kStep;
        e.rz += e.vrz * kStep;
        Vec2 tp;
        switch (e.kind) {
        case Kind::Shard:
        case Kind::Dart:
            if (target(e.pos, &tp)) {
                const bool dart = e.kind == Kind::Dart;
                const double accel = dart ? 240.0 : 70.0;
                const double top = (dart ? 250.0 : 150.0) * plan_.speed;
                Vec2 d = torus_delta(e.pos, tp, w_, h_);
                const double len = std::max(1.0, length(d));
                e.vel = e.vel + d * (accel * kStep / len);
                const double sp = length(e.vel);
                if (sp > top) e.vel = e.vel * (top / sp);
                if (dart) e.rz = std::atan2(e.vel.y, e.vel.x);
            }
            break;
        case Kind::Gyro: {
            e.timer += kStep;
            const double sign = std::fmod(e.timer, 6.0) < 3.0 ? 1.0 : -1.0;
            e.vel = rotate(e.vel, sign * 0.9 * kStep);
            break;
        }
        case Kind::Prism:
            e.timer -= kStep;
            if (e.timer <= 0.0) {
                e.timer = plan_.prism_fire;
                if (phase_ == Phase::Playing && target(e.pos, &tp)) {
                    Vec2 d = torus_delta(e.pos, tp, w_, h_);
                    const double a = std::atan2(d.y, d.x) + rng_.range(-0.12, 0.12);
                    Bullet b;
                    b.pos = e.pos + from_angle(a) * (e.radius + 4);
                    b.vel = from_angle(a) * 300.0;
                    b.life = 2.2;
                    b.hostile = true;
                    bullets_.push_back(b);
                    events_.push_back(Event::EnemyShot);
                }
            }
            break;
        case Kind::Crate:
            e.timer += kStep;
            break;
        default:
            break;
        }
        if (e.kind == Kind::Crate) {
            e.pos = e.pos + e.vel * kStep;  // crosses once, no wrap
            if (e.pos.x < -60 || e.pos.x > w_ + 60 || e.timer > 20) e.alive = false;
        } else {
            e.pos = wrap_point(e.pos + e.vel * kStep, w_, h_);
        }
    }
}

void Game::update_bullets()
{
    for (auto &b : bullets_) {
        const Vec2 step = b.vel * kStep;
        const Vec2 from = b.pos;
        b.pos = wrap_point(b.pos + step, w_, h_);
        b.life -= kStep;
        if (b.life <= 0) continue;
        if (!b.hostile) {
            for (size_t i = 0; i < enemies_.size(); ++i) {
                const Enemy &e = enemies_[i];
                if (!e.alive) continue;
                if (swept_hit(from, step, e.pos, e.radius, w_, h_)) {
                    spark(b.pos, e.kind == Kind::Crate ? kYellow : kWhite);
                    ++wave_hits_;
                    destroy_enemy(i);
                    b.life = 0;
                    break;
                }
            }
        } else if ((phase_ == Phase::Playing || phase_ == Phase::WaveIntro) && ship_.alive) {
            const double r = shield_on_ ? kShieldRadius : kShipRadius * 0.8;
            if (swept_hit(from, step, ship_.pos, r, w_, h_)) {
                b.life = 0;
                if (shield_on_) {
                    events_.push_back(Event::ShieldBump);
                    spark(b.pos, kCyan, 6, 14);
                    add_shake(0.1);
                } else if (invuln_ <= 0) {
                    lose_ship();
                }
            } else if (phase_ == Phase::Playing && !shield_on_ && invuln_ <= 0 && !b.grazed) {
                const double d = torus_distance(b.pos, ship_.pos, w_, h_);
                if (d < kShipRadius * 0.8 + kGrazeBand) {
                    b.grazed = true;
                    graze_total_ += kGrazePoints;
                    add_score(kGrazePoints);
                    popup(ship_.pos + Vec2{0, -28}, PopupKind::Graze, kGrazePoints);
                    events_.push_back(Event::Graze);
                }
            }
        }
    }
    bullets_.erase(std::remove_if(bullets_.begin(), bullets_.end(), [](const Bullet &b) { return b.life <= 0; }), bullets_.end());
}

// A close pass at an enemy, without touching it, pays a small bonus once.
void Game::graze()
{
    if (phase_ != Phase::Playing || !ship_.alive || shield_on_ || invuln_ > 0) return;
    for (auto &e : enemies_) {
        if (!e.alive || e.grazed) continue;
        if (e.kind == Kind::Crate || e.kind == Kind::Shard || e.kind == Kind::Dart) continue;  // pickups and hunters
        const double touch = kShipRadius * 0.85 + e.radius * 0.85;
        const double d = torus_distance(ship_.pos, e.pos, w_, h_);
        if (d > touch && d < touch + kGrazeBand) {
            e.grazed = true;
            graze_total_ += kGrazePoints;
            add_score(kGrazePoints);
            popup(ship_.pos + Vec2{0, -28}, PopupKind::Graze, kGrazePoints);
            events_.push_back(Event::Graze);
        }
    }
}

void Game::collide()
{
    if (phase_ != Phase::Playing && phase_ != Phase::WaveIntro) return;
    if (!ship_.alive) return;
    for (size_t i = 0; i < enemies_.size(); ++i) {
        Enemy &e = enemies_[i];
        if (!e.alive) continue;
        const double r = shield_on_ ? kShieldRadius : kShipRadius * 0.85;
        if (!circles_touch(ship_.pos, r, e.pos, e.radius * 0.85, w_, h_)) continue;
        if (e.kind == Kind::Crate) {
            destroy_enemy(i);
            continue;
        }
        if (shield_on_) {
            Vec2 n = torus_delta(ship_.pos, e.pos, w_, h_);
            const double len = std::max(1e-6, length(n));
            n = n * (1.0 / len);
            const double closing = dot(e.vel - ship_.vel, n);
            if (closing < 0) e.vel = e.vel - n * (2.0 * closing);
            e.pos = wrap_point(ship_.pos + n * (r + e.radius * 0.85 + 1.0), w_, h_);
            shield_ = std::max(0.0, shield_ - 0.08);
            events_.push_back(Event::ShieldBump);
            spark(ship_.pos + n * r, kCyan, 6, 14);
            add_shake(0.15);
        } else if (invuln_ <= 0) {
            destroy_enemy(i);
            lose_ship();
            return;
        }
    }
}

void Game::clear_wave()
{
    tally_ = ClearTally{};
    tally_.wave = wave_;
    tally_.shots = wave_shots_;
    tally_.hits = wave_hits_;
    tally_.percent = accuracy_percent(wave_shots_, wave_hits_);
    tally_.wave_bonus = 100L * wave_;
    tally_.accuracy_bonus = accuracy_bonus(wave_shots_, wave_hits_);
    if (sector_end(wave_)) {
        tally_.sector = sector_of(wave_);
        tally_.sector_bonus = sector_bonus(tally_.sector);
    }
    events_.push_back(Event::WaveClear);
    if (tally_.accuracy_bonus > 0 || tally_.sector_bonus > 0) events_.push_back(Event::Bonus);
    add_score(tally_.wave_bonus + tally_.accuracy_bonus + tally_.sector_bonus);
    wave_shots_ = wave_hits_ = 0;
    enemies_.clear();  // any Crate still crossing leaves with the wave
    bullets_.erase(std::remove_if(bullets_.begin(), bullets_.end(), [](const Bullet &b) { return b.hostile; }), bullets_.end());
    families_.clear();
    phase_ = Phase::Rest;
    phase_t_ = 0.0;
}

void Game::step(const Input &in)
{
    events_.clear();
    const bool fire_edge = in.fire && !fire_held_;
    phase_t_ += kStep;
    if (phase_ != Phase::GameOver) play_time_ += kStep;
    if (invuln_ > 0) invuln_ = std::max(0.0, invuln_ - kStep);

    update_ships(in);
    update_enemies();
    update_bullets();
    collide();
    graze();

    shake_ = std::max(0.0, shake_ - kShakeDecay * kStep);
    if (tip_ != 0) {
        tip_t_ += kStep;
        if (tip_t_ > kCrateTip) tip_ = 0;
    }
    for (auto &d : debris_) {
        d.pos = wrap_point(d.pos + d.vel * kStep, w_, h_);
        d.vel = d.vel * std::exp(-0.8 * kStep);
        d.angle += d.spin * kStep;
        d.life += kStep;
    }
    debris_.erase(std::remove_if(debris_.begin(), debris_.end(), [](const Debris &d) { return d.life >= d.max_life; }), debris_.end());
    for (auto &s : sparks_) s.life += kStep;
    sparks_.erase(std::remove_if(sparks_.begin(), sparks_.end(), [](const Spark &s) { return s.life >= s.max_life; }), sparks_.end());
    for (auto &pp : popups_) {
        pp.life += kStep;
        pp.pos.y -= 26.0 * kStep;
    }
    popups_.erase(std::remove_if(popups_.begin(), popups_.end(), [](const Popup &pp) { return pp.life >= pp.max_life; }), popups_.end());
    families_.erase(std::remove_if(families_.begin(), families_.end(),
                                   [&](const Family &f) { return f.done || (f.kills > 0 && play_time_ - f.first_t > kComboWindow); }),
                    families_.end());

    for (auto &s : shards_) {
        s.pos = wrap_point(s.pos + s.vel * kStep, w_, h_);
        s.vel = s.vel * std::exp(-1.2 * kStep);
        s.angle += s.spin * kStep;
        s.life += kStep;
    }
    shards_.erase(std::remove_if(shards_.begin(), shards_.end(), [](const Shard &s) { return s.life >= s.max_life; }), shards_.end());
    for (auto &r : rings_) r.life += kStep;
    rings_.erase(std::remove_if(rings_.begin(), rings_.end(), [](const Ring &r) { return r.life >= r.max_life; }), rings_.end());
    enemies_.erase(std::remove_if(enemies_.begin(), enemies_.end(), [](const Enemy &e) { return !e.alive; }), enemies_.end());

    switch (phase_) {
    case Phase::WaveIntro:
        if (phase_t_ >= kIntroTime) {
            spawn_wave_enemies();
            phase_ = Phase::Playing;
            phase_t_ = 0.0;
        }
        break;
    case Phase::Playing:
        if (enemies_left() == 0) {
            clear_wave();
        } else if (plan_.crate_chance > 0) {
            bool crate = false;
            for (const auto &e : enemies_) crate = crate || e.kind == Kind::Crate;
            if (!crate && rng_.unit() < plan_.crate_chance * kStep) spawn_crate();
        }
        break;
    case Phase::Dying:
        if (phase_t_ >= kDyingTime) {
            phase_ = lives_ > 0 ? Phase::Respawn : Phase::GameOver;
            phase_t_ = 0.0;
        }
        break;
    case Phase::Respawn:
        if (center_clear() || phase_t_ > 4.0) {
            place_ship_at_center();
            invuln_ = kRespawnInvuln;
            phase_ = Phase::Playing;
            phase_t_ = 0.0;
            if (enemies_left() == 0) clear_wave();
        }
        break;
    case Phase::Rest:
        if (phase_t_ >= kRestTime) {
            if (sector_end(wave_)) {
                phase_ = Phase::Tunnel;
                phase_t_ = 0.0;
                tunnel_skipped_ = false;
                lean_ = 0.0;
                bullets_.clear();
                events_.push_back(Event::TunnelStart);
            } else {
                start_wave(wave_ + 1);
            }
        }
        break;
    case Phase::Tunnel:
        if (fire_edge && phase_t_ >= kTunnelSkipAfter) tunnel_skipped_ = true;
        if (phase_t_ >= kTunnelTime || tunnel_skipped_) {
            ship_.thrusting = false;
            start_wave(wave_ + 1);
        }
        break;
    case Phase::GameOver:
        break;
    }
}

Input autopilot(const Game &g, double t)
{
    Input in;
    const Ship &me = g.ship();
    if (!me.alive) return in;
    const double w = g.world_w(), h = g.world_h();
    const Enemy *best = nullptr;
    double best_d = 1e18;
    for (const auto &e : g.enemies()) {
        const double d = torus_distance(me.pos, e.pos, w, h) - e.radius;
        if (d < best_d) {
            best_d = d;
            best = &e;
        }
    }
    if (!best) {
        in.turn = std::sin(t * 0.7) * 0.3;
        return in;
    }
    const Vec2 d0 = torus_delta(me.pos, best->pos, w, h);
    const double flight = length(d0) / kBulletSpeed;
    const Vec2 aim = d0 + best->vel * flight;
    const double want = std::atan2(aim.y, aim.x);
    const double diff = angle_diff(me.angle, want);
    in.turn = clamp(diff * 3.0, -1.0, 1.0);
    in.fire = std::fabs(diff) < 0.2 && std::fmod(t, 0.3) < 0.15;
    in.thrust = best_d > 420 && length(me.vel) < 120 && std::fabs(diff) < 0.5;
    in.shield = best_d < 60 && g.shield() > 0.2;
    return in;
}

}  // namespace space
