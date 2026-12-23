// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Game rules for Lunduke Space. No SDL or drawing here, so the tests can
// drive every rule (wrap, collisions, splitting, scoring, waves) directly.

#pragma once

#include "vec.hpp"

#include <array>
#include <limits>
#include <string>
#include <vector>

namespace space {

inline constexpr double kStep = 1.0 / 60.0;  // fixed logic step, seconds
inline constexpr double kWorldH = 900.0;      // world height; width follows the screen

// Enemy names are Lunduke Space's own.
// Core and Pod are the mothership's parts (the boss at the end of each sector).
enum class Kind { Cube, Frame, Spiker, Shard, Hex, Dart, Gyro, Prism, Crate, Core, Pod, Tether };
inline constexpr int kKindCount = 12;

// Rest is the short beat after the last enemy of a wave is cleared (tally, then warp).
// Tunnel is the hyperspace jump between sectors (after the Rest of a sector's last wave).
enum class Phase { WaveIntro, Playing, Respawn, Dying, GameOver, Rest, Tunnel };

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
    Graze,
    Combo,
    Bonus,
    TunnelStart,
    BossShield,   // a shot glances off the shielded core
    PodDown,
    BossDown,
    WarpIn,       // a reinforcement gate opens
    Charge,       // a mothership weapon starts charging
    RedAlert,     // down to the last ship
    TimeUp,       // score attack: the clock ran out
    DryFire,      // fire pressed with every shot already out (held for kFireBuffer)
    LifeBanked,   // an extra ship earned at the ship cap, paid as points instead
};
inline constexpr int kEventCount = int(Event::LifeBanked) + 1;

// Ways to play. Endless is the classic run; the others are short, agreed
// courses with their own high-score tables.
enum class GameMode { Endless, ScoreAttack, Gauntlet, BossRush };
constexpr int kModeCount = 4;
const char *mode_name(GameMode m);   // "ENDLESS", "SCORE ATTACK", ...
const char *mode_id(GameMode m);     // "endless", "attack", "gauntlet", "bossrush" (settings, files)
const char *mode_blurb(GameMode m);  // one line for the menu
GameMode parse_mode(const std::string &id);
GameMode cycle_mode(GameMode m, int dir);
constexpr double kAttackTime = 150.0;     // score attack: two and a half minutes (was 180, B2)...
constexpr double kAttackWaveTime = 8.0;   // ...plus eight seconds per wave cleared (was 10, B2)
constexpr double kAttackDeathPenalty = 15.0;  // score attack: each ship lost costs this many seconds (B2)
constexpr long kAttackComboMult = 2;          // score attack: combo bonuses count double (B2)
constexpr long kAttackAccuracyWeight = 10;    // score attack: plus wave clear bonuses x accuracy x this (B2)
constexpr int kGauntletWaves = 10;        // gauntlet: waves 1-10, two motherships
constexpr int kBossRushBosses = 4;        // boss rush: the first four motherships back to back
int mode_first_wave(GameMode m);
int mode_next_wave(GameMode m, int wave);
bool mode_final_wave(GameMode m, int wave);  // clearing it wins the run

struct Input {
    double turn = 0.0;  // -1 left .. +1 right
    bool thrust = false;
    bool fire = false;  // held; the game fires on the press edge and auto-repeats slowly
    bool shield = false;
    // Point-to-steer (OPTIONS > STEERING: POINT): the heading the stick points at,
    // in radians, or NaN for none. The ship turns toward it at the usual top rate.
    double steer = std::numeric_limits<double>::quiet_NaN();
};

struct Ship {
    Vec2 pos;
    Vec2 vel;
    double angle = -1.5707963267948966;  // facing up
    double fire_cool = 0.0;
    bool alive = true;
    bool thrusting = false;
    double plume = 0.0;  // engine plume 0..1, eases in and out with thrust
    double flare = 0.0;  // seconds left of the flare when thrust is let go
    // Where the step began (set by Game::step), for drawing between steps.
    Vec2 prev_pos;
    double prev_angle = -1.5707963267948966;
    bool has_prev = false;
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
    bool grazed = false;               // never pays a graze (split pieces)
    double graze_wait = 0.0;           // seconds until it can pay another graze
    int grazes = 0;                    // grazes it has paid (each repeat pays half, up to kGrazeRepeats)
    int family = 0;                    // split-family id for the combo (0 = none)
    int hp = 1;                        // hits to destroy (mothership parts take several)
    int slot = -1;                     // Pod: place around the core
    double aim = 0.0;                  // locked firing angle while a telegraph charges
    double flash = 0.0;                // seconds of hit flash left
    Vec2 prev_pos;                     // where the step began, for drawing between steps
    bool has_prev = false;
    bool detached = false;             // Pod: left the rim to hunt the ship (THE OBSERVER)
    int half = 0;                      // Core: 0 whole, 1 or 2 after it splits (HIVE OF KORR)
    int pair = 0;                      // Tether: shared pair id (0 = free / not a twin)
    double orbit = 0.0;                // Tether: angle around the pair centre
    double orbit_w = 1.15;             // Tether: radians per second around the pair centre
};

