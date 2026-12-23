// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "game.hpp"

#include "hitshape.hpp"

#include <algorithm>
#include <cmath>

namespace space {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kTurnRate = 4.6;        // rad/s
constexpr double kThrust = 430.0;        // units/s^2
constexpr double kMaxSpeed = 540.0;
constexpr double kDrag = 0.6;            // velocity *= exp(-kDrag * dt) (was 0.42, C1: the ship stops sooner)
constexpr double kBulletSpeed = 660.0;
constexpr double kBulletLife = 0.9;
constexpr double kFireGap = 0.12;        // minimum gap between presses
constexpr double kShieldRadius = 27.0;
constexpr double kShieldDrain = 0.5;     // per second while held
constexpr double kShieldRecharge = 0.08;  // was 0.09 (LS-04)
constexpr double kCrateShield = 0.5;     // a crate tops the shield up by half, was a full refill (LS-04)
constexpr double kDyingTime = 1.6;
constexpr double kRespawnInvuln = 2.5;
constexpr double kSafeRadius = 170.0;
constexpr double kSteerGain = 6.0;       // point-to-steer: full turn rate until within ~0.17 rad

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
    // One slow-firing Prism from kFirstPrismWave, so the first boss is not the first shot fired
    // and waves 2-4 climb instead of sitting flat.
    p.prisms = w >= kFirstPrismWave ? std::min(3, 1 + (w - 3 > 0 ? (w - 3) / 3 : 0)) : 0;
    // More pressure early (P1): waves 3-4 get a second Prism.
    if (w == 3 || w == 4) p.prisms = std::max(p.prisms, 2);
    p.speed = std::min(2.0, 1.0 + 0.06 * (w - 1));
    p.prism_fire = std::max(1.2, 4.4 - 0.15 * (w - 3));  // was 4.0 - 0.2 (w - 6) (LS-04, LS-05)
    if (w == 3 || w == 4) p.prism_fire *= 0.85;  // waves 3-4: the Prisms fire a little sooner (P1)
    // The wave just before a mothership (from sector 2) presses harder: its
    // Prisms fire sooner (B1). Counts are left alone so totals never drop.
    if (wave_in_sector(w) == kWavesPerSector - 1 && sector_of(w) >= 2) p.prism_fire = std::max(1.0, p.prism_fire * 0.8);
    p.crate_chance = w >= 2 ? std::min(0.05, 0.012 + 0.004 * (w - 2)) : 0.0;
    static_assert(sizeof(kSectorRamp) / sizeof(kSectorRamp[0]) == kWavesPerSector, "one ramp step per wave in a sector");
    const double ramp = kSectorRamp[wave_in_sector(w) - 1];
    p.speed = std::min(kMaxPlanSpeed, p.speed * ramp);
    p.prism_fire = std::max(1.2, p.prism_fire / ramp);
    // Late variety (P2): once the counts have filled up (wave 11 on), each
    // sector theme trades enemies for others and shapes its waves differently,
    // so later sectors do not all play alike. Trades keep the total.
    if (w >= 11 && !boss_wave(w)) {
        const int th = sector_theme(sector_of(w));
        const int slot = wave_in_sector(w);  // 1..4
        auto trade = [&](int &from, int &to, int n) {
            n = std::min(n, from);
            from -= n;
            to += n;
        };
        switch (th) {
        case 0:  // swarms of small splitters
            trade(p.frames, p.cubes, 2);
            break;
        case 1:  // hunter packs (Spikers shatter into Shards, Hexes release Darts)
            trade(p.cubes, p.spikers, 2);
            if (slot >= 3) trade(p.frames, p.hexes, 1);
            break;
        case 2:  // gun lines: more Prisms, fewer bodies
            trade(p.cubes, p.prisms, 1);
            p.prism_fire = std::max(1.0, p.prism_fire * 0.92);
            break;
        case 3:  // fast curving Gyros, more of them later in the sector
            trade(p.cubes, p.gyros, slot);
            p.speed = std::min(kMaxPlanSpeed, p.speed * 1.05);
            break;
        case 4:  // big splitting Frames and Hexes
            trade(p.cubes, p.frames, 2);
            trade(p.spikers, p.hexes, 1);
            break;
        default:  // mixed rush, faster
            trade(p.frames, p.gyros, 1);
            trade(p.cubes, p.spikers, 1);
            p.speed = std::min(kMaxPlanSpeed, p.speed * 1.08);
            break;
        }
    }
    // Late-sector extras, conservative: one tethered pair on wave 2 of sector 3+,
    // and a gravity well on wave 3. Two cubes come out so the wave total holds.
    if (w >= 12 && !boss_wave(w) && sector_of(w) >= 3) {
        const int slot = wave_in_sector(w);
        if (slot == 2) {
            p.twins = 1;
            p.cubes = std::max(0, p.cubes - 2);
        } else if (slot == 3) {
            p.well = true;
        }
    }
    return p;
}

double intro_time(int wave) { return wave <= 3 ? kEarlyIntroTime : kIntroTime; }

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
    case Kind::Core: return kCoreRadius;
    case Kind::Pod: return kPodRadius;
    case Kind::Tether: return 22;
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
    case Kind::Core: return 2000;
    case Kind::Pod: return 300;
    case Kind::Tether: return 180;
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

bool boss_wave(int wave) { return sector_end(wave); }
// The first mothership carries 3 pods (was 4, round 3 B1); then 5, 6, ... up to 8.
int boss_pods(int sector)
{
    const int s = std::max(1, sector);
    return s == 1 ? 3 : std::min(8, 3 + s);
}
int pod_hp(int sector) { return 3 + std::max(1, sector) / 2; }
int core_hp(int sector) { return 12 + 4 * std::max(1, sector); }
Kind pod_peel(int slot)
{
    static const Kind k[3] = {Kind::Frame, Kind::Hex, Kind::Spiker};
    return k[((slot % 3) + 3) % 3];
}
bool pod_fires(int slot) { return ((slot % 3) + 3) % 3 != 2; }
double pod_fire_gap(int sector)
{
    const int s = std::max(1, sector);
    const int n = boss_pods(s);
    int firing = 0;
    for (int i = 0; i < n; ++i) firing += pod_fires(i) ? 1 : 0;
    return kPodFireGap[std::min(s, 3) - 1] * std::max(1.0, double(firing) / kPodFireFull);
}
// 300 up to sector 3, +6 a sector to 360 at sector 13; past sector 5 expert runs
// keep meeting faster shots, +4 a sector more, capped at 400 (B4).
double enemy_shot_speed(int sector)
{
    const int s = std::max(1, sector);
    const double base = std::min(360.0, 300.0 + 6.0 * std::max(0, s - 3));
    return std::min(400.0, base + 4.0 * std::max(0, s - 5));
}

bool apex_boss(int sector) { return std::max(1, sector) > 6; }

BossTrait boss_trait(int sector)
{
    if (!apex_boss(sector)) return BossTrait(sector_theme(sector));
    // Past sector 6 the mothership borrows two earlier signatures.
    static const BossTrait kA[] = {BossTrait::Reverse, BossTrait::Split, BossTrait::Twin,
                                   BossTrait::Seekers, BossTrait::Split, BossTrait::Twin};
    return kA[(std::max(7, sector) - 7) % 6];
}

BossTrait boss_trait_b(int sector)
{
    if (!apex_boss(sector)) return BossTrait::Plain;
    static const BossTrait kB[] = {BossTrait::Seekers, BossTrait::Jump, BossTrait::Reverse,
                                   BossTrait::Jump, BossTrait::Seekers, BossTrait::Jump};
    return kB[(std::max(7, sector) - 7) % 6];
}

const char *boss_trait_name(BossTrait t)
{
    switch (t) {
    case BossTrait::Plain: return "THE WHEEL";
    case BossTrait::Reverse: return "REVERSING RING";
    case BossTrait::Split: return "SPLITTING CORE";
    case BossTrait::Twin: return "MIRROR TWIN";
    case BossTrait::Seekers: return "HUNTING PODS";
    case BossTrait::Jump: return "WARP JUMPS";
    }
    return "";
}

int core_fan_shots(const Game &g, const Enemy &core)
{
    if (g.pods_left() > 0) return 3;
    if (core.half != 0) return 3;  // each half of a split core fans 3
    return std::min(kCoreFanMax, g.sector() <= 1 ? kFirstCoreFan : 4 + g.sector());
}

double core_fan_spread(const Game &g, const Enemy &core)
{
    if (g.pods_left() > 0 || core.half != 0) return 0.5;
    return 0.95;
}

std::string boss_name(int sector)
{
    if (apex_boss(sector)) return "THE APEX";
    static const char *names[kThemeCount] = {"CARRIER ARGUS", "DREADNOUGHT VESTA", "HIVE OF KORR",
                                             "WARDEN NOX",    "THE OBSERVER",      "SOLAR TYRANT"};
    return names[sector_theme(sector)];
}

double attack_charge(const Enemy &e)
{
    double window = 0.0;
    if (e.kind == Kind::Prism || (e.kind == Kind::Pod && pod_fires(e.slot))) window = kTelegraph;
    if (e.kind == Kind::Core) window = kCoreTelegraph;
    if (window <= 0.0 || !e.alive || e.timer >= window) return 0.0;
    return clamp(1.0 - std::max(0.0, e.timer) / window, 0.0, 1.0);
}

int held_back(int wave)
{
    if (wave < 4 || boss_wave(wave)) return 0;
    return std::max(1, wave_plan(wave).total() / 4);
}

