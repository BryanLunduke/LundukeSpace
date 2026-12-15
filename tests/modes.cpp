// SPDX-License-Identifier: GPL-3.0-or-later
// Stage E: score attack, gauntlet and boss rush with their own tables, the
// story intro and ending, the mission-computer HUD and the cockpit
// initials entry.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"

#include <cairo.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

using namespace space;

static Pad press(bool Pad::*field)
{
    Pad p;
    p.*field = true;
    return p;
}

// Clear the current wave instantly and run to the next phase change.
static void clear_now(Game &g)
{
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.set_invulnerable(5);
    g.step(Input{});
}

static void run_until(Game &g, Phase p, int max_steps = 4000)
{
    for (int i = 0; i < max_steps && g.phase() != p; ++i) g.step(Input{});
}

TEST(mode_tables)
{
    std::set<std::string> ids;
    for (int i = 0; i < kModeCount; ++i) {
        const GameMode m = GameMode(i);
        ids.insert(mode_id(m));
        CHECK(parse_mode(mode_id(m)) == m);
        CHECK(std::string(mode_name(m)).size() > 3);
        CHECK(std::string(mode_blurb(m)).size() > 10);
        CHECK(cycle_mode(cycle_mode(m, 1), -1) == m);
    }
    CHECK(ids.size() == size_t(kModeCount));
    CHECK(parse_mode("nonsense") == GameMode::Endless);
    CHECK(cycle_mode(GameMode::BossRush, 1) == GameMode::Endless);
    CHECK(mode_first_wave(GameMode::BossRush) == 5 && mode_first_wave(GameMode::Gauntlet) == 1);
    CHECK(mode_next_wave(GameMode::BossRush, 5) == 10 && mode_next_wave(GameMode::Endless, 5) == 6);
    CHECK(mode_final_wave(GameMode::Gauntlet, 10) && !mode_final_wave(GameMode::Gauntlet, 9));
    CHECK(mode_final_wave(GameMode::BossRush, 20) && !mode_final_wave(GameMode::BossRush, 15));
    for (int w = 1; w < 60; ++w) CHECK(!mode_final_wave(GameMode::Endless, w) && !mode_final_wave(GameMode::ScoreAttack, w));
}

TEST(score_attack_runs_on_the_clock)
{
    Game g(1440, 900, 21);
    g.begin(GameMode::ScoreAttack);
    CHECK(g.mode() == GameMode::ScoreAttack);
    CHECK(g.attack_left() == kAttackTime);
    for (int i = 0; i < 600; ++i) {
        g.set_invulnerable(5);
        g.step(Input{});
    }
    // The WAVE 1 intro is between waves: the clock only starts with the play.
    CHECK(std::abs(g.attack_left() - (kAttackTime - (10.0 - kEarlyIntroTime))) < 0.05);
    // Clearing a wave adds time, and the clock stops in the rest beat.
    const double before = g.attack_left();
    clear_now(g);
    CHECK(g.phase() == Phase::Rest);
    CHECK(g.tally().time_bonus == kAttackWaveTime);
    const double banked = g.attack_left();
    CHECK(banked > before + kAttackWaveTime - 0.1);
    for (int i = 0; i < 30; ++i) g.step(Input{});
    CHECK(g.attack_left() == banked);
    // Run out the clock: game over, time up.
    Game h(1440, 900, 22);
    h.begin(GameMode::ScoreAttack);
    bool event = false;
    for (int i = 0; i < int((kAttackTime + 30) * 60) && h.phase() != Phase::GameOver; ++i) {
        h.set_invulnerable(5);
        h.set_lives(3);
        h.step(Input{});
        for (Event e : h.events()) event |= e == Event::TimeUp;
    }
    CHECK(h.phase() == Phase::GameOver);
    CHECK(h.time_up() && event && !h.won());
}