// A reinforcement gate: opens for kGateTime, then the enemy warps in.
struct Gate {
    Vec2 pos;
    Kind kind = Kind::Cube;
    int size = 3;
    double t = 0.0;
};

// A split's inner core flying apart into the two pieces (cosmetic).
struct SplitFlash {
    Vec2 pos;
    Vec2 dir[2];
    double life = 0.0, max_life = 0.28, radius = 20.0;
    int color = 0;
};

// Where a sound came from (for stereo panning and Doppler). Events with no
// place of their own (wave start, extra life...) report the player's ship.
struct EventSource {
    Vec2 pos;
    Vec2 vel;
    bool positional = false;
};

struct Bullet {
    Vec2 pos;
    Vec2 vel;
    double life = 0.0;
    bool hostile = false;
    int owner = 0;  // reserved; player shots are 0
    bool grazed = false;
    double launch = 0.0;  // seconds left of a slow start (mothership shots, kLaunchTime)
    Vec2 prev_pos;  // where the step began, for drawing between steps
    bool has_prev = false;
};

// A line fragment left behind by an explosion.
struct Shard {
    Vec2 pos;
    Vec2 vel;
    double angle = 0, spin = 0, len = 6;
    double life = 0, max_life = 1;
    int color = 0;  // palette index, see render
};

// A long line piece of a wrecked ship or enemy: tumbles outward and fades.
struct Debris {
    Vec2 pos;
    Vec2 vel;
    double angle = 0, spin = 0, len = 20;
    double life = 0, max_life = 1.4;
    int color = 0;
};

// A burst of short radial ticks where a shot lands.
struct Spark {
    Vec2 pos;
    double life = 0, max_life = 0.22;
    double angle = 0, reach = 18;
    int count = 7;
    int color = 0;
};

enum class PopupKind { Graze, Combo, Life, Crate };

// Floating score text (graze, combo, crate pickups).
struct Popup {
    Vec2 pos;
    PopupKind kind = PopupKind::Graze;
    long value = 0;
    int chain = 0;
    double life = 0, max_life = 1.0;
};

// The tally shown during the rest beat after a wave.
struct ClearTally {
    int wave = 0;
    long shots = 0, hits = 0;
    int percent = 0;
    long wave_bonus = 0, accuracy_bonus = 0;
    int sector = 0;          // set when this clear finished a sector
    long sector_bonus = 0;
    double time_bonus = 0;   // score attack seconds added
};

// A mothership core coming apart: its own edges fly off one by one (cosmetic).
struct Unzip {
    Vec2 pos;
    Vec2 vel;
    double rx = 0, ry = 0, rz = 0;  // the pose it died in
    double radius = 64;
    double life = 0, max_life = 1.1;
};

// A faint dashed ring left where something died; fades over kScorchLife.
struct Scorch {
    Vec2 pos;
    double radius = 20;
    int color = 0;
    double age = 0;
};
inline constexpr int kMaxScorch = 24;
inline constexpr double kScorchLife = 20.0;

// An expanding shock ring drawn around a big explosion.
struct Ring {
    Vec2 pos;
    double life = 0, max_life = 0.6, radius = 60;
    int color = 0;
};

struct WavePlan {
    int cubes = 0, frames = 0, spikers = 0, hexes = 0, gyros = 0, prisms = 0;
    int twins = 0;               // tethered pairs (each pair is two Kind::Tether)
    bool well = false;           // a gravity well bends shots, enemies and the ship
    double speed = 1.0;          // enemy speed multiplier
    double prism_fire = 4.0;     // seconds between Prism shots
    double crate_chance = 0.0;   // chance per second a bonus Crate drifts across
    int total() const { return cubes + frames + spikers + hexes + gyros + prisms + twins * 2; }
};