double life_crate_chance(int wave)
{
    if (wave < 3) return 0.0;
    return std::min(kGoldCrateMax, kGoldCrateBase + kGoldCrateStep * (wave - 3));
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
    // Lower tiers (was 50/65/80, B5): bots and players sit around 41-57%.
    if (pct >= 75) return 1000;
    if (pct >= 60) return 500;
    if (pct >= 45) return 250;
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
    case Kind::Core: return kOrange;
    case Kind::Pod: return kOrange;
    case Kind::Tether: return kCyan;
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

const char *mode_name(GameMode m)
{
    switch (m) {
    case GameMode::Endless: return "ENDLESS";
    case GameMode::ScoreAttack: return "SCORE ATTACK";
    case GameMode::Gauntlet: return "GAUNTLET";
    case GameMode::BossRush: return "BOSS RUSH";
    }
    return "ENDLESS";
}

const char *mode_id(GameMode m)
{
    switch (m) {
    case GameMode::Endless: return "endless";
    case GameMode::ScoreAttack: return "attack";
    case GameMode::Gauntlet: return "gauntlet";
    case GameMode::BossRush: return "bossrush";
    }
    return "endless";
}

const char *mode_blurb(GameMode m)
{
    switch (m) {
    case GameMode::Endless: return "THE CLASSIC RUN: SECTOR AFTER SECTOR UNTIL THE LAST SHIP";
    case GameMode::ScoreAttack: return "150 SECONDS, PLUS 8 PER WAVE CLEARED; A LOST SHIP COSTS 15";
    case GameMode::Gauntlet: return "WAVES 1 TO 10 AND TWO MOTHERSHIPS, ONE SHIP: CLEAR THEM ALL";
    case GameMode::BossRush: return "THE FIRST FOUR MOTHERSHIPS, BACK TO BACK";
    }
    return "";
}

GameMode parse_mode(const std::string &id)
{
    for (int i = 0; i < kModeCount; ++i)
        if (id == mode_id(GameMode(i))) return GameMode(i);
    return GameMode::Endless;
}

GameMode cycle_mode(GameMode m, int dir) { return GameMode(((int(m) + (dir < 0 ? -1 : 1)) % kModeCount + kModeCount) % kModeCount); }

int mode_first_wave(GameMode m) { return m == GameMode::BossRush ? kWavesPerSector : 1; }

int mode_next_wave(GameMode m, int wave) { return m == GameMode::BossRush ? wave + kWavesPerSector : wave + 1; }

bool mode_final_wave(GameMode m, int wave)
{
    if (m == GameMode::Gauntlet) return wave >= kGauntletWaves;
    if (m == GameMode::BossRush) return wave >= kWavesPerSector * kBossRushBosses;
    return false;
}

void Game::begin(GameMode m)
{
    mode_ = m;
    won_ = time_up_ = false;
    bosses_down_ = waves_cleared_ = 0;
    attack_left_ = m == GameMode::ScoreAttack ? kAttackTime : 0.0;
    if (m == GameMode::BossRush) lives_ = kBossRushLives;
    if (m == GameMode::Gauntlet) lives_ = kGauntletLives;
    start_wave(mode_first_wave(m));
}

void Game::resize(double w, double h)
{
    if (w <= 0 || h <= 0) return;
    const double sx = w / w_, sy = h / h_;
    auto fix = [&](Vec2 &p) { p = wrap_point({p.x * sx, p.y * sy}, w, h); };
    // The poses the renderer blends from move with everything else, so the
    // first frame after a resize draws no jump.
    fix(ship_.pos);
    fix(ship_.prev_pos);
    for (auto &e : enemies_) {
        fix(e.pos);
        fix(e.prev_pos);
    }
    for (auto &b : bullets_) {
        fix(b.pos);
        fix(b.prev_pos);
    }
    for (auto &s : shards_) fix(s.pos);
    for (auto &d : debris_) fix(d.pos);
    for (auto &s : sparks_) fix(s.pos);
    for (auto &pp : popups_) fix(pp.pos);
    for (auto &gt : gates_) fix(gt.pos);
    for (auto &r : rings_) fix(r.pos);
    for (auto &f : split_flashes_) fix(f.pos);
    for (auto &u : unzips_) fix(u.pos);
    for (auto &sc : scorches_) fix(sc.pos);
    fix(punch_at_);
    fix(boss_at_);
    fix(trait_to_);
    fix(trait2_to_);
    fix(well_pos_);
    w_ = w;
    h_ = h;
}

void Game::place_ship_at_center()
{
    ship_ = Ship{};
    ship_.pos = {w_ * 0.5, h_ * 0.5};
}

// Lurking: a hunter Dart warps in through a gate, away from the ship.
void Game::spawn_hunter()
{
    if (boss_active() || gates_.size() >= 2) return;
    reserve_.push_back(make_enemy(Kind::Dart, 1, {0, 0}, {0, 0}));
    open_gate();
}

// Gauntlet and Boss Rush are the short challenge modes: their shooters keep up a heavier fire (B3).
double Game::mode_fire_scale() const { return mode_ == GameMode::Gauntlet || mode_ == GameMode::BossRush ? kModeFireGap : 1.0; }
double Game::mode_shot_scale() const { return mode_ == GameMode::Gauntlet || mode_ == GameMode::BossRush ? kModeShotSpeed : 1.0; }

void Game::start_wave(int wave)
{
    wave_ = std::max(1, wave);
    plan_ = wave_plan(wave_);
    // A mothership's arrival point is known from the start of its intro, so the
    // intro can show it coming in (L8).
    if (boss_wave(wave_)) boss_at_ = pick_boss_spot_rng();
    phase_ = Phase::WaveIntro;
    phase_t_ = 0.0;
    families_.clear();
    new_kinds_.clear();
    gates_.clear();
    reserve_.clear();
    const struct { Kind k; int n; } roster[] = {{Kind::Cube, plan_.cubes},   {Kind::Frame, plan_.frames}, {Kind::Spiker, plan_.spikers},
                                                {Kind::Hex, plan_.hexes},   {Kind::Gyro, plan_.gyros},   {Kind::Prism, plan_.prisms},
                                                {Kind::Tether, plan_.twins}};
    for (const auto &r : roster) {
        if (r.n > 0 && !seen_[size_t(r.k)]) {
            seen_[size_t(r.k)] = true;
            new_kinds_.push_back(r.k);
        }
    }
    well_on_ = false;
    lurk_t_ = 0.0;
    hunter_t_ = 0.0;
    // Reported at the end of the step that runs next (or this one), so a wave started
    // before the first step (a new game) is heard like every later one.
    wave_start_pending_ = true;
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
    // A burst of the same small award (grazes, crates) at one spot reads as one
    // growing number instead of a pile of overlapping ones.
    if (kind == PopupKind::Graze || kind == PopupKind::Crate) {
        for (auto &q : popups_) {
            if (q.kind == kind && q.life < 0.35 && std::fabs(q.pos.x - at.x) < 90 && std::fabs(q.pos.y - at.y) < 70) {
                q.value += value;
                q.life = std::min(q.life, 0.1);
                return;
            }
        }
    }
    if (popups_.size() > 12) popups_.erase(popups_.begin());
    // Popups born close together stack upwards, one text height apart, so none
    // of them sits on top of another.
    int crowd = 0;
    for (const auto &q : popups_) {
        if (q.life < 0.8 && std::fabs(q.pos.x - at.x) < 170 && std::fabs(q.pos.y - at.y) < 30 * (crowd + 1)) ++crowd;
    }
    at.y -= 30.0 * std::min(crowd, 4);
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
    // Gold crates come at the ship cap too; there they pay 1000 points instead.
    const bool life = rng_.unit() < life_crate_chance(wave_);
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
    if (k == Kind::Prism) e.timer = plan_.prism_fire * mode_fire_scale() * rng_.range(0.5, 1.0);
    if (k == Kind::Tether) {
        e.hp = kTetherHp;
        e.orbit_w = kTetherSpin0;
        e.vrz = rng_.range(1.4, 2.4);
    }
    e.aim = std::nan("");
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
    if (boss_wave(wave_)) {
        // The mothership comes with a light escort instead of the full roster.
        const int s = sector();
        for (int i = 0; i < 2; ++i) enemies_.push_back(make_enemy(Kind::Cube, 3, spot(), vel(40, 70)));
        if (s >= 2) enemies_.push_back(make_enemy(Kind::Frame, 3, spot(), vel(50, 80)));
        if (s >= 3) enemies_.push_back(make_enemy(Kind::Spiker, 2, spot(), vel(45, 65)));
        spawn_boss();
        return;
    }
    for (int i = 0; i < plan_.cubes; ++i) enemies_.push_back(make_enemy(Kind::Cube, 3, spot(), vel(40, 70)));
    for (int i = 0; i < plan_.frames; ++i) enemies_.push_back(make_enemy(Kind::Frame, 3, spot(), vel(50, 80)));
    for (int i = 0; i < plan_.spikers; ++i) enemies_.push_back(make_enemy(Kind::Spiker, 2, spot(), vel(45, 65)));
    for (int i = 0; i < plan_.hexes; ++i) enemies_.push_back(make_enemy(Kind::Hex, 2, spot(), vel(55, 75)));
    for (int i = 0; i < plan_.gyros; ++i) enemies_.push_back(make_enemy(Kind::Gyro, 2, spot(), vel(100, 120)));
    for (int i = 0; i < plan_.prisms; ++i) enemies_.push_back(make_enemy(Kind::Prism, 2, spot(), vel(35, 50)));
    // Some of the wave holds back and warps in through gates during play.
    const int held = std::min(held_back(wave_), int(enemies_.size()) - 1);
    for (int i = 0; i < held; ++i) {
        reserve_.insert(reserve_.begin(), enemies_.back());
        enemies_.pop_back();
    }
    gate_timer_ = 2.5;
    for (int i = 0; i < plan_.twins; ++i) spawn_tether_pair();
    if (plan_.well) place_well();
}

void Game::spawn_tether_pair()
{
    const Vec2 c = ship_.pos;
    Vec2 at{rng_.range(0, w_), rng_.range(0, h_)};
    for (int tries = 0; tries < 64; ++tries) {
        const Vec2 p{rng_.range(0, w_), rng_.range(0, h_)};
        if (torus_distance(p, c, w_, h_) > 320) {
            at = p;
            break;
        }
    }
    const Vec2 vel = from_angle(rng_.range(0, 2 * kPi)) * (rng_.range(38, 58) * plan_.speed);
    const int id = next_pair_++;
    const double phase = rng_.range(0, 2 * kPi);
    for (int side = 0; side < 2; ++side) {
        Enemy e = make_enemy(Kind::Tether, 1, at, vel);
        e.pair = id;
        e.orbit = phase + side * kPi;
        e.orbit_w = kTetherSpin0;
        e.pos = wrap_point(at + from_angle(e.orbit) * kTetherSpan, w_, h_);
        e.prev_pos = e.pos;
        enemies_.push_back(e);
    }
}

void Game::place_well()
{
    well_on_ = true;
    well_pos_ = {w_ * 0.5, h_ * 0.28};
    double best = -1;
    for (int tries = 0; tries < 48; ++tries) {
        const Vec2 p{rng_.range(w_ * 0.18, w_ * 0.82), rng_.range(h_ * 0.18, h_ * 0.82)};
        const double d = torus_distance(p, ship_.pos, w_, h_);
        if (d > best) {
            best = d;
            well_pos_ = p;
        }
        if (d > 340) break;
    }
}

Vec2 Game::well_accel(Vec2 p) const
{
    if (!well_on_) return {};
    const Vec2 d = torus_delta(p, well_pos_, w_, h_);
    const double r2 = dot(d, d);
    const double r = std::sqrt(r2);
    // The centre is not a parking spot: a deterministic outward nudge if anything
    // sits on the singularity itself.
    if (r < 1.0) return {kWellPush, 0.0};
    const Vec2 toward = d * (1.0 / r);
    double pull = std::min(kWellMaxAccel, kWellMass / (r2 + kWellSoft * kWellSoft));
    if (r < kWellCore) {
        // Fade the inward pull and add a small push-out, so an idle ship (and
        // drifting enemies) slide off the centre instead of settling there.
        pull *= r / kWellCore;
        const double push = kWellPush * (1.0 - r / kWellCore);
        const double net = std::clamp(pull - push, -kWellMaxAccel, kWellMaxAccel);
        return toward * net;
    }
    return toward * pull;
}

// Arrive in the upper or lower band, well inside the screen, away from the ship,
// so the whole mothership is in view when it comes in.
Vec2 Game::pick_boss_spot_rng()
{
    const Vec2 c = ship_.pos;
    Vec2 at{w_ * 0.5, h_ * 0.25};
    double best = -1;
    for (int tries = 0; tries < 48; ++tries) {
        // Low arrivals sit high enough that the mothership and its ring clear the
        // sector panel; 0.74 put the rim on the strip.
        const Vec2 p{rng_.range(w_ * 0.22, w_ * 0.78), rng_.unit() < 0.5 ? h_ * 0.26 : h_ * 0.71};
        const double d = torus_distance(p, c, w_, h_);
        if (d > best) {
            best = d;
            at = p;
        }
        if (d > 380) break;
    }
    return at;
}

void Game::spawn_boss()
{
    // Where the intro showed it coming in, unless the ship has flown there since.
    Vec2 at = boss_at_;
    if (torus_distance(at, ship_.pos, w_, h_) < 300) at = pick_boss_spot_rng();
    boss_at_ = at;
    trait_t_ = kTraitFirst;
    trait_tele_ = 0.0;
    trait_slot_ = -1;
    trait2_t_ = kTraitFirst + 3.2;
    trait2_tele_ = 0.0;
    trait2_slot_ = -1;
    ring_spin_ = ring_dir_ = 1.0;
    split_pending_ = false;
    twin_volley_ = 0;
    const int s = sector();
    Enemy core = make_enemy(Kind::Core, 1, at, from_angle(rng_.range(0, 2 * kPi)) * (32.0 + 3.0 * s));
    core.hp = core_hp(s);
    core.rx = core.ry = 0.0;
    core.vrx = 0.31;
    core.vry = 0.23;
    core.vrz = 0.33 + 0.03 * s;
    core.timer = 3.2 * mode_fire_scale();
    enemies_.push_back(core);
    const int n = boss_pods(s);
    int firing = 0;
    for (int i = 0; i < n; ++i) firing += pod_fires(i) ? 1 : 0;
    const double gap = pod_fire_gap(s) * mode_fire_scale();
    for (int i = 0, k = 0; i < n; ++i) {
        Enemy pod = make_enemy(Kind::Pod, 1, at, core.vel);
        pod.hp = pod_hp(s);
        pod.slot = i;
        // The firing pods share one rhythm, spread evenly across the gap, so
        // they fire one after another, never as a crossfire from the whole ring.
        pod.timer = kPodFirstShot + (pod_fires(i) ? gap * k++ / std::max(1, firing) : 0.0);
        pod.pos = wrap_point(at + from_angle(core.rz + 2 * kPi * i / n) * kPodOrbit, w_, h_);
        enemies_.push_back(pod);
    }
}

const Enemy *Game::core() const
{
    for (const auto &e : enemies_) {
        if (e.alive && e.kind == Kind::Core) return &e;
    }
    return nullptr;
}

int Game::pods_left() const
{
    int n = 0;
    for (const auto &e : enemies_) n += e.alive && e.kind == Kind::Pod;
    return n;
}

bool Game::red_alert() const
{
    return lives_ == 1 && phase_ != Phase::GameOver && phase_ != Phase::Dying;
}

void Game::punch(Vec2 at, double strength)
{
    if (punch_zoom() > strength * 0.7) return;  // a bigger punch is still playing
    punch_at_ = at;
    punch_s_ = strength;
    punch_t_ = 0.0;
}

double Game::punch_zoom() const
{
    if (punch_t_ > 1.0 || punch_s_ <= 0.0) return 0.0;
    const double rise = std::min(1.0, punch_t_ / 0.07);
    return punch_s_ * rise * std::exp(-std::max(0.0, punch_t_ - 0.07) / 0.22);
}

// The pods ride the core's rim; the core drifts, turns and fires spreads.
void Game::update_boss(Enemy &core)
{
    core.vel = rotate(core.vel, 0.12 * dt_);
    // REVERSING RING: the ring turns at ring_spin_ times its own rate (the core's rz carries the pods).
    if (has_trait(BossTrait::Reverse) && core.half == 0) core.rz += (ring_spin_ - 1.0) * core.vrz * dt_;
    if (phase_ != Phase::Playing || !ship_.alive) return;
    const double before = core.timer;
    core.timer -= dt_;
    const bool twin = core.half == 0 && twin_active();
    if (before >= kCoreTelegraph && core.timer < kCoreTelegraph) {
        // Enemies aim across the screen, never across the wrap (their shots do not wrap).
        const Vec2 d = ship_.pos - core.pos;
        core.aim = std::atan2(d.y, d.x);
        if (twin) {
            const Vec2 dt = ship_.pos - twin_pos();
            twin_aim_ = std::atan2(dt.y, dt.x);
        }
        emit(Event::Charge, core.pos, core.vel);
    }
    if (core.timer <= 0.0) {
        const bool exposed = pods_left() == 0;
        const double speed = (exposed ? 250.0 : 215.0) * enemy_shot_speed(sector()) / 300.0 * mode_shot_scale();
        core_volley(core, core.pos, core.aim, core_fan_shots(*this, core), core_fan_spread(*this, core), speed);
        if (twin) {
            // WARDEN NOX: the mirror image fires the same shielded fan from across the wrap.
            if (twin_fires_next()) core_volley(core, twin_pos(), twin_aim_, 3, 0.5, speed);
            ++twin_volley_;
        }
        emit(Event::EnemyShot, core.pos, core.vel);
        double gap = (exposed ? kCoreExposedGap : kCoreShieldedGap) * kCoreSectorSlow[std::min(sector(), 3) - 1];
        if (core.half != 0) gap *= 1.5;  // each half fires less often than the whole core did
        core.timer = gap;
    }
}

void Game::core_volley(Enemy &core, Vec2 from, double aim, int shots, double spread, double speed)
{
    for (int i = 0; i < shots; ++i) {
        const double a = aim + (shots > 1 ? spread * (double(i) / (shots - 1) - 0.5) : 0.0);
        Bullet b;
        b.pos = wrap_point(from + from_angle(a) * (core.radius + 6), w_, h_);
        b.vel = from_angle(a) * speed;
        b.life = 2.6;
        b.hostile = true;
        b.launch = kLaunchTime;
        bullets_.push_back(b);
    }
}

double Game::trait_charge() const
{
    if (trait_tele_ <= 0.0) return 0.0;
    return clamp(1.0 - trait_tele_ / kTraitTelegraph, 0.0, 1.0);
}

double Game::trait_charge_b() const
{
    if (trait2_tele_ <= 0.0) return 0.0;
    return clamp(1.0 - trait2_tele_ / kTraitTelegraph, 0.0, 1.0);
}

Vec2 Game::trait_target() const
{
    if (trait() == BossTrait::Jump) return trait_to_;
    if (trait_b() == BossTrait::Jump) return trait2_to_;
    return trait_to_;
}

int Game::trait_slot() const
{
    if (trait() == BossTrait::Seekers) return trait_slot_;
    if (trait_b() == BossTrait::Seekers) return trait2_slot_;
    return trait_slot_;
}

bool Game::twin_active() const
{
    if (!has_trait(BossTrait::Twin)) return false;
    const Enemy *c = core();
    return c && c->half == 0 && pods_left() > 0;
}

Vec2 Game::twin_pos() const
{
    const Enemy *c = core();
    const Vec2 p = c ? c->pos : Vec2{w_ * 0.5, h_ * 0.5};
    return wrap_point(p + Vec2{w_ * 0.5, h_ * 0.5}, w_, h_);
}

// The mothership's signature move: signalled for kTraitTelegraph, then done.
// Runs once per step, after every enemy has moved (it may add a core half).
// An apex mothership runs two earlier signatures, staggered so both stay readable.
void Game::update_trait(size_t core_index)
{
    const double reverse_tele = trait() == BossTrait::Reverse ? trait_tele_ : (trait_b() == BossTrait::Reverse ? trait2_tele_ : 0.0);
    const double reverse_t = trait() == BossTrait::Reverse ? trait_t_ : (trait_b() == BossTrait::Reverse ? trait2_t_ : 0.0);
    if (has_trait(BossTrait::Reverse)) {
        // Signalled: the ring slows to a stop. Then it spins back the other way, fast, easing to its normal rate.
        double target = ring_dir_;
        if (reverse_tele > 0.0) target = 0.0;
        else if (reverse_t > kReverseEvery - 2.0) target = ring_dir_ * kReverseBoost;
        ring_spin_ += (target - ring_spin_) * std::min(1.0, 3.0 * dt_);
    }
    update_one_trait(core_index, trait(), trait_t_, trait_tele_, trait_slot_, trait_to_);
    if (trait_b() != BossTrait::Plain) update_one_trait(core_index, trait_b(), trait2_t_, trait2_tele_, trait2_slot_, trait2_to_);
}

void Game::update_one_trait(size_t core_index, BossTrait tr, double &trait_t, double &trait_tele, int &trait_slot, Vec2 &trait_to)
{
    Enemy &core = enemies_[core_index];
    if (phase_ != Phase::Playing || !ship_.alive) return;
    if (tr == BossTrait::Plain || tr == BossTrait::Twin) return;
    if (tr == BossTrait::Split) {
        // Started by damage (hit_part); the halves come apart when the warning ends.
        if (!split_pending_) return;
        trait_tele -= dt_;
        if (trait_tele <= 0.0) {
            trait_tele = 0.0;
            split_pending_ = false;
            // split_core() adds the second half, which can move the vector:
            // `core` is not used after this.
            split_core(core_index);
        }
        return;
    }
    if (trait_tele > 0.0) {
        trait_tele -= dt_;
        if (trait_tele > 0.0) return;
        trait_tele = 0.0;
        if (tr == BossTrait::Reverse) {
            ring_dir_ = -ring_dir_;
            ring_spin_ = ring_dir_ * 0.3;
            trait_t = kReverseEvery;
        } else if (tr == BossTrait::Seekers) {
            for (auto &p : enemies_) {
                if (p.alive && p.kind == Kind::Pod && p.slot == trait_slot && !p.detached) {
                    p.detached = true;
                    const Vec2 d = torus_delta(p.pos, ship_.pos, w_, h_);
                    p.vel = core.vel + d * (40.0 / std::max(1.0, length(d)));
                    p.aim = std::nan("");
                    rings_.push_back({p.pos, 0.0, 0.4, p.radius * 2.4, kRed});
                    emit(Event::WarpIn, p.pos, p.vel);
                }
            }
            trait_slot = -1;
            trait_t = kSeekEvery;
        } else if (tr == BossTrait::Jump) {
            // Only if the landing spot is still clear of the ship; otherwise wait for the next one.
            if (torus_distance(trait_to, ship_.pos, w_, h_) >= kJumpClear) {
                rings_.push_back({core.pos, 0.0, 0.5, core.radius * 2.6, kCyan});
                core.pos = trait_to;
                core.prev_pos = core.pos;
                core.timer = std::max(core.timer, kCoreTelegraph + 0.6);
                core.aim = std::nan("");
                for (auto &p : enemies_) {
                    if (!p.alive || p.kind != Kind::Pod || p.detached) continue;
                    p.timer = std::max(p.timer, kTelegraph + 0.4);
                    p.aim = std::nan("");
                }
                rings_.push_back({core.pos, 0.0, 0.5, core.radius * 2.6, kCyan});
                emit(Event::WarpIn, core.pos, core.vel);
            }
            trait_t = kJumpEvery;
        }
        return;
    }
    trait_t -= dt_;
    if (trait_t > 0.0) return;
    // Start the warning.
    if (tr == BossTrait::Seekers) {
        int out = 0;
        double best = 1e18;
        trait_slot = -1;
        const int cap = apex_boss(sector()) ? kApexMaxSeekers : kMaxSeekers;
        for (const auto &p : enemies_) {
            if (!p.alive || p.kind != Kind::Pod) continue;
            if (p.detached) {
                ++out;
                continue;
            }
            const double d = torus_distance(p.pos, ship_.pos, w_, h_);
            if (d < best) {
                best = d;
                trait_slot = p.slot;
            }
        }
        if (trait_slot < 0 || out >= cap) {
            trait_slot = -1;
            trait_t = 2.0;  // try again shortly
            return;
        }
    } else if (tr == BossTrait::Jump) {
        Vec2 best = core.pos;
        double best_d = -1;
        for (int tries = 0; tries < 32; ++tries) {
            const Vec2 p{rng_.range(w_ * 0.2, w_ * 0.8), rng_.range(h_ * 0.22, h_ * 0.78)};
            const double ds = torus_distance(p, ship_.pos, w_, h_), dc = torus_distance(p, core.pos, w_, h_);
            if (dc < 260) continue;
            if (ds > best_d) {
                best_d = ds;
                best = p;
            }
            if (ds > kJumpClear + 140) break;
        }
        if (best_d < kJumpClear + 60) {
            trait_t = 2.0;
            return;
        }
        trait_to = best;
    }
    trait_tele = kTraitTelegraph;
    emit(Event::Charge, core.pos, core.vel);
}

// HIVE OF KORR: the bare core comes apart into two halves that drift apart; both must go.
void Game::split_core(size_t index)
{
    Enemy &a = enemies_[index];
    const int hp = std::max(3, (a.hp + 1) / 2);
    Vec2 d = torus_delta(a.pos, ship_.pos, w_, h_);
    const double len = std::max(1e-6, length(d));
    const Vec2 perp{-d.y / len, d.x / len};
    a.half = 1;
    a.hp = hp;
    a.radius = kCoreRadius * 0.72;
    a.timer = kCoreTelegraph + 1.2;
    a.aim = std::nan("");
    Enemy b = a;
    b.half = 2;
    b.timer = a.timer + 1.1;  // the halves take turns
    b.rz += kPi;
    const Vec2 base = a.vel * 0.5;
    a.vel = base + perp * 70.0;
    b.vel = base - perp * 70.0;
    a.pos = wrap_point(a.pos + perp * (a.radius * 0.7), w_, h_);
    b.pos = wrap_point(b.pos - perp * (b.radius * 0.7), w_, h_);
    a.prev_pos = a.pos;
    b.prev_pos = b.pos;
    rings_.push_back({a.pos, 0.0, 0.5, kCoreRadius * 2.0, kOrange});
    split_flashes_.push_back({a.pos, {perp, perp * -1.0}, 0.0, 0.4, kCoreRadius * 0.6, kOrange});
    add_shake(0.4);
    emit(Event::PodDown, a.pos, a.vel);
    enemies_.push_back(b);
}

void Game::add_scorch(Vec2 at, double radius, int color)
{
    if (scorches_.size() >= size_t(kMaxScorch)) scorches_.erase(scorches_.begin());
    scorches_.push_back({at, radius, color, 0.0});
}

void Game::open_gate()
{
    if (reserve_.empty()) return;
    Gate gt;
    gt.kind = reserve_.front().kind;
    gt.size = reserve_.front().size;
    reserve_.erase(reserve_.begin());
    gt.pos = wrap_point(ship_.pos + Vec2{w_ * 0.5, h_ * 0.5}, w_, h_);
    for (int tries = 0; tries < 48; ++tries) {
        const Vec2 p{rng_.range(w_ * 0.06, w_ * 0.94), rng_.range(h_ * 0.1, h_ * 0.9)};
        if (torus_distance(p, ship_.pos, w_, h_) > 280) {
            gt.pos = p;
            break;
        }
    }
    gates_.push_back(gt);
    emit(Event::WarpIn, gt.pos, {0, 0});
}

// A shot on a part that takes several hits: it flashes and sparks.
void Game::hit_part(size_t index, Vec2 at)
{
    Enemy &e = enemies_[index];
    --e.hp;
    e.flash = 0.1;
    if (e.kind == Kind::Core && has_trait(BossTrait::Split) && e.half == 0 && pods_left() == 0) {
        // HIVE OF KORR: at half strength the core cracks (signalled), then splits.
        if (!split_pending_ && e.hp <= core_hp(sector()) / 2) {
            split_pending_ = true;
            if (trait() == BossTrait::Split) trait_tele_ = kTraitTelegraph;
            else trait2_tele_ = kTraitTelegraph;
            emit(Event::Charge, e.pos, e.vel);
        }
        if (split_pending_ && e.hp < 2) e.hp = 2;  // it cannot die while it is cracking
    }
    if (e.kind == Kind::Tether && e.pair != 0) spin_tether_partner(e.pair, index);
    spark(at, kYellow, 8, 20);
    add_shake(0.06);
    emit(Event::HitSmall, at, e.vel);
}

void Game::spin_tether_partner(int pair, size_t hit_index)
{
    for (size_t i = 0; i < enemies_.size(); ++i) {
        Enemy &p = enemies_[i];
        if (!p.alive || p.kind != Kind::Tether || p.pair != pair) continue;
        p.orbit_w = std::min(kTetherSpinMax, p.orbit_w * 1.35 + 0.25);
        if (i != hit_index) p.flash = 0.08;
    }
}

void Game::free_tether_partner(int pair)
{
    for (auto &p : enemies_) {
        if (!p.alive || p.kind != Kind::Tether || p.pair != pair) continue;
        const Vec2 tang = from_angle(p.orbit + kPi * 0.5) * (p.orbit_w * kTetherSpan);
        p.vel = p.vel + tang;
        p.pair = 0;
        p.orbit_w = std::min(kTetherSpinMax, p.orbit_w * 1.2);
    }
}

int Game::enemies_left() const
{
    int n = 0;
    for (const auto &e : enemies_) {
        if (e.alive && kind_counts_for_wave(e.kind)) ++n;
    }
    return n + int(gates_.size()) + int(reserve_.size());
}

void Game::add_score(long points)
{
    if (points <= 0) return;
    score_ = std::min(kMaxScore, score_ + std::min(points, kMaxScore));
    long banked = 0;
    while (score_ >= next_extra_) {
        ++extras_earned_;
        next_extra_ = extras_earned_ < 3 ? kExtraLifeFirst[extras_earned_] : next_extra_ + kExtraLifeEvery;
        if ((mode_ == GameMode::Gauntlet && !kGauntletScoreLives) || mode_ == GameMode::BossRush) continue;
        if (lives_ < kMaxLives) {
            ++lives_;
            events_.push_back(Event::ExtraLife);
        } else {
            // Every slot is full: the ship is paid as points, and says so.
            banked += kLifeAtCapPoints;
            events_.push_back(Event::LifeBanked);
            popup(ship_.pos + Vec2{0, -40}, PopupKind::Life, kLifeAtCapPoints);
        }
    }
    if (banked > 0) score_ = std::min(kMaxScore, score_ + banked);  // never crosses another threshold within one award
}

void Game::bank_life(Vec2 at, long points)
{
    events_.push_back(Event::LifeBanked);
    popup(at, PopupKind::Life, points);
    add_score(points);
}

long Game::kill_points(const Enemy &e) const
{
    const double k = 1.0 + kSectorPointsStep * (sector() - 1);
    return long(std::lround(kind_points(e.kind, e.size) * k));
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
    // (The hit rate counts shots that land, in update_bullets(); a ram or a crate caught is not a hit.)
    if (dead.kind != Kind::Crate) lurk_t_ = 0.0;
    add_score(dead.kind == Kind::Crate ? kind_points(dead.kind, dead.size) : kill_points(dead));
    const bool large = dead.radius >= 30;
    emit(large ? Event::HitLarge : Event::HitSmall, dead.pos, dead.vel);
    if (dead.kind == Kind::Pod || ((dead.kind == Kind::Cube || dead.kind == Kind::Frame) && dead.size >= 3)) {
        hit_hold_ = kHitHoldSteps;  // draw-only; simulation keeps its own clock
        hit_hold_fresh_ = true;
    }
    if (dead.kind == Kind::Tether && dead.pair != 0) free_tether_partner(dead.pair);
    if (dead.kind == Kind::Crate) {
        shield_ = std::min(1.0, shield_ + kCrateShield);
        emit(Event::CrateCaught, dead.pos, dead.vel);
        if (dead.size >= 2) {
            // Gauntlet and Boss Rush pay the gold crate as points, not ships (B3).
            const bool mode_caps_lives = mode_ == GameMode::Gauntlet || mode_ == GameMode::BossRush;
            if (mode_caps_lives) {
                add_score(kLifeAtCapPoints);
                events_.push_back(Event::LifeBanked);
            } else if (lives_ < kMaxLives) {
                ++lives_;
                events_.push_back(Event::ExtraLife);
                popup(dead.pos, PopupKind::Life, 0);
            } else {
                bank_life(dead.pos, kLifeAtCapPoints);
            }
        } else {
            popup(dead.pos, PopupKind::Crate, kind_points(Kind::Crate, 1));
        }
    }
    if (dead.kind != Kind::Crate) add_scorch(dead.pos, dead.radius * (dead.kind == Kind::Core ? 1.5 : 1.25), kind_color(dead.kind));
    if (dead.kind == Kind::Core) unzips_.push_back({dead.pos, dead.vel, std::sin(dead.rx) * 0.35, std::sin(dead.ry) * 0.35, dead.rz, dead.radius, 0.0, 1.1});
    if (dead.kind == Kind::Core && core()) {
        // One half of a split core: a smaller blast; the other half fights on.
        emit(Event::PodDown, dead.pos, dead.vel);
        rings_.push_back({dead.pos, 0.0, 0.6, dead.radius * 2.6, kOrange});
        debris(dead.pos, dead.vel, kOrange, 8, dead.radius * 0.8);
        burst(dead.pos, dead.vel, kYellow, 14, dead.radius * 1.4, 1.3);
        add_shake(0.5);
        punch(dead.pos, 0.12);
    } else if (dead.kind == Kind::Core) {
        // The mothership goes: a long, layered explosion, a big camera punch and slow motion.
        add_score(kind_points(Kind::Core, 1) * long(sector() - 1));
        emit(Event::BossDown, dead.pos, dead.vel);
        ++bosses_down_;
        for (int i = 0; i < 4; ++i) rings_.push_back({dead.pos, -0.12 * i, 0.7 + 0.25 * i, dead.radius * (2.2 + 1.1 * i), i % 2 ? kYellow : kOrange});
        debris(dead.pos, dead.vel, kOrange, 14, dead.radius * 0.9);
        debris(dead.pos, dead.vel, kRed, 8, dead.radius * 0.7);
        burst(dead.pos, dead.vel, kWhite, 26, dead.radius * 2.0, 1.8);
        burst(dead.pos, dead.vel, kYellow, 22, dead.radius * 1.6, 1.4);
        add_shake(1.0);
        punch(dead.pos, 0.24);
        slow_t_ = kSlowTime;
        // Every hostile shot goes with the mothership. Only mark them: this can run
        // from inside update_bullets()'s loop, so the vector must not change size here
        // (the sweep at the end of the step removes them).
        for (auto &b : bullets_) {
            if (b.hostile) b.life = 0.0;
        }
    } else if (dead.kind == Kind::Pod) {
        emit(Event::PodDown, dead.pos, dead.vel);
        rings_.push_back({dead.pos, 0.0, 0.5, dead.radius * 2.6, kOrange});
        add_shake(0.22);
        punch(dead.pos, 0.07);
    } else if (large && dead.size >= 3) {
        punch(dead.pos, 0.045);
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
    } else if (dead.kind == Kind::Pod) {
        // The pod peels off into the enemy it was carrying, flung outward from the core.
        Vec2 out = from_angle(rng_.range(0, 2 * kPi));
        if (const Enemy *c = core()) {
            const Vec2 d = torus_delta(c->pos, dead.pos, w_, h_);
            if (length(d) > 1e-6) out = d * (1.0 / length(d));
        }
        Enemy k = make_enemy(pod_peel(dead.slot), 2, dead.pos + out * 20.0, out * (110.0 * plan_.speed) + dead.vel);
        enemies_.push_back(k);
    }
    if ((dead.kind == Kind::Cube || dead.kind == Kind::Frame) && kids.size() == 2 && split_flashes_.size() < 16) {
        SplitFlash f;
        f.pos = dead.pos;
        for (int i = 0; i < 2; ++i) {
            const double l = std::max(1e-6, length(kids[size_t(i)].vel));
            f.dir[i] = kids[size_t(i)].vel * (1.0 / l);
        }
        f.radius = dead.radius * 0.45;
        f.color = kind_color(dead.kind);
        split_flashes_.push_back(f);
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
            best_chain_ = std::max(best_chain_, chain_);
            chain_t_ = play_time_;
            long bonus = kComboBase * chain_;
            if (mode_ == GameMode::ScoreAttack) bonus *= kAttackComboMult;  // combos weigh more in score attack (B2)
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
    if (lives_ == 0) {
        slow_t_ = kSlowTime;
        punch(ship_.pos, 0.15);
    }
    if (mode_ == GameMode::ScoreAttack && lives_ > 0) {
        // Score attack: losing a ship costs time, so careless play ends sooner (B2).
        attack_left_ = std::max(0.0, attack_left_ - kAttackDeathPenalty);
    }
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

// How much room a spot has: the distance to the nearest enemy outline or
// hostile shot (where that shot will be in half a second, too).
double Game::spot_clearance(Vec2 p) const
{
    double best = 1e18;
    for (const auto &e : enemies_) {
        if (!e.alive || e.kind == Kind::Crate) continue;
        best = std::min(best, torus_distance(p, e.pos, w_, h_) - shape_bound(e));
        // Where it drifts in the next second, too.
        best = std::min(best, torus_distance(p, wrap_point(e.pos + e.vel * 1.0, w_, h_), w_, h_) - shape_bound(e));
    }
    for (const auto &b : bullets_) {
        if (!b.hostile) continue;
        best = std::min(best, torus_distance(p, b.pos, w_, h_));
        best = std::min(best, torus_distance(p, b.pos + b.vel * 0.5, w_, h_));
    }
    for (const auto &gt : gates_) best = std::min(best, torus_distance(p, gt.pos, w_, h_) - kind_radius(gt.kind, gt.size) * 1.3);
    return best;
}

// The clearest spot on the field: the centre if it is clear, else the best of
// a grid, scored by room (and a little by closeness to the centre).
Vec2 Game::safest_spot() const
{
    const Vec2 c{w_ * 0.5, h_ * 0.5};
    Vec2 best = c;
    double best_room = spot_clearance(c);
    if (best_room >= kSafeRadius) return c;
    for (int gy = 0; gy < 7; ++gy) {
        for (int gx = 0; gx < 11; ++gx) {
            const Vec2 p{w_ * (0.1 + 0.8 * gx / 10.0), h_ * (0.12 + 0.76 * gy / 6.0)};
            const double room = spot_clearance(p) - 0.04 * torus_distance(p, c, w_, h_);
            if (room > best_room) {
                best_room = room;
                best = p;
            }
        }
    }
    return best;
}

// The ship's outline overlaps an enemy (or an enemy shot sits on it).
bool Game::ship_overlapping() const
{
    if (!ship_.alive) return false;
    for (const auto &e : enemies_) {
        if (!e.alive || e.kind == Kind::Crate) continue;
        const Vec2 d = torus_delta(ship_.pos, e.pos, w_, h_);
        if (length(d) > shape_bound(e) + kShipDrawScale * 1.3 + kGrazeClear) continue;
        if (ship_enemy_gap(ship_.angle, e, d) <= kGrazeClear) return true;
    }
    for (const auto &b : bullets_) {
        if (!b.hostile) continue;
        const Vec2 d = torus_delta(ship_.pos, b.pos, w_, h_);
        if (length(d) < kShipDrawScale * 1.3 + 8.0 && ship_point_distance(ship_.angle, d) <= kShotGrazeClear) return true;
    }
    return false;
}

bool Game::try_fire()
{
    int mine = 0;
    for (const auto &b : bullets_) {
        if (!b.hostile && b.life > 0) ++mine;
    }
    if (mine >= kMaxPlayerBullets) return false;
    const Vec2 dir = from_angle(ship_.angle);
    Bullet b;
    b.pos = wrap_point(ship_.pos + dir * (kShipRadius + 4), w_, h_);
    b.vel = dir * kBulletSpeed + ship_.vel * 0.5;
    b.life = kBulletLife;
    bullets_.push_back(b);
    ++shots_;
    // Shots fired in the wave's intro count too: the hits they land in play do.
    if (phase_ == Phase::Playing || phase_ == Phase::WaveIntro) ++wave_shots_;
    events_.push_back(Event::PlayerShot);
    return true;
}

void Game::update_ships(const Input &in)
{
    if (phase_ == Phase::Tunnel) {
        // Hyperspace: the ship holds the centre, nose up; the stick only leans the tunnel.
        shield_on_ = false;
        shield_ = std::min(1.0, shield_ + kShieldRecharge * dt_);
        lean_ += (clamp(in.turn, -1.0, 1.0) - lean_) * std::min(1.0, 4.0 * dt_);
        ship_.vel = {0, 0};
        ship_.pos = {w_ * 0.5, h_ * 0.5};
        ship_.angle += angle_diff(ship_.angle, -kPi * 0.5) * std::min(1.0, 6.0 * dt_);
        ship_.thrusting = true;
        ship_.plume = 1.0;
        fire_held_ = in.fire;
        return;
    }
    const bool can_fly = ship_.alive && phase_ != Phase::Dying && phase_ != Phase::GameOver && phase_ != Phase::Respawn;
    shield_on_ = can_fly && in.shield && shield_ > 0.02;
    if (shield_on_) {
        shield_ = std::max(0.0, shield_ - kShieldDrain * dt_);
    } else {
        shield_ = std::min(1.0, shield_ + kShieldRecharge * dt_);
    }
    if (!can_fly) {
        fire_held_ = in.fire;
        fire_buffer_ = 0.0;
        ship_.thrusting = false;
        ship_.plume = 0.0;
        ship_.flare = 0.0;
        return;
    }
    double turn = clamp(in.turn, -1.0, 1.0);
    if (!std::isnan(in.steer)) {
        // Point-to-steer: turn toward the stick's heading, never faster than the usual rate.
        turn = clamp(angle_diff(ship_.angle, in.steer) * kSteerGain, -1.0, 1.0);
    }
    const double drag = std::exp(-kDrag * dt_);
    // A fresh press and a held button both fire at kFireGap (G1: one gap for
    // tap and hold). A press made with every shot out waits up to
    // kFireBuffer for one to land instead of being lost.
    const bool press = in.fire && !fire_held_;
    if (press) fire_buffer_ = kFireBuffer;
    bool want_fire = false;
    if (ship_.fire_cool <= 0.0 && (fire_buffer_ > 0.0 || in.fire)) want_fire = true;
    fire_held_ = in.fire;

    ship_.angle += turn * kTurnRate * dt_;
    if (in.thrust) ship_.vel = ship_.vel + from_angle(ship_.angle) * (kThrust * dt_);
    if (well_on_ && phase_ == Phase::Playing) ship_.vel = ship_.vel + well_accel(ship_.pos) * dt_;
    ship_.vel = ship_.vel * drag;
    const double sp = length(ship_.vel);
    if (sp > kMaxSpeed) ship_.vel = ship_.vel * (kMaxSpeed / sp);
    ship_.pos = wrap_point(ship_.pos + ship_.vel * dt_, w_, h_);
    if (ship_.thrusting && !in.thrust && ship_.plume > 0.3) ship_.flare = kFlareTime;
    ship_.thrusting = in.thrust;
    ship_.plume = ship_.thrusting ? std::min(1.0, ship_.plume + 9.0 * dt_) : std::max(0.0, ship_.plume - 6.0 * dt_);
    ship_.flare = std::max(0.0, ship_.flare - dt_);
    ship_.fire_cool = std::max(0.0, ship_.fire_cool - dt_);
    if (want_fire) {
        if (try_fire()) {
            ship_.fire_cool = kFireGap;
            fire_buffer_ = 0.0;
        } else if (press) {
            events_.push_back(Event::DryFire);  // a soft click: every shot is out
        }
    }
    fire_buffer_ = std::max(0.0, fire_buffer_ - dt_);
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
        e.rx += e.vrx * dt_;
        e.ry += e.vry * dt_;
        e.rz += e.vrz * dt_;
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
                e.vel = e.vel + d * (accel * dt_ / len);
                const double sp = length(e.vel);
                if (sp > top) e.vel = e.vel * (top / sp);
                if (dart) e.rz = std::atan2(e.vel.y, e.vel.x);
            }
            break;
        case Kind::Gyro: {
            e.timer += dt_;
            const double sign = std::fmod(e.timer, 6.0) < 3.0 ? 1.0 : -1.0;
            e.vel = rotate(e.vel, sign * 0.9 * dt_);
            break;
        }
        case Kind::Core:
            update_boss(e);
            break;
        case Kind::Pod:
        case Kind::Prism: {
            if (e.kind == Kind::Pod && e.detached) {
                // THE OBSERVER: a pod off the rim hunts the ship, slowly; it does not fire.
                if (target(e.pos, &tp)) {
                    const Vec2 d = torus_delta(e.pos, tp, w_, h_);
                    const double len = std::max(1.0, length(d));
                    e.vel = e.vel + d * (55.0 * dt_ / len);
                    const double sp = length(e.vel);
                    if (sp > kSeekerTop) e.vel = e.vel * (kSeekerTop / sp);
                }
                break;
            }
            if (e.kind == Kind::Pod && (!pod_fires(e.slot) || phase_ != Phase::Playing)) break;
            e.timer -= dt_;
            if (e.timer < kTelegraph && std::isnan(e.aim) && target(e.pos, &tp)) {
                // Lock the aim when the telegraph starts, so what it shows is where it shoots
                // (across the screen: enemy shots do not wrap).
                const Vec2 d = tp - e.pos;
                e.aim = std::atan2(d.y, d.x);
            }
            if (e.timer <= 0.0) {
                e.timer = (e.kind == Kind::Pod ? pod_fire_gap(sector()) : plan_.prism_fire) * mode_fire_scale();
                if (phase_ == Phase::Playing && target(e.pos, &tp)) {
                    if (std::isnan(e.aim)) {
                        const Vec2 d = tp - e.pos;
                        e.aim = std::atan2(d.y, d.x);
                    }
                    const double a = e.aim + rng_.range(-0.12, 0.12) * (e.kind == Kind::Prism ? 1.0 : 0.4);
                    Bullet b;
                    b.pos = e.pos + from_angle(a) * (e.radius + 4);
                    // Early prisms fire slower shots (B1): they were 42% of a new player's losses.
                    double slow = e.kind == Kind::Prism && sector() <= 2 ? kEarlyPrismShot : 1.0;
                    if (e.kind == Kind::Pod) slow = sector() <= 4 ? kPodShotSpeed[sector() - 1] : 1.0;
                    b.vel = from_angle(a) * (enemy_shot_speed(sector()) * slow * mode_shot_scale());
                    b.life = 2.2;
                    b.hostile = true;
                    bullets_.push_back(b);
                    emit(Event::EnemyShot, e.pos, e.vel);
                }
                e.aim = std::nan("");
            }
            break;
        }
        case Kind::Crate:
            e.timer += dt_;
            break;
        default:
            break;
        }
        // A joined pair is pulled as one body in update_tethers(). A twin whose
        // partner is gone flies free and feels the well like any other enemy.
        const bool tether_held = e.kind == Kind::Tether && e.pair != 0;
        if (well_on_ && e.kind != Kind::Crate && !tether_held && (e.kind != Kind::Pod || e.detached || !core())) {
            e.vel = e.vel + well_accel(e.pos) * dt_;
        }
        if (e.kind == Kind::Crate) {
            e.pos = e.pos + e.vel * dt_;  // crosses once, no wrap
            if (e.pos.x < -60 || e.pos.x > w_ + 60 || e.timer > 20) e.alive = false;
        } else if (e.kind == Kind::Tether && e.pair != 0) {
            // Placed by update_tethers() so the pair stays joined.
        } else if (e.kind != Kind::Pod || !core() || e.detached) {
            e.pos = wrap_point(e.pos + e.vel * dt_, w_, h_);
        }
        e.flash = std::max(0.0, e.flash - dt_);
        e.graze_wait = std::max(0.0, e.graze_wait - dt_);
    }
    // The signature move runs once, on the first live core.
    for (size_t i = 0; i < enemies_.size(); ++i) {
        if (enemies_[i].alive && enemies_[i].kind == Kind::Core) {
            update_trait(i);
            break;
        }
    }
    // The pods ride the core's rim, so the whole mothership wraps as one piece.
    if (const Enemy *c = core()) {
        const int n = boss_pods(sector());
        for (auto &p : enemies_) {
            if (!p.alive || p.kind != Kind::Pod || p.detached) continue;
            p.pos = wrap_point(c->pos + from_angle(c->rz + 2 * kPi * p.slot / n) * kPodOrbit, w_, h_);
            p.vel = c->vel;
        }
    }
    update_tethers();
}