TEST(gauntlet_ends_after_wave_ten)
{
    Game g(1440, 900, 23);
    g.begin(GameMode::Gauntlet);
    CHECK(g.wave() == 1);
    g.start_wave(10);
    clear_now(g);
    CHECK(g.won());
    run_until(g, Phase::GameOver);
    CHECK(g.phase() == Phase::GameOver);  // no tunnel after the last wave
    CHECK(g.won() && !g.time_up());
    // Wave 9 of the gauntlet does not end it.
    Game h(1440, 900, 24);
    h.begin(GameMode::Gauntlet);
    h.start_wave(9);
    clear_now(h);
    CHECK(!h.won());
    run_until(h, Phase::WaveIntro);
    CHECK(h.wave() == 10);
}

TEST(boss_rush_goes_boss_to_boss)
{
    Game g(1440, 900, 25);
    g.begin(GameMode::BossRush);
    CHECK(g.wave() == 5);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    CHECK(g.boss_active());
    clear_now(g);
    run_until(g, Phase::Tunnel);
    run_until(g, Phase::WaveIntro);
    CHECK(g.wave() == 10);
    g.start_wave(20);
    clear_now(g);
    CHECK(g.won());
}

TEST(bosses_down_counts_motherships)
{
    Game g(1440, 900, 26);
    g.start_wave(5);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    CHECK(g.bosses_down() == 0);
    for (size_t i = 0; i < g.enemies().size(); ++i)
        if (g.enemies()[i].kind == Kind::Core) g.destroy_enemy(i);
    CHECK(g.bosses_down() == 1);
}

TEST(each_mode_keeps_its_own_table_and_the_mode_is_saved)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-modes";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        App app(dir.string(), 1.6);
        CHECK(app.mode() == GameMode::Endless);
        CHECK(app.label(TitleItem::Play) == "PLAY: ENDLESS");
        CHECK(!app.scores().entries().empty());           // endless keeps the defaults
        CHECK(app.scores_for(GameMode::Gauntlet).entries().empty());  // the short courses start empty
        app.tick(press(&Pad::right));
        CHECK(app.mode() == GameMode::ScoreAttack);
        CHECK(app.label(TitleItem::Play) == "PLAY: SCORE ATTACK");
        app.tick(press(&Pad::right));
        CHECK(app.mode() == GameMode::Gauntlet);
        // Play a gauntlet that ends straight away with a score: it goes in the gauntlet table.
        app.start_game();
        CHECK(app.game()->mode() == GameMode::Gauntlet);
        app.game_mut()->add_score(777);
        app.game_mut()->set_lives(1);
        app.game_mut()->lose_ship();
        for (int i = 0; i < 60 * 10 && app.screen() != Screen::Entry; ++i) app.tick(Pad{});
        CHECK(app.screen() == Screen::Entry);
        for (int i = 0; i < 60; ++i) app.tick(Pad{});  // entry ignores confirm for its first second
        for (int i = 0; i < 3; ++i) app.tick(press(&Pad::confirm));
        CHECK(app.screen() == Screen::Scores);
        CHECK(app.scores().entries().size() == 1 && app.scores().entries()[0].score == 777);
        CHECK(app.scores_for(GameMode::Endless).entries()[0].score != 777);
    }
    CHECK(fs::exists(dir / "highscores-gauntlet.txt"));
    {
        App app(dir.string(), 1.6);
        CHECK(app.mode() == GameMode::Gauntlet);
        CHECK(app.scores().entries().size() == 1 && app.scores().entries()[0].score == 777);
    }
    fs::remove_all(dir);
}

TEST(story_panels_and_timing)
{
    CHECK(story_panels(false).size() >= 5);
    CHECK(story_length(false) >= 25.0 && story_length(false) <= 40.0);
    CHECK(story_length(true) >= 12.0);
    double local = -1;
    CHECK(story_panel_at(false, 0.0, &local) == 0 && local == 0.0);
    const double first = story_panels(false)[0].dur;
    CHECK(story_panel_at(false, first + 0.1, &local) == 1 && std::abs(local - 0.1) < 1e-9);
    CHECK(story_panel_at(false, 999.0) == int(story_panels(false).size()) - 1);
    for (const auto &p : story_panels(false)) CHECK(std::string(p.caption).size() > 4 && p.dur > 2.0);
}