WavePlan wave_plan(int wave);

double kind_radius(Kind k, int size);
int kind_points(Kind k, int size);
bool kind_counts_for_wave(Kind k);

// Palette slots. The renderer turns these into colours.
enum Pal { kWhite, kGreen, kRed, kBlue, kCyan, kYellow, kOrange, kPalCount };
int kind_color(Kind k);

// Timing and scoring knobs for the added retro-arcade rules.
inline constexpr double kIntroTime = 2.0;
inline constexpr double kEarlyIntroTime = 1.2;  // waves 1-3: shorter intro (P3)
// The wave intro's length for a wave.
double intro_time(int wave);       // "WAVE N" before the enemies arrive
inline constexpr double kRestTime = 1.4;        // quiet beat after a clear
inline constexpr int kGrazePoints = 200;      // was 25 (LS-19)
inline constexpr double kGrazeRearm = 2.0;    // an enemy pays a graze again after this many seconds (LS-19)
// Grazes are measured between the drawn outlines (hitshape.hpp): a pass pays
// when the lines are visibly apart (more than the clear distance) and within the band.
inline constexpr double kGrazeBand = 26.0;      // reach of the graze band, world units (was 22, LS-19)
inline constexpr double kGrazeClear = 4.0;      // ship vs enemy: lines visibly apart
inline constexpr double kShotGrazeClear = 6.5;  // ship vs an enemy shot (drawn 5 units across)
// The same enemy pays less each time it is grazed again (halved), and at most
// kGrazeRepeats times a wave, so circling one enemy is not a score farm.
inline constexpr int kGrazeRepeats = 3;
// Lurking: kLurkTime seconds in play without a kill stops grazes and crates
// paying, and a hunter Dart warps in every kLurkHunterEvery seconds after that.
inline constexpr double kLurkTime = 20.0;
inline constexpr double kLurkHunterEvery = 8.0;
// Fire: a press with every shot out is held this long and fires the moment
// one lands (no press is eaten), and the cooldown runs only for shots fired.
inline constexpr double kFireBuffer = 0.15;
// Hit shapes: how far outside the drawn line still counts.
inline constexpr double kShotReach = 3.0;         // the player's shot vs an enemy outline
inline constexpr double kHostileShotReach = 1.5;  // an enemy shot's centre vs the ship's arrowhead (it is drawn 5 across: a forgiving core)
// Respawn: wait this long for the centre to clear, then take the clearest spot
// on the field; a spot that is not fully clear gets extra protection.
inline constexpr double kRespawnWait = 2.5;
inline constexpr double kRespawnCrowdedInvuln = 1.5;
// Protection never runs out while the ship still overlaps an enemy (up to this much longer).
inline constexpr double kInvulnHoldMax = 2.0;
// Points per kill grow each sector, so later sectors pay more (kind points x (1 + step x (sector - 1))).
inline constexpr double kSectorPointsStep = 0.25;
inline constexpr double kComboWindow = 1.6;     // seconds to kill every piece of a split
inline constexpr double kChainWindow = 4.0;     // seconds between combos to keep a chain
inline constexpr long kComboBase = 50;          // x chain level
inline constexpr int kMaxChain = 5;
inline constexpr double kShakeDecay = 1.6;      // trauma per second
inline constexpr double kCrateTip = 3.5;        // seconds the first-crate tip shows

// Chance that a bonus crate is the rare gold extra-life crate: from wave 3,
// kGoldCrateBase, rising kGoldCrateStep a wave to kGoldCrateMax (was 6% + 1% to 15%).
inline constexpr double kGoldCrateBase = 0.04;
inline constexpr double kGoldCrateStep = 0.005;
inline constexpr double kGoldCrateMax = 0.08;
// Chance that a bonus crate is the rare gold extra-life crate.
double life_crate_chance(int wave);
// Hit rate bonus at the end of a wave (0 if fewer than 8 shots were fired).
int accuracy_percent(long shots, long hits);
long accuracy_bonus(long shots, long hits);

// Sectors: every kWavesPerSector waves form a named sector with its own colours.
// Clearing a sector's last wave pays a sector bonus and jumps through hyperspace.
inline constexpr int kWavesPerSector = 5;
inline constexpr int kThemeCount = 6;
inline constexpr double kTunnelTime = 3.4;      // hyperspace jump, seconds
inline constexpr double kTunnelSkipAfter = 0.35; // fire skips the jump after this
int sector_of(int wave);                         // 1-based
int wave_in_sector(int wave);                    // 1..kWavesPerSector
bool sector_start(int wave);
bool sector_end(int wave);
std::string sector_name(int sector);             // "THE CYAN DRIFT"
int sector_theme(int sector);                    // colour theme, 0..kThemeCount-1
long sector_bonus(int sector);