void Game::update_tethers()
{
    std::vector<int> done;
    for (size_t i = 0; i < enemies_.size(); ++i) {
        Enemy &a = enemies_[i];
        if (!a.alive || a.kind != Kind::Tether || a.pair == 0) continue;
        if (std::find(done.begin(), done.end(), a.pair) != done.end()) continue;
        size_t j = enemies_.size();
        for (size_t k = i + 1; k < enemies_.size(); ++k) {
            if (enemies_[k].alive && enemies_[k].kind == Kind::Tether && enemies_[k].pair == a.pair) {
                j = k;
                break;
            }
        }
        if (j >= enemies_.size()) {
            a.pair = 0;
            continue;
        }
        done.push_back(a.pair);
        Enemy &b = enemies_[j];
        Vec2 mid = a.pos + torus_delta(a.pos, b.pos, w_, h_) * 0.5;
        mid = wrap_point(mid, w_, h_);
        Vec2 vel = (a.vel + b.vel) * 0.5;
        if (well_on_) vel = vel + well_accel(mid) * dt_;
        mid = wrap_point(mid + vel * dt_, w_, h_);
        const double spin = 0.5 * (a.orbit_w + b.orbit_w);
        a.orbit += spin * dt_;
        b.orbit = a.orbit + kPi;
        a.orbit_w = b.orbit_w = spin;
        a.vel = b.vel = vel;
        a.pos = wrap_point(mid + from_angle(a.orbit) * kTetherSpan, w_, h_);
        b.pos = wrap_point(mid + from_angle(b.orbit) * kTetherSpan, w_, h_);
        a.rz = a.orbit;
        b.rz = b.orbit;
    }
}

