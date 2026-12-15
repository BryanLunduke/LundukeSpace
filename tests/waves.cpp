// SPDX-License-Identifier: GPL-3.0-or-later
// Waves and difficulty ramp.
#include "check.hpp"
#include "game.hpp"

using namespace space;

TEST(first_wave_is_cubes_only)
{
    const WavePlan p = wave_plan(1);
    CHECK(p.cubes == 4);
    CHECK(p.frames + p.spikers + p.hexes + p.gyros + p.prisms == 0);
    CHECK_NEAR(p.speed, 1.0, 1e-9);
    CHECK(p.crate_chance == 0.0);
}

TEST(new_enemy_each_early_wave)
{
    CHECK(wave_plan(1).frames == 0 && wave_plan(2).frames > 0);
    CHECK(wave_plan(2).spikers == 0 && wave_plan(3).spikers > 0);
    CHECK(wave_plan(3).hexes == 0 && wave_plan(4).hexes > 0);
    CHECK(wave_plan(4).gyros == 0 && wave_plan(5).gyros > 0);
    CHECK(wave_plan(kFirstPrismWave - 1).prisms == 0 && wave_plan(kFirstPrismWave).prisms == 1);  // one slow Prism well before the first boss
    CHECK(wave_plan(kFirstPrismWave).prism_fire > 4.0);  // the first Prism is slow
    CHECK(wave_plan(3).prism_fire > 3.0);  // waves 3-4 fire a little sooner now (P1)
}

TEST(difficulty_never_eases)
{
    // The same slot of the next sector is never easier, and within a sector the
    // waves climb toward the mothership (kSectorRamp); only the first wave of a
    // new sector may step back down from the wave before the boss.
    for (int w = 1; w < 60; ++w) {
        const WavePlan a = wave_plan(w), b = wave_plan(w + 1), c = wave_plan(w + kWavesPerSector);
        CHECK(b.total() >= a.total());
        CHECK(b.crate_chance >= a.crate_chance);
        // From wave 11 each sector theme shapes its waves (P2), so speed and
        // Prism pacing may differ between sectors; the totals still never drop.
        if (w < 11) {
            CHECK(c.speed >= a.speed - 1e-9);
            CHECK(c.prism_fire <= a.prism_fire + 1e-9);
        }
        if (wave_in_sector(w) < kWavesPerSector - 1) {
            CHECK(b.speed >= a.speed);
            CHECK(b.prism_fire <= a.prism_fire);
        }
    }
    CHECK(wave_plan(10).total() > wave_plan(1).total() * 2);
    CHECK(wave_plan(100).speed <= 2.0);
    for (int w = 1; w < 120; ++w) CHECK(wave_plan(w).speed <= kMaxPlanSpeed + 1e-9);
    CHECK(wave_plan(100).prism_fire >= 1.2);
    CHECK(wave_plan(100).total() <= 23);
}

TEST(sector_ramp_leads_into_the_boss)
{
    // Waves 1-4 of a sector get harder each step; the boss wave plan is unramped.
    for (int s = 0; s < 4; ++s) {
        const int w0 = s * kWavesPerSector + 1;
        for (int k = 0; k < 3; ++k) CHECK(wave_plan(w0 + k + 1).speed > wave_plan(w0 + k).speed || wave_plan(w0 + k + 1).speed >= kMaxPlanSpeed - 1e-9);
    }
    CHECK_NEAR(kSectorRamp[kWavesPerSector - 1], 1.0, 1e-12);
    CHECK_NEAR(kSectorRamp[0], 1.0, 1e-12);  // wave 1 is unchanged
}

TEST(wave_intro_then_spawn_away_from_ship)
{
    Game g(1440, 900, 3);
    CHECK(g.phase() == Phase::WaveIntro);
    CHECK(g.wave() == 1);
    CHECK(g.enemies().empty());
    for (int i = 0; i < 121; ++i) g.step(Input{});
    CHECK(g.phase() == Phase::Playing);
    CHECK(g.enemies_left() == 4);
    for (const auto &e : g.enemies()) CHECK(torus_distance(e.pos, g.ship().pos, 1440, 900) > 250);
}