// Mothership (boss) wave: the last wave of every sector.
bool boss_wave(int wave);
int boss_pods(int sector);
int pod_hp(int sector);
int core_hp(int sector);
Kind pod_peel(int slot);            // the known enemy a pod peels off into
bool pod_fires(int slot);
// Seconds between a firing pod's shots: slow at the first mothership, faster each sector (LS-05).
double pod_fire_gap(int sector);
// Speed of Prism, pod and core shots: a little faster each sector so late sectors keep getting harder (LS-04).
double enemy_shot_speed(int sector);
std::string boss_name(int sector);
inline constexpr double kCoreRadius = 64.0;
inline constexpr double kPodOrbit = 118.0;
inline constexpr double kPodRadius = 24.0;
// Prism shots in sectors 1-2 fly at this fraction of enemy_shot_speed (B1, round 3).
inline constexpr double kEarlyPrismShot = 0.8;
// Each sector's mothership has one signature move, always signalled
// kTraitTelegraph seconds before it happens. Later laps repeat the six.
enum class BossTrait {
    Plain,    // CARRIER ARGUS: the plain wheel
    Reverse,  // DREADNOUGHT VESTA: the pod ring stops and spins back the other way, faster
    Split,    // HIVE OF KORR: at half strength the bare core splits into two halves
    Twin,     // WARDEN NOX: a mirror image across the wrap fires with it while the pods hold
    Seekers,  // THE OBSERVER: pods let go of the rim and hunt the ship
    Jump,     // SOLAR TYRANT: the whole mothership jumps across the field
};
BossTrait boss_trait(int sector);
BossTrait boss_trait_b(int sector);        // second signature on an apex mothership, else Plain
bool apex_boss(int sector);                // sector 7 on: two earlier signature moves
const char *boss_trait_name(BossTrait t);   // "REVERSING RING", ...
inline constexpr double kTraitTelegraph = 1.2;  // seconds of warning before every trait move
inline constexpr double kTraitFirst = 5.0;      // first move after the mothership arrives
inline constexpr double kReverseEvery = 7.0;
inline constexpr double kReverseBoost = 1.8;    // ring spin right after a reversal
inline constexpr double kSeekEvery = 8.0;
inline constexpr int kMaxSeekers = 2;
inline constexpr double kSeekerTop = 85.0;      // a hunting pod's top speed (the ship tops 540)
inline constexpr double kJumpEvery = 7.5;
inline constexpr double kJumpClear = 300.0;     // a jump never lands closer than this to the ship
inline constexpr int kTwinEvery = 2;            // the twin fires on every second shielded volley
inline constexpr int kApexMaxSeekers = 1;       // apex hunting pods: one at a time, not two
inline constexpr int kHitHoldSteps = 2;         // draw-only hold after a large split or a pod dies
inline constexpr double kWellMass = 1.53e6;     // gravity-well GM, world units
inline constexpr double kWellSoft = 90.0;       // softening so the centre never spikes
inline constexpr double kWellMaxAccel = 90.0;   // well below ship thrust (430), so a well is escapable
inline constexpr double kWellCore = 120.0;      // inside this radius the pull fades and a small push-out starts
inline constexpr double kWellPush = 55.0;       // outward accel at the centre, so an idle ship cannot park there
inline constexpr double kWellDraw = 118.0;      // drawn radius of the wireframe well
inline constexpr double kTetherSpan = 52.0;     // half-length of the glowing tether
inline constexpr double kTetherSpin0 = 1.15;    // starting orbit rate, rad/s
inline constexpr double kTetherSpinMax = 3.4;   // cap after the partner is shot
inline constexpr int kTetherHp = 2;             // first shot spins the partner; second kills
class Game;
// Shots and spread of the core's fan right now (the telegraph draws the same).
int core_fan_shots(const Game &g, const Enemy &core);
double core_fan_spread(const Game &g, const Enemy &core);
// Attack telegraphs: how long a shot is signalled before it fires.
inline constexpr double kTelegraph = 0.55;
inline constexpr double kCoreTelegraph = 0.8;
// 0..1 while a shot is charging (Prism, firing Pods, Core), else 0.
double attack_charge(const Enemy &e);
// Warp-in reinforcements: some of a wave arrives later through gates.
inline constexpr double kGateTime = 1.1;
int held_back(int wave);
// Cinematic camera: punch-in zoom on big kills, slow motion on the last blow.
inline constexpr double kFlareTime = 0.2;  // engine flare after thrust is released
// HUD spot-killer: brightness for a readout that last changed `age` seconds ago.
// Fresh values are full bright, stale ones dim to 0.55 (like a vector monitor
// protecting its tube); with motion on they also breathe very gently.
double spot_killer(double age, double t, bool motion);
class Game;
// How hot the fight is right now, 0 (calm) .. 1 (boss, swarmed), for the music.
double threat_level(const Game &g);
constexpr double kSlowFactor = 0.3;
inline constexpr double kSlowTime = 0.9;  // real seconds