void Game::update_bullets()
{
    for (auto &b : bullets_) {
        double pace = 1.0;
        if (b.launch > 0.0) {
            pace = kLaunchSpeed + (1.0 - kLaunchSpeed) * (1.0 - b.launch / kLaunchTime);
            b.launch = std::max(0.0, b.launch - dt_);
        }
        if (well_on_) b.vel = b.vel + well_accel(b.pos) * dt_;
        const Vec2 step = b.vel * (dt_ * pace);
        const Vec2 from = b.pos;
        b.life -= dt_;
        if (b.hostile) {
            // Enemy shots do not wrap: one that leaves the screen is gone, so
            // nothing can come back in from the far edge unseen.
            const Vec2 to = b.pos + step;
            if (to.x < 0.0 || to.x >= w_ || to.y < 0.0 || to.y >= h_) {
                b.pos = to;
                b.life = 0;
                continue;
            }
            b.pos = to;
        } else {
            b.pos = wrap_point(b.pos + step, w_, h_);
        }
        if (b.life <= 0) continue;
        if (!b.hostile) {
            for (size_t i = 0; i < enemies_.size(); ++i) {
                const Enemy &e = enemies_[i];
                if (!e.alive) continue;
                // A quick circle test, then the drawn outline: a shot hits what it is seen to hit.
                if (!swept_hit(from, step, e.pos, shape_bound(e) + kShotReach, w_, h_)) continue;
                const Vec2 a = torus_delta(e.pos, from, w_, h_);
                if (shaped_kind(e.kind) ? enemy_segment_distance(e, a, a + step) > kShotReach : !swept_hit(from, step, e.pos, e.radius, w_, h_)) continue;
                {
                    b.life = 0;
                    const bool glance = e.kind == Kind::Core && pods_left() > 0;
                    // Every shot that does damage counts for the hit rate (a part
                    // that takes several hits too); rams and crates flown into do not.
                    if (!glance) {
                        ++hits_;
                        if (phase_ == Phase::Playing || phase_ == Phase::WaveIntro) ++wave_hits_;
                    }
                    if (glance) {
                        // The core is shielded until every pod is gone.
                        spark(b.pos, kCyan, 6, 16);
                        emit(Event::BossShield, b.pos, e.vel);
                    } else if (e.hp > 1) {
                        hit_part(i, b.pos);
                    } else {
                        spark(b.pos, e.kind == Kind::Crate ? kYellow : kWhite);
                        destroy_enemy(i);
                    }
                    break;
                }
            }
        } else if ((phase_ == Phase::Playing || phase_ == Phase::WaveIntro) && ship_.alive) {
            // The shield is a circle; the open ship is its drawn arrowhead.
            const Vec2 a = torus_delta(ship_.pos, from, w_, h_);
            const bool hit = shield_on_ ? swept_hit(from, step, ship_.pos, kShieldRadius, w_, h_)
                                        : (swept_hit(from, step, ship_.pos, kShipDrawScale * 1.3 + kHostileShotReach, w_, h_) &&
                                           ship_segment_distance(ship_.angle, a, a + step) <= kHostileShotReach);
            if (hit) {
                b.life = 0;
                if (shield_on_) {
                    events_.push_back(Event::ShieldBump);
                    const Vec2 hd = torus_delta(ship_.pos, b.pos, w_, h_);
                    shield_hit_a_ = std::atan2(hd.y, hd.x);
                    spark(b.pos, kCyan, 6, 14);
                    add_shake(0.1);
                } else if (invuln_ <= 0) {
                    lose_ship();
                }
            } else if (phase_ == Phase::Playing && !shield_on_ && invuln_ <= 0 && !b.grazed) {
                // A shot that passes visibly clear of the ship, but close, pays.
                const Vec2 d = torus_delta(ship_.pos, b.pos, w_, h_);
                const double gap = length(d) < kShipDrawScale * 1.3 + kGrazeBand ? ship_point_distance(ship_.angle, d) : 1e9;
                if (gap > kShotGrazeClear && gap < kShotGrazeClear + kGrazeBand) {
                    b.grazed = true;
                    graze_total_ += kGrazePoints;
                    ++graze_count_;
                    add_score(kGrazePoints);
                    popup(ship_.pos + Vec2{0, -28}, PopupKind::Graze, kGrazePoints);
                    events_.push_back(Event::Graze);
                }
            }
        }
    }
    sweep_bullets();
}