TEST(intro_plays_once_skips_and_runs_out)
{
    App app("", 1.6);
    app.tick(press(&Pad::confirm));
    CHECK(app.screen() == Screen::Story);
    app.tick(press(&Pad::back));
    CHECK(app.screen() == Screen::Play);
    app.tick(press(&Pad::pause));
    // Quit to the title, play again: no story the second time.
    for (int i = 0; i < 3; ++i) app.tick(press(&Pad::down));  // QUIT TO TITLE
    app.tick(press(&Pad::confirm));
    CHECK(app.screen() == Screen::Title);
    app.tick(press(&Pad::confirm));
    CHECK(app.screen() == Screen::Play);
    // Left alone, the story ends by itself and the game starts.
    App b("", 1.6);
    b.tick(press(&Pad::confirm));
    for (int i = 0; i < int(story_length(false) * 60) + 5; ++i) b.tick(Pad{});
    CHECK(b.screen() == Screen::Play);
}

TEST(attract_loop_includes_the_story)
{
    App app("", 1.6);
    bool story = false, scores = false;
    for (int i = 0; i < 60 * 200 && !(story && scores); ++i) {
        app.tick(Pad{});
        story |= app.screen() == Screen::Story;
        scores |= app.screen() == Screen::Scores;
        if (app.screen() == Screen::Story) CHECK(app.story_from_attract());
    }
    CHECK(story && scores);
}

TEST(a_won_run_or_a_downed_mothership_gets_the_ending)
{
    App app("", 1.6);
    app.set_mode(GameMode::Gauntlet);
    app.start_game();
    Game *g = app.game_mut();
    g->start_wave(10);
    clear_now(*g);
    for (int i = 0; i < 60 * 12 && app.screen() != Screen::Ending; ++i) app.tick(Pad{});
    CHECK(app.screen() == Screen::Ending);
    app.tick(press(&Pad::confirm));  // too early to skip
    CHECK(app.screen() == Screen::Ending);
    for (int i = 0; i < 40; ++i) app.tick(Pad{});
    app.tick(press(&Pad::confirm));
    CHECK(app.screen() == Screen::Entry || app.screen() == Screen::Scores);
    // A plain early death: straight to the scores, no ending.
    App b("", 1.6);
    b.start_game();
    b.game_mut()->set_lives(1);
    b.game_mut()->lose_ship();
    bool ending = false;
    for (int i = 0; i < 60 * 10; ++i) {
        b.tick(Pad{});
        ending |= b.screen() == Screen::Ending;
    }
    CHECK(!ending);
}

static double lit(cairo_surface_t *s, int x0, int y0, int x1, int y1)
{
    const int st = cairo_image_surface_get_stride(s);
    const unsigned char *d = cairo_image_surface_get_data(s);
    double n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) n += (d[y * st + x * 4] + d[y * st + x * 4 + 1] + d[y * st + x * 4 + 2]) > 90;
    return n;
}