inline constexpr int kStartLives = 3;
inline constexpr int kGauntletLives = 1;  // Gauntlet starts with fewer ships (B3)
inline constexpr int kMaxLives = 6;
// Extra ships at 30,000, 100,000 and 200,000, then every kExtraLifeEvery
// (was 20k/50k/100k + 35k: ten extra ships a run for an average player).
inline constexpr long kExtraLifeFirst[3] = {30000, 100000, 200000};
inline constexpr long kExtraLifeEvery = 150000;
// Mothership fire, tunable. Pods fire every kPodFireGap[sector 1, 2, 3+]
// seconds, stretched once more than kPodFireFull pods fire so a big ring adds
// targets, not a wall of shots. The core fires every kCoreShieldedGap seconds
// behind its shield and kCoreExposedGap once open, times kCoreSectorSlow for
// sectors 1, 2 and 3+; its open fan is at most kCoreFanMax shots.
inline constexpr double kPodFireGap[3] = {5.2, 5.2, 5.4};  // sectors 2 and 3+ eased (B1)
inline constexpr int kPodFireFull = 4;
inline constexpr double kPodFirstShot = 2.0;  // seconds after arrival before the first pod fires
inline constexpr double kCoreShieldedGap = 3.6;
inline constexpr double kCoreExposedGap = 2.4;
inline constexpr double kCoreSectorSlow[3] = {1.5, 1.45, 1.3};  // sectors 2 and 3+ eased (B1)
inline constexpr int kCoreFanMax = 6;
inline constexpr int kFirstCoreFan = 4;  // the first mothership's open fan (then 4 + sector, to kCoreFanMax)
// Core shots leave the muzzle at kLaunchSpeed of full speed and reach it over
// kLaunchTime seconds, so a fan fired at point-blank range can still be read
// and dodged (it was a quarter of a new player's mothership losses).
inline constexpr double kLaunchTime = 0.4;
inline constexpr double kLaunchSpeed = 0.45;
// Pod shot speed as a share of the sector's shot speed, sectors 1..4 (then 1):
// the shielded phase was where most mothership deaths came from.
inline constexpr double kPodShotSpeed[4] = {0.65, 0.72, 0.78, 0.84};  // sectors 2-4 eased (B1)
// Within a sector the waves climb toward the mothership: enemy speed is
// multiplied, and the Prism fire gap divided, by kSectorRamp[wave in sector - 1],
// so the waves before a boss lead up to it instead of a flat run and a wall.
inline constexpr double kSectorRamp[5] = {1.0, 1.05, 1.12, 1.22, 1.0};
inline constexpr double kMaxPlanSpeed = 2.2;  // the ramp never pushes enemy speed past this
// The first wave with a (slow) Prism, so shots arrive before the first boss.
inline constexpr int kFirstPrismWave = 2;
// An extra ship (or gold crate) earned with every slot full pays this instead.
inline constexpr long kLifeAtCapPoints = 5000;
// Gauntlet is a fixed course: no extra ships from score, only from gold crates.
inline constexpr bool kGauntletScoreLives = false;
// The score counter stops here (nine digits, as the table stores).
inline constexpr long kMaxScore = 999999999L;
inline constexpr int kBossRushLives = 3;  // was 5 (B3: Boss Rush was won by almost every shield user)
// Gauntlet and Boss Rush: shooters fire this much sooner and shots fly this much faster (B3).
inline constexpr double kModeFireGap = 0.75;
inline constexpr double kModeShotSpeed = 1.12;
inline constexpr int kMaxPlayerBullets = 5;
inline constexpr double kShipRadius = 14.0;