void Game::sweep_bullets()
{
    bullets_.erase(std::remove_if(bullets_.begin(), bullets_.end(), [](const Bullet &b) { return b.life <= 0; }), bullets_.end());
}

// A close pass at an enemy, visibly clear of it, pays a bonus. The same enemy
// pays half as much each time again (after kGrazeRearm), at most kGrazeRepeats
// times; the mothership's parts pay once; nothing pays while lurking.
void Game::graze()
{
    if (phase_ != Phase::Playing || !ship_.alive || shield_on_ || invuln_ > 0 || lurking()) return;
    for (auto &e : enemies_) {
        if (!e.alive || e.grazed || e.graze_wait > 0 || e.grazes >= kGrazeRepeats) continue;
        if (e.kind == Kind::Crate || e.kind == Kind::Shard || e.kind == Kind::Dart) continue;  // pickups and hunters
        const Vec2 d = torus_delta(ship_.pos, e.pos, w_, h_);
        if (length(d) > shape_bound(e) + kShipDrawScale * 1.3 + kGrazeClear + kGrazeBand) continue;
        const double gap = ship_enemy_gap(ship_.angle, e, d);
        if (gap > kGrazeClear && gap < kGrazeClear + kGrazeBand) {
            if (e.kind == Kind::Core || e.kind == Kind::Pod) e.grazed = true;
            else e.graze_wait = kGrazeRearm;
            const long pay = long(kGrazePoints) >> e.grazes;
            ++e.grazes;
            graze_total_ += pay;
            ++graze_count_;
            add_score(pay);
            popup(ship_.pos + Vec2{0, -28}, PopupKind::Graze, pay);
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
        const Vec2 rel = torus_delta(ship_.pos, e.pos, w_, h_);
        // Crates are caught by a generous circle; the shield is a circle; the open
        // ship meets enemies outline to outline (as drawn). The round
        // mothership parts keep their circles.
        bool touch = false;
        if (e.kind == Kind::Crate) {
            touch = circles_touch(ship_.pos, shield_on_ ? kShieldRadius : kShipRadius * 0.85, e.pos, e.radius * 0.85, w_, h_);
        } else if (shield_on_) {
            touch = length(rel) < shape_bound(e) + kShieldRadius && enemy_point_distance(e, rel * -1.0) < kShieldRadius;
        } else if (e.kind == Kind::Core || e.kind == Kind::Pod) {
            touch = length(rel) < e.radius + kShipDrawScale * 1.3 && ship_point_distance(ship_.angle, rel) < e.radius * 0.85;
        } else {
            touch = length(rel) < shape_bound(e) + kShipDrawScale * 1.3 && ship_enemy_gap(ship_.angle, e, rel) <= 0.0;
        }
        if (!touch) continue;
        const double r = shield_on_ ? kShieldRadius : kShipRadius * 0.85;
        if (e.kind == Kind::Crate) {
            destroy_enemy(i);
            continue;
        }
        if (e.kind == Kind::Core || e.kind == Kind::Pod) {
            // Mothership parts do not budge: a shielded ship bounces off, an open one is lost.
            if (shield_on_) {
                Vec2 n = torus_delta(e.pos, ship_.pos, w_, h_);
                const double len = std::max(1e-6, length(n));
                n = n * (1.0 / len);
                const double closing = dot(ship_.vel - e.vel, n);
                if (closing < 0) ship_.vel = ship_.vel - n * (2.0 * closing);
                ship_.pos = wrap_point(e.pos + n * (r + e.radius * 0.85 + 1.0), w_, h_);
                shield_ = std::max(0.0, shield_ - 0.08);
                events_.push_back(Event::ShieldBump);
                shield_hit_a_ = std::atan2(-n.y, -n.x);
                spark(e.pos + n * (e.radius * 0.85), kCyan, 6, 14);
                add_shake(0.15);
            } else if (invuln_ <= 0) {
                lose_ship();
                return;
            }
            continue;
        }
        if (shield_on_) {
            Vec2 n = torus_delta(ship_.pos, e.pos, w_, h_);
            const double len = std::max(1e-6, length(n));
            n = n * (1.0 / len);
            const double closing = dot(e.vel - ship_.vel, n);
            if (closing < 0) e.vel = e.vel - n * (2.0 * closing);
            // Pushed out until its outline clears the shield.
            for (int k = 0; k < 6; ++k) {
                const double gap = enemy_point_distance(e, torus_delta(e.pos, ship_.pos, w_, h_));
                if (gap >= kShieldRadius + 1.0) break;
                e.pos = wrap_point(e.pos + n * (kShieldRadius + 1.5 - gap), w_, h_);
            }
            shield_ = std::max(0.0, shield_ - 0.08);
            events_.push_back(Event::ShieldBump);
            shield_hit_a_ = std::atan2(n.y, n.x);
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
    ++waves_cleared_;
    if (mode_ == GameMode::ScoreAttack) {
        tally_.time_bonus = kAttackWaveTime;
        attack_left_ += kAttackWaveTime;
    }
    if (mode_final_wave(mode_, wave_)) won_ = true;
    events_.push_back(Event::WaveClear);
    if (tally_.accuracy_bonus > 0 || tally_.sector_bonus > 0) events_.push_back(Event::Bonus);
    add_score(tally_.wave_bonus + tally_.accuracy_bonus + tally_.sector_bonus);
    if (mode_ == GameMode::ScoreAttack && tally_.shots >= 8) {
        // Score attack: the wave's clear bonuses scale with its accuracy (B2).
        const long skill = (tally_.wave_bonus + tally_.sector_bonus) * tally_.percent / 100 * kAttackAccuracyWeight;
        tally_.accuracy_bonus += skill;
        add_score(skill);
    }
    wave_shots_ = wave_hits_ = 0;
    enemies_.clear();  // any Crate still crossing leaves with the wave
    bullets_.erase(std::remove_if(bullets_.begin(), bullets_.end(), [](const Bullet &b) { return b.hostile; }), bullets_.end());
    families_.clear();
    phase_ = Phase::Rest;
    phase_t_ = 0.0;
}

namespace {

// Between where a thing began the step and where it is; a jump (a wrap is not
// one, a respawn or warp is) shows where it is.
Vec2 pose_between(Vec2 prev, Vec2 pos, double back, double w, double h)
{
    const Vec2 d = torus_delta(prev, pos, w, h);
    if (d.x * d.x + d.y * d.y > 120.0 * 120.0) return pos;
    const Vec2 p = pos - d * back;
    const bool inside = pos.x >= 0 && pos.x < w && pos.y >= 0 && pos.y < h;
    return inside ? wrap_point(p, w, h) : p;  // a saucer leaving the field stays off it
}

}  // namespace

Game Game::interpolated(double alpha) const
{
    Game g = *this;
    interpolate_into(g, alpha);
    return g;
}

void Game::interpolate_into(Game &g, double alpha) const
{
    if (&g != this) g = *this;  // copy-assignment keeps g's vector capacity
    const double back = 1.0 - std::clamp(alpha, 0.0, 1.0);
    if (back <= 0.0) return;
    const double t = back * dt_;
    if (g.ship_.has_prev) {
        g.ship_.pos = pose_between(ship_.prev_pos, ship_.pos, back, w_, h_);
        g.ship_.angle = ship_.angle - angle_diff(ship_.prev_angle, ship_.angle) * back;
    }
    for (auto &e : g.enemies_) {
        if (e.has_prev) e.pos = pose_between(e.prev_pos, e.pos, back, w_, h_);
        e.rx -= e.vrx * t;
        e.ry -= e.vry * t;
        e.rz -= e.vrz * t;
    }
    for (auto &b : g.bullets_)
        if (b.has_prev) b.pos = pose_between(b.prev_pos, b.pos, back, w_, h_);
    for (auto &d : g.debris_) {
        d.pos = wrap_point(d.pos - d.vel * t, w_, h_);
        d.angle -= d.spin * t;
    }
    for (auto &s : g.shards_) {
        s.pos = wrap_point(s.pos - s.vel * t, w_, h_);
        s.angle -= s.spin * t;
    }
}

void Game::step(const Input &in)
{
    // Where everything began this step, for drawing between steps.
    ship_.prev_pos = ship_.pos;
    ship_.prev_angle = ship_.angle;
    ship_.has_prev = true;
    for (auto &e : enemies_) {
        e.prev_pos = e.pos;
        e.has_prev = true;
    }
    for (auto &b : bullets_) {
        b.prev_pos = b.pos;
        b.has_prev = true;
    }
    events_.clear();
    event_src_.clear();
    fire_edge_ = in.fire && !fire_held_;
    // Slow motion stretches game time; the punch and slow-mo clocks run in real time.
    dt_ = slow_motion() ? kStep * kSlowFactor : kStep;
    slow_t_ = std::max(0.0, slow_t_ - kStep);
    punch_t_ += kStep;
    phase_t_ += dt_;
    if (phase_ != Phase::GameOver) play_time_ += dt_;
    if (mode_ == GameMode::ScoreAttack && phase_ != Phase::GameOver && phase_ != Phase::Rest && phase_ != Phase::Tunnel &&
        phase_ != Phase::WaveIntro) {
        // The clock stops between waves: the rest beat, the jump and the next wave's intro.
        attack_left_ = std::max(0.0, attack_left_ - dt_);
        if (attack_left_ <= 0.0) {
            time_up_ = true;
            phase_ = Phase::GameOver;
            phase_t_ = 0.0;
            events_.push_back(Event::TimeUp);
        }
    }
    if (invuln_ > 0) {
        // Protection does not run out while the ship still overlaps something
        // (a crowded respawn): it holds on, up to kInvulnHoldMax longer.
        double next = invuln_ - dt_;
        if (next <= 0.0 && invuln_hold_ < kInvulnHoldMax && ship_overlapping()) {
            invuln_hold_ += dt_;
            next = dt_;
        }
        invuln_ = std::max(0.0, next);
    }
    if (phase_ == Phase::Playing && ship_.alive) {
        lurk_t_ += dt_;
        if (lurking()) {
            hunter_t_ -= dt_;
            if (hunter_t_ <= 0.0) {
                spawn_hunter();
                hunter_t_ = kLurkHunterEvery;
            }
        } else {
            hunter_t_ = 0.0;
        }
    }

    update_ships(in);
    update_enemies();
    update_bullets();
    collide();
    graze();
    sweep_bullets();  // shots spent by collide() (a rammed core clears every hostile shot)

    shake_ = std::max(0.0, shake_ - kShakeDecay * dt_);
    if (tip_ != 0) {
        tip_t_ += dt_;
        if (tip_t_ > kCrateTip) tip_ = 0;
    }
    for (auto &d : debris_) {
        d.pos = wrap_point(d.pos + d.vel * dt_, w_, h_);
        d.vel = d.vel * std::exp(-0.8 * dt_);
        d.angle += d.spin * dt_;
        d.life += dt_;
    }
    debris_.erase(std::remove_if(debris_.begin(), debris_.end(), [](const Debris &d) { return d.life >= d.max_life; }), debris_.end());
    for (auto &s : sparks_) s.life += dt_;
    sparks_.erase(std::remove_if(sparks_.begin(), sparks_.end(), [](const Spark &s) { return s.life >= s.max_life; }), sparks_.end());
    for (auto &pp : popups_) {
        pp.life += dt_;
        pp.pos.y -= 26.0 * dt_;
    }
    popups_.erase(std::remove_if(popups_.begin(), popups_.end(), [](const Popup &pp) { return pp.life >= pp.max_life; }), popups_.end());
    families_.erase(std::remove_if(families_.begin(), families_.end(),
                                   [&](const Family &f) { return f.done || (f.kills > 0 && play_time_ - f.first_t > kComboWindow); }),
                    families_.end());

    for (auto &s : shards_) {
        s.pos = wrap_point(s.pos + s.vel * dt_, w_, h_);
        s.vel = s.vel * std::exp(-1.2 * dt_);
        s.angle += s.spin * dt_;
        s.life += dt_;
    }
    shards_.erase(std::remove_if(shards_.begin(), shards_.end(), [](const Shard &s) { return s.life >= s.max_life; }), shards_.end());
    for (auto &u : unzips_) {
        u.pos = wrap_point(u.pos + u.vel * dt_, w_, h_);
        u.life += dt_;
    }
    unzips_.erase(std::remove_if(unzips_.begin(), unzips_.end(), [](const Unzip &u) { return u.life >= u.max_life; }), unzips_.end());
    for (auto &sc : scorches_) sc.age += dt_;
    scorches_.erase(std::remove_if(scorches_.begin(), scorches_.end(), [](const Scorch &sc) { return sc.age >= kScorchLife; }), scorches_.end());
    for (auto &r : rings_) r.life += dt_;
    for (auto &f : split_flashes_) f.life += dt_;
    split_flashes_.erase(std::remove_if(split_flashes_.begin(), split_flashes_.end(), [](const SplitFlash &f) { return f.life >= f.max_life; }),
                         split_flashes_.end());
    for (auto &gt : gates_) gt.t += dt_;
    for (size_t i = 0; i < gates_.size();) {
        if (gates_[i].t < kGateTime) {
            ++i;
            continue;
        }
        // Nothing warps in on top of the ship: the gate stays open (up to a
        // second longer) while the ship is in the way.
        if (ship_.alive && gates_[i].t < kGateTime + 1.0 &&
            torus_distance(gates_[i].pos, ship_.pos, w_, h_) < kind_radius(gates_[i].kind, gates_[i].size) * 1.4 + 70.0) {
            ++i;
            continue;
        }
        const Gate gt = gates_[i];
        gates_.erase(gates_.begin() + long(i));
        const double sp = gt.kind == Kind::Gyro ? 110.0 : (gt.kind == Kind::Prism ? 42.0 : 60.0);
        enemies_.push_back(make_enemy(gt.kind, gt.size, gt.pos, from_angle(rng_.range(0, 2 * kPi)) * (sp * plan_.speed)));
        rings_.push_back({gt.pos, 0.0, 0.45, 70.0, kCyan});
        spark(gt.pos, kWhite, 10, 26);
    }
    rings_.erase(std::remove_if(rings_.begin(), rings_.end(), [](const Ring &r) { return r.life >= r.max_life; }), rings_.end());
    enemies_.erase(std::remove_if(enemies_.begin(), enemies_.end(), [](const Enemy &e) { return !e.alive; }), enemies_.end());

    shield_flash_ = std::max(0.0, shield_flash_ - 3.5 * dt_);
    for (Event e : events_)
        if (e == Event::ShieldBump) shield_flash_ = 1.0;
    score_age_ += kStep;
    lives_age_ += kStep;
    if (score_ != seen_score_) {
        seen_score_ = score_;
        score_age_ = 0.0;
    }
    if (lives_ != seen_lives_) {
        if (seen_lives_ >= 0) lives_age_ = 0.0;
        seen_lives_ = lives_;
    }
    if (red_alert() && !alerted_) {
        alerted_ = true;
        events_.push_back(Event::RedAlert);
    } else if (!red_alert() && lives_ > 1) {
        alerted_ = false;
    }

    switch_phase();
    if (wave_start_pending_) {
        wave_start_pending_ = false;
        events_.push_back(Event::WaveStart);
    }
    // Draw-only hold: count down after the hit frame so the renderer can freeze
    // for kHitHoldSteps paints without touching dt_, input or the simulation.
    if (hit_hold_fresh_) hit_hold_fresh_ = false;
    else if (hit_hold_ > 0) --hit_hold_;
}

void Game::switch_phase()
{
    const bool fire_edge = fire_edge_;
    switch (phase_) {
    case Phase::WaveIntro:
        if (phase_t_ >= intro_time(wave_)) {
            spawn_wave_enemies();
            phase_ = Phase::Playing;
            phase_t_ = 0.0;
        }
        break;
    case Phase::Playing:
        if (!reserve_.empty()) {
            gate_timer_ -= dt_;
            int on_field = 0;
            for (const auto &e : enemies_) on_field += e.alive && kind_counts_for_wave(e.kind);
            if (gate_timer_ <= 0.0 || (on_field == 0 && gates_.empty())) {
                open_gate();
                gate_timer_ = rng_.range(2.6, 4.0);
            }
        }
        if (enemies_left() == 0) {
            clear_wave();
        } else if (plan_.crate_chance > 0 && !lurking()) {
            bool crate = false;
            for (const auto &e : enemies_) crate = crate || e.kind == Kind::Crate;
            if (!crate && rng_.unit() < plan_.crate_chance * dt_) spawn_crate();
        }
        break;
    case Phase::Dying:
        if (phase_t_ >= kDyingTime) {
            phase_ = lives_ > 0 ? Phase::Respawn : Phase::GameOver;
            phase_t_ = 0.0;
        }
        break;
    case Phase::Respawn:
        // The centre once it is clear; after kRespawnWait, the clearest spot on
        // the field, with extra protection if even that is crowded.
        if (center_clear() || phase_t_ > kRespawnWait) {
            const bool centre = center_clear();
            const Vec2 at = centre ? Vec2{w_ * 0.5, h_ * 0.5} : safest_spot();
            const bool crowded = !centre && spot_clearance(at) < kSafeRadius;
            place_ship_at_center();
            ship_.pos = at;
            ship_.prev_pos = at;
            invuln_ = kRespawnInvuln + (crowded ? kRespawnCrowdedInvuln : 0.0);
            invuln_hold_ = 0.0;
            lurk_t_ = 0.0;
            phase_ = Phase::Playing;
            phase_t_ = 0.0;
            if (enemies_left() == 0) clear_wave();
        }
        break;
    case Phase::Rest:
        if (phase_t_ >= kRestTime) {
            if (won_) {
                // The course is done: the run ends here (the App shows the ending).
                phase_ = Phase::GameOver;
                phase_t_ = 0.0;
            } else if (sector_end(wave_)) {
                phase_ = Phase::Tunnel;
                phase_t_ = 0.0;
                tunnel_skipped_ = false;
                lean_ = 0.0;
                bullets_.clear();
                scorches_.clear();  // a new sector starts clean
                events_.push_back(Event::TunnelStart);
            } else {
                start_wave(mode_next_wave(mode_, wave_));
            }
        }
        break;
    case Phase::Tunnel:
        if (fire_edge && phase_t_ >= kTunnelSkipAfter) tunnel_skipped_ = true;
        if (phase_t_ >= kTunnelTime || tunnel_skipped_) {
            ship_.thrusting = false;
            start_wave(mode_next_wave(mode_, wave_));
        }
        break;
    case Phase::GameOver:
        break;
    }
}

void Game::emit(Event e, Vec2 pos, Vec2 vel)
{
    events_.push_back(e);
    event_src_.resize(events_.size());
    event_src_.back() = {pos, vel, true};
}

EventSource Game::event_source(size_t i) const
{
    if (i < event_src_.size() && event_src_[i].positional) return event_src_[i];
    return {ship_.pos, ship_.vel, false};
}

double threat_level(const Game &g)
{
    // How hot the fight is, 0..1, for the adaptive music.
    if (g.phase() != Phase::Playing) return 0.0;
    double t = std::min(1.0, g.enemies_left() / 16.0) * 0.55;
    int close = 0, shots = 0;
    for (const auto &e : g.enemies()) {
        if (e.alive && torus_distance(e.pos, g.ship().pos, g.world_w(), g.world_h()) < 260) ++close;
    }
    for (const auto &b : g.bullets()) {
        if (b.hostile && torus_distance(b.pos, g.ship().pos, g.world_w(), g.world_h()) < 320) ++shots;
    }
    t += std::min(0.3, close * 0.1) + std::min(0.2, shots * 0.07);
    if (g.boss_active()) t = std::max(t, 0.7);
    if (g.red_alert()) t = std::max(t, 0.6);
    return std::clamp(t, 0.0, 1.0);
}

double spot_killer(double age, double t, bool motion)
{
    const double fade = std::clamp((age - 2.0) / 5.0, 0.0, 1.0);
    double a = 1.0 - 0.45 * fade * fade * (3.0 - 2.0 * fade);
    if (motion) a *= 1.0 - 0.06 * fade * (0.5 + 0.5 * std::sin(t * 0.9));
    return a;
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
    // The demo raises its shield for a shot about to land too (B2), so it lives to show the bosses.
    if (!in.shield && g.shield() > 0.1) {
        for (const auto &b : g.bullets()) {
            if (!b.hostile) continue;
            const Vec2 rel = b.pos - me.pos;  // enemy shots do not wrap
            const double dist = length(rel);
            const double closing = -dot(rel, b.vel - me.vel) / std::max(1.0, dist);
            if (dist < 90.0 || (closing > 0.0 && dist / closing < 0.3)) {
                in.shield = true;
                break;
            }
        }
    }
    return in;
}

std::vector<Threat> incoming_threats(const Game &g, double horizon, double miss)
{
    std::vector<Threat> out;
    const Ship &me = g.ship();
    if (!me.alive) return out;
    for (const auto &b : g.bullets()) {
        if (!b.hostile) continue;
        const Vec2 rel = b.pos - me.pos;  // enemy shots do not wrap
        const Vec2 rv = b.vel - me.vel;
        const double vv = dot(rv, rv);
        if (vv < 1.0) continue;
        const double tc = -dot(rel, rv) / vv;
        if (tc < 0.0 || tc > horizon) continue;
        const Vec2 m = rel + rv * tc;
        if (length(m) > miss) continue;
        out.push_back({b.pos, std::atan2(rel.y, rel.x), tc});
    }
    return out;
}

Vec2 lead_point(const Game &g, const Enemy &e)
{
    const Vec2 d = torus_delta(g.ship().pos, e.pos, g.world_w(), g.world_h());
    return g.ship().pos + d + e.vel * (length(d) / kBulletSpeed);
}

const Enemy *lock_target(const Game &g)
{
    const Ship &me = g.ship();
    if (!me.alive) return nullptr;
    const Enemy *best = nullptr;
    double best_score = 1e18;
    for (const auto &e : g.enemies()) {
        if (!e.alive || e.kind == Kind::Crate) continue;
        const Vec2 d = torus_delta(me.pos, e.pos, g.world_w(), g.world_h());
        const double dist = length(d);
        if (dist > 700.0) continue;
        const double off = std::fabs(angle_diff(me.angle, std::atan2(d.y, d.x)));
        if (off > 0.35) continue;
        const double score = off * 400.0 + dist;
        if (score < best_score) {
            best_score = score;
            best = &e;
        }
    }
    return best;
}

}  // namespace space