static cairo_surface_t *paint(const App &app, int w, int h, DisplayMode mode = DisplayMode::Vector)
{
    (void)mode;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    o.time = 3.0;
    draw_app(cr, w, h, app, o);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

TEST(mission_hud_draws_at_the_bottom_in_every_display)
{
    for (int m = 0; m < 3; ++m) {
        App app("", 1280.0 / 800.0);
        app.set_display(DisplayMode(m));
        app.set_mode(GameMode::ScoreAttack);
        app.start_game();
        for (int i = 0; i < 200; ++i) app.tick(Pad{});
        CHECK(app.screen() == Screen::Play);
        cairo_surface_t *s = paint(app, 1280, 800);
        // The strip sits in the bottom 60 px, centred.
        CHECK(lit(s, 340, 742, 940, 800) > 400);
        cairo_surface_destroy(s);
    }
}

TEST(story_ending_and_entry_screens_draw)
{
    App app("", 1.6);
    app.tick(press(&Pad::confirm));
    for (int i = 0; i < 60 * 3; ++i) app.tick(Pad{});
    cairo_surface_t *s = paint(app, 1280, 800);
    CHECK(lit(s, 0, 100, 1280, 690) > 1500);  // the dock scene
    CHECK(lit(s, 0, 720, 1280, 800) > 300);   // the caption
    cairo_surface_destroy(s);
    App e("", 1.6);
    e.start_game();
    e.game_mut()->add_score(5000);
    e.game_mut()->set_lives(1);
    e.game_mut()->lose_ship();
    for (int i = 0; i < 60 * 10 && e.screen() != Screen::Entry; ++i) e.tick(Pad{});
    CHECK(e.screen() == Screen::Entry);
    for (int i = 0; i < 30; ++i) e.tick(Pad{});
    cairo_surface_t *t = paint(e, 1280, 800);
    CHECK(lit(t, 400, 560, 880, 760) > 2000);  // the console letters
    CHECK(lit(t, 540, 230, 740, 430) > 300);   // the parked Kestrel
    cairo_surface_destroy(t);
}

// Dec 14 test pass, group 4 (B2, B3, B5).
TEST(score_attack_lost_ship_costs_time)
{
    Game g(1440, 900, 31);
    g.begin(GameMode::ScoreAttack);
    for (int i = 0; i < 60 && g.phase() != Phase::Playing; ++i) g.step(Input{});
    g.set_lives(3);
    const double before = g.attack_left();
    g.lose_ship();
    CHECK(std::abs((before - g.attack_left()) - kAttackDeathPenalty) < 0.1);
    Game e(1440, 900, 31);
    e.begin(GameMode::Endless);
    for (int i = 0; i < 60 && e.phase() != Phase::Playing; ++i) e.step(Input{});
    e.set_lives(3);
    e.lose_ship();
    CHECK(e.lives() == 2);
}

TEST(challenge_modes_start_with_fewer_ships_and_press_harder)
{
    Game a(1440, 900, 31);
    a.begin(GameMode::Gauntlet);
    CHECK(a.lives() == kGauntletLives);
    CHECK(kGauntletLives < kStartLives);
    CHECK(a.mode_fire_scale() < 1.0 && a.mode_shot_scale() > 1.0);
    Game b(1440, 900, 31);
    b.begin(GameMode::BossRush);
    CHECK(b.lives() == kBossRushLives);
    CHECK(kBossRushLives < 5);
    CHECK(b.mode_fire_scale() < 1.0 && b.mode_shot_scale() > 1.0);
    b.set_lives(2);
    b.add_score(kExtraLifeFirst[2] + 1);
    CHECK(b.lives() == 2);  // no score ships in Boss Rush either
    for (GameMode m : {GameMode::Endless, GameMode::ScoreAttack}) {
        Game g(1440, 900, 31);
        g.begin(m);
        CHECK(g.mode_fire_scale() == 1.0 && g.mode_shot_scale() == 1.0);
        CHECK(g.lives() == kStartLives);
    }
}

TEST(score_attack_weights_combos_and_accuracy)
{
    // Accuracy scaling on the clear bonuses: a 50% wave earns half of the scaled bonus.
    Game a(1440, 900, 41);
    a.begin(GameMode::ScoreAttack);
    a.set_phase(Phase::Playing);
    a.clear_enemies();
    a.set_wave_tally(20, 10);
    a.step(Input{});
    const ClearTally ta = a.tally();
    CHECK(ta.accuracy_bonus == accuracy_bonus(20, 10) + (ta.wave_bonus + ta.sector_bonus) * 50 / 100 * kAttackAccuracyWeight);
    Game e(1440, 900, 41);
    e.begin(GameMode::Endless);
    e.set_phase(Phase::Playing);
    e.clear_enemies();
    e.set_wave_tally(20, 10);
    e.step(Input{});
    CHECK(e.tally().accuracy_bonus == accuracy_bonus(20, 10));
    CHECK(kAttackComboMult == 2);
}

TEST_MAIN()