class Game {
public:
    Game(double world_w, double world_h, uint64_t seed);

    void step(const Input &in);  // one kStep
    // A copy posed `alpha` of the way through the last step (0 = where it began,
    // 1 = as it is), for drawing between fixed steps on a fast display. Moving
    // things only: rules, timers and scores are those of the current step.
    Game interpolated(double alpha) const;
    // The same into an existing game, reusing its storage (the per-frame path).
    void interpolate_into(Game &out, double alpha) const;

    // Round 3: mothership traits, unzip and scorch, shield ripple, boss arrival.
    BossTrait trait() const { return boss_trait(sector()); }
    BossTrait trait_b() const { return boss_trait_b(sector()); }
    bool has_trait(BossTrait t) const { return trait() == t || trait_b() == t; }
    double trait_charge() const;              // 0..1 while a trait move is signalled, else 0
    double trait_charge_b() const;            // second apex telegraph, else 0
    Vec2 trait_target() const;                // Jump: where it lands
    int trait_slot() const;                   // Seekers: the pod about to let go (-1 none)
    Vec2 trait_target_b() const { return trait2_to_; }
    int trait_slot_b() const { return trait2_slot_; }
    double ring_spin() const { return ring_spin_; }   // Reverse: current ring direction and speed (1 = normal)
    bool twin_active() const;                 // Twin: the mirror image is up
    Vec2 twin_pos() const;
    double twin_aim() const { return twin_aim_; }
    bool twin_fires_next() const { return twin_volley_ % kTwinEvery == kTwinEvery - 1; }
    const std::vector<Unzip> &unzips() const { return unzips_; }
    const std::vector<Scorch> &scorches() const { return scorches_; }
    double shield_hit_angle() const { return shield_hit_a_; }  // where the last shield hit landed (from the ship)
    bool boss_incoming() const { return phase_ == Phase::WaveIntro && boss_wave(wave_); }
    Vec2 boss_arrival() const { return boss_at_; }   // where the next mothership will appear

    // Setup helpers (tests, the attract demo).
    void start_wave(int wave);
    // Start a run in a mode (the constructor starts an Endless run at wave 1).
    void begin(GameMode m);
    GameMode mode() const { return mode_; }
    double attack_left() const { return attack_left_; }  // score attack seconds left
    bool won() const { return won_; }          // cleared the mode's final wave
    bool time_up() const { return time_up_; }  // score attack ended on the clock
    int bosses_down() const { return bosses_down_; }
    int waves_cleared() const { return waves_cleared_; }
    void clear_enemies() { enemies_.clear(); reserve_.clear(); gates_.clear(); }  // and any reinforcements
    void add_enemy(const Enemy &e) { enemies_.push_back(e); }
    void add_bullet(const Bullet &b) { bullets_.push_back(b); }
    Enemy make_enemy(Kind k, int size, Vec2 pos, Vec2 vel);
    void set_invulnerable(double s) { invuln_ = s; }
    void set_phase(Phase p) { phase_ = p; }
    void set_lives(int n) { lives_ = n; }
    void set_shield(double s) { shield_ = s; }
    void spawn_crate();                 // a bonus crate drifts in (maybe the gold one)
    void add_shake(double trauma);
    void set_wave_tally(long shots, long hits) { wave_shots_ = shots; wave_hits_ = hits; }  // tests

    // Rules exposed for tests.
    void add_score(long points);
    void destroy_enemy(size_t index);  // splits / releases children, scores
    void lose_ship();