TEST(clearing_a_wave_starts_the_next)
{
    Game g(1440, 900, 4);
    for (int i = 0; i < 121; ++i) g.step(Input{});
    while (g.enemies_left() > 0) {
        for (size_t i = 0; i < g.enemies().size(); ++i) {
            if (g.enemies()[i].alive) {
                g.destroy_enemy(i);
                break;
            }
        }
    }
    const long before = g.score();
    g.step(Input{});
    CHECK(g.wave() == 1);
    CHECK(g.phase() == Phase::Rest);  // a quiet beat first, then the next wave
    CHECK(g.score() == before + 100);  // wave bonus 100 x wave (no shots fired, no accuracy bonus)
    for (int i = 0; i < int(kRestTime * 60) + 3; ++i) g.step(Input{});
    CHECK(g.wave() == 2);
    CHECK(g.phase() == Phase::WaveIntro);
    for (int i = 0; i < 121; ++i) g.step(Input{});
    CHECK(g.enemies_left() == wave_plan(2).total());
}

TEST(later_waves_move_faster)
{
    auto mean_speed = [](int wave) {
        Game g(1440, 900, 77);
        g.start_wave(wave);
        for (int i = 0; i < 121; ++i) g.step(Input{});
        double s = 0;
        int n = 0;
        for (const auto &e : g.enemies()) {
            if (e.kind == Kind::Cube) {
                s += length(e.vel);
                ++n;
            }
        }
        return n ? s / n : 0.0;
    };
    CHECK(mean_speed(12) > mean_speed(1) * 1.3);
}

TEST(autopilot_survives_and_scores)
{
    // The attract demo pilot should make progress; it also exercises a long
    // deterministic run through several waves with every enemy type.
    Game g(1600, 900, 1234);
    double t = 0;
    for (int i = 0; i < 60 * 120 && g.phase() != Phase::GameOver; ++i) {
        g.step(autopilot(g, t));
        t += kStep;
    }
    CHECK(g.score() > 1000);
    CHECK(g.wave() >= 2);
}

TEST(deterministic_with_seed)
{
    Game a(1440, 900, 99), b(1440, 900, 99);
    double t = 0;
    for (int i = 0; i < 2000; ++i) {
        a.step(autopilot(a, t));
        b.step(autopilot(b, t));
        t += kStep;
    }
    CHECK(a.score() == b.score());
    CHECK(a.enemies().size() == b.enemies().size());
}

TEST(resize_keeps_things_inside)
{
    Game g(1440, 900, 5);
    for (int i = 0; i < 200; ++i) g.step(Input{});
    g.resize(1600, 900);
    for (const auto &e : g.enemies()) CHECK(e.pos.x >= 0 && e.pos.x < 1600);
    CHECK(g.world_w() == 1600);
}

TEST(early_waves_and_pre_boss_waves_add_pressure)
{
    CHECK(wave_plan(3).prisms == 2 && wave_plan(4).prisms == 2);  // P1: a second Prism in waves 3-4
    CHECK(wave_plan(3).prism_fire < wave_plan(2).prism_fire);
    CHECK(wave_plan(9).prism_fire < wave_plan(8).prism_fire * 0.85);    // the wave before boss 2 fires sooner
    CHECK(wave_plan(14).prism_fire < wave_plan(13).prism_fire * 0.85);  // before boss 3
    CHECK(wave_plan(19).prism_fire < wave_plan(18).prism_fire);
}

TEST(late_sectors_vary_their_mix_by_theme)
{
    // Two waves in the same slot of different late sectors differ in mix.
    int differing = 0;
    for (int s = 3; s < 8; ++s) {
        const WavePlan a = wave_plan(s * 5 - 3), b = wave_plan((s + 1) * 5 - 3);
        if (a.cubes != b.cubes || a.frames != b.frames || a.spikers != b.spikers || a.hexes != b.hexes || a.gyros != b.gyros ||
            a.prisms != b.prisms)
            ++differing;
    }
    CHECK(differing >= 4);
    // Totals stay the same as the unshaped plan (trades only).
    for (int w = 11; w <= 40; ++w) if (!boss_wave(w)) CHECK(wave_plan(w).total() >= wave_plan(10).total());
    CHECK(intro_time(1) < kIntroTime && intro_time(3) < kIntroTime && intro_time(4) == kIntroTime);
    CHECK(enemy_shot_speed(5) == enemy_shot_speed(4) + 6.0 || enemy_shot_speed(5) == 312.0);
    CHECK(enemy_shot_speed(8) > 330.0);
}

TEST_MAIN()