    // State.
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
    const Ship &ship() const { return ship_; }
    Ship &ship_mut() { return ship_; }
    const std::vector<Enemy> &enemies() const { return enemies_; }
    const std::vector<Bullet> &bullets() const { return bullets_; }
    const std::vector<Shard> &shards() const { return shards_; }
    const std::vector<Ring> &rings() const { return rings_; }
    const std::vector<Debris> &debris() const { return debris_; }
    const std::vector<Spark> &sparks() const { return sparks_; }
    const std::vector<Popup> &popups() const { return popups_; }
    const std::vector<Kind> &new_kinds() const { return new_kinds_; }
    const ClearTally &tally() const { return tally_; }
    double shake() const { return shake_; }  // 0..1 trauma, decays on its own
    double warp() const;                     // 0..1 starfield streak between waves
    int sector() const { return sector_of(wave_); }
    const std::vector<Gate> &gates() const { return gates_; }
    const std::vector<SplitFlash> &split_flashes() const { return split_flashes_; }
    // 1 right after the shield takes a hit, easing to 0 (the lattice flashes).
    double shield_flash() const { return shield_flash_; }
    // Seconds since the score / lives last changed (the HUD spot-killer dims stale readouts).
    double score_age() const { return score_age_; }
    double lives_age() const { return lives_age_; }
    int reserve() const { return int(reserve_.size()); }  // reinforcements still to come
    const Enemy *core() const;                // the mothership core, if alive
    int pods_left() const;
    bool boss_active() const { return core() != nullptr; }
    double punch_zoom() const;                // 0 = none; extra zoom for the camera
    Vec2 punch_focus() const { return punch_at_; }
    bool slow_motion() const { return cinematic_ && slow_t_ > 0.0; }
    double time_scale() const { return dt_ / kStep; }
    void set_cinematic(bool on) { cinematic_ = on; }  // slow motion (off with motion effects)
    bool red_alert() const;                   // on the last ship
    void punch(Vec2 at, double strength);
    double tunnel() const;                   // 0..1 progress through the hyperspace jump
    double tunnel_lean() const { return lean_; }  // -1..1, the stick bends the tunnel
    bool tunnel_skipped() const { return tunnel_skipped_; }
    int chain() const { return chain_; }
    int best_chain() const { return best_chain_; }
    int tip() const { return tip_; }         // 0 none, 1 crate, 2 gold crate
    double tip_time() const { return tip_t_; }
    long graze_total() const { return graze_total_; }
    long graze_count() const { return graze_count_; }
    const std::vector<Event> &events() const { return events_; }
    EventSource event_source(size_t i) const;
    int enemies_left() const;  // enemies that must die to clear the wave
    long hits() const { return hits_; }
    long shots() const { return shots_; }
    double play_time() const { return play_time_; }
    double lurk_time() const { return lurk_t_; }      // seconds in play since the last kill
    // Mode pressure for Gauntlet and Boss Rush (B3): 1 in Endless and Score Attack.
    double mode_fire_scale() const;
    double mode_shot_scale() const;
    bool lurking() const { return lurk_t_ >= kLurkTime; }
    bool well_active() const { return well_on_; }
    Vec2 well_pos() const { return well_pos_; }
    Vec2 well_accel(Vec2 p) const;            // pull toward the well, capped
    int hit_hold() const { return hit_hold_; }  // draw-only frames of hit-stop left
    void resize(double w, double h);

private:
    void spawn_wave_enemies();
    void update_ships(const Input &in);
    void update_enemies();
    void update_bullets();
    void sweep_bullets();
    void switch_phase();  // end of step: phase changes  // drop spent shots (never call inside a loop over bullets_)
    void collide();
    void burst(Vec2 at, Vec2 vel, int color, int count, double size, double speed = 1.0);
    bool center_clear() const;
    void place_ship_at_center();
    void clear_wave();
    void graze();
    void spark(Vec2 at, int color, int count = 7, double reach = 18.0);
    void debris(Vec2 at, Vec2 vel, int color, int count, double len);
    void popup(Vec2 at, PopupKind kind, long value, int chain = 0);
    void family_kill(const Enemy &dead);
    WavePlan plan_{};

    double w_, h_;
    Rng rng_;
    Phase phase_ = Phase::WaveIntro;
    double phase_t_ = 0.0;
    long score_ = 0;
    long next_extra_ = kExtraLifeFirst[0];
    int extras_earned_ = 0;
    int lives_ = kStartLives;
    int wave_ = 0;
    double shield_ = 1.0;
    bool shield_on_ = false;
    double invuln_ = 0.0;
    bool fire_held_ = false;
    double crate_timer_ = 0.0;
    long hits_ = 0, shots_ = 0;
    double play_time_ = 0.0;

    Ship ship_{};

    std::vector<Enemy> enemies_;
    std::vector<Bullet> bullets_;
    std::vector<Shard> shards_;
    std::vector<Ring> rings_;
    std::vector<Debris> debris_;
    std::vector<Spark> sparks_;
    std::vector<Popup> popups_;
    std::vector<Event> events_;
    std::vector<EventSource> event_src_;
    GameMode mode_ = GameMode::Endless;
    double attack_left_ = 0.0;
    bool won_ = false, time_up_ = false;
    int bosses_down_ = 0, waves_cleared_ = 0;
    void emit(Event e, Vec2 pos, Vec2 vel);

    struct Family {
        int id = 0;
        int size = 0;
        int kills = 0;
        double first_t = 0.0;
        bool done = false;
    };
    std::vector<Family> families_;
    int next_family_ = 1;
    int chain_ = 0;
    int best_chain_ = 0;
    double chain_t_ = -1000.0;
    double shake_ = 0.0;
    long wave_shots_ = 0, wave_hits_ = 0;
    ClearTally tally_{};
    std::array<bool, kKindCount> seen_{};
    std::vector<Kind> new_kinds_;
    int tip_ = 0;
    double tip_t_ = 0.0;
    bool seen_crate_ = false, seen_life_crate_ = false;
    long graze_total_ = 0;
    long graze_count_ = 0;
    double lean_ = 0.0;
    bool tunnel_skipped_ = false;
    std::vector<Gate> gates_;
    std::vector<Enemy> reserve_;
    double gate_timer_ = 0.0;
    std::vector<SplitFlash> split_flashes_;
    double shield_flash_ = 0.0, score_age_ = 0.0, lives_age_ = 0.0;
    long seen_score_ = 0;
    int seen_lives_ = -1;
    double dt_ = kStep;
    double slow_t_ = 0.0;
    bool cinematic_ = false;
    Vec2 punch_at_{};
    double punch_t_ = 10.0, punch_s_ = 0.0;
    bool alerted_ = false;
    bool wave_start_pending_ = false;
    bool fire_edge_ = false;
    double fire_buffer_ = 0.0;   // a press waiting for a free shot (kFireBuffer)
    double lurk_t_ = 0.0;        // seconds in play since the last kill
    double hunter_t_ = 0.0;      // lurking: seconds until the next hunter
    double invuln_hold_ = 0.0;   // protection held on while overlapping something
    bool try_fire();             // fires if a shot slot is free
    double spot_clearance(Vec2 p) const;
    Vec2 safest_spot() const;
    bool ship_overlapping() const;
    long kill_points(const Enemy &e) const;
    void bank_life(Vec2 at, long points);
    void spawn_hunter();
    void spawn_boss();
    void spawn_tether_pair();
    void place_well();
    void update_tethers();
    void spin_tether_partner(int pair, size_t hit_index);
    void free_tether_partner(int pair);
    Vec2 pick_boss_spot_rng();
    void update_trait(size_t core_index);
    void update_one_trait(size_t core_index, BossTrait tr, double &trait_t, double &trait_tele, int &trait_slot, Vec2 &trait_to);
    void split_core(size_t index);
    void add_scorch(Vec2 at, double radius, int color);
    void core_volley(Enemy &core, Vec2 from, double aim, int shots, double spread, double speed);
    double trait_t_ = 0.0, trait_tele_ = 0.0;
    Vec2 trait_to_{};
    int trait_slot_ = -1;
    double trait2_t_ = 0.0, trait2_tele_ = 0.0;
    Vec2 trait2_to_{};
    int trait2_slot_ = -1;
    bool well_on_ = false;
    Vec2 well_pos_{};
    int hit_hold_ = 0;
    bool hit_hold_fresh_ = false;
    int next_pair_ = 1;
    double ring_spin_ = 1.0, ring_dir_ = 1.0;
    bool split_pending_ = false;
    double twin_aim_ = 0.0;
    int twin_volley_ = 0;
    Vec2 boss_at_{};
    std::vector<Unzip> unzips_;
    std::vector<Scorch> scorches_;
    double shield_hit_a_ = 0.0;
    void update_boss(Enemy &core);
    void open_gate();
    void hit_part(size_t index, Vec2 at);  // a shot on a multi-hit part
};

// Round 3 HUD helpers (OPTIONS > THREAT HUD).
// A hostile shot that will pass within `miss` world units of the ship inside
// `horizon` seconds: its bearing from the ship and the time to its closest pass.
struct Threat {
    Vec2 pos;
    double bearing = 0.0;
    double t = 0.0;
};
std::vector<Threat> incoming_threats(const Game &g, double horizon = 0.9, double miss = 40.0);
// The enemy the nose already points at (within 0.35 rad, 700 units), or null. No aim help.
const Enemy *lock_target(const Game &g);
// Where a shot fired now would meet that enemy (its lead point).
Vec2 lead_point(const Game &g, const Enemy &e);

// Simple pilot for the title-screen attract demo and the UI self-test:
// turn toward the closest threat, shoot, and shield when something is close.
Input autopilot(const Game &g, double t);

}  // namespace space
