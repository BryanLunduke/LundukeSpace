// SPDX-License-Identifier: GPL-3.0-or-later
// Screens: title, play, pause, game over, initials, high scores, attract.
#include "app.hpp"
#include "check.hpp"

#include <filesystem>

using namespace space;

static Pad press_confirm()
{
    Pad p;
    p.confirm = true;
    return p;
}

TEST(title_menu_wraps_and_starts)
{
    App app("", 1.6);
    CHECK(app.screen() == Screen::Title);
    CHECK(app.title_items()[size_t(app.menu_index())] == TitleItem::Play);
    Pad up;
    up.up = true;
    app.tick(up);
    CHECK(app.menu_index() == int(app.title_items().size()) - 1);
    CHECK(app.title_items()[size_t(app.menu_index())] == TitleItem::Quit);
    Pad down;
    down.down = true;
    app.tick(down);
    CHECK(app.title_items()[size_t(app.menu_index())] == TitleItem::Play);
    app.tick(press_confirm());
    // The first game of a session opens with the story; fire skips it.
    CHECK(app.screen() == Screen::Story);
    app.tick(press_confirm());
    CHECK(app.screen() == Screen::Play);
    CHECK(app.game() != nullptr);
    CHECK(app.story_seen());
}

TEST(sound_starts_on_and_toggles)
{
    App app("", 1.6);
    CHECK(app.sound_on());  // on for new prefs files
    Pad down;
    down.down = true;
    for (int i = 0; i < 3; ++i) app.tick(down);
    app.tick(press_confirm());  // OPTIONS
    CHECK(app.screen() == Screen::Options);
    for (int i = 0; i < 3; ++i) app.tick(down);
    CHECK(app.option_items()[size_t(app.option_index())] == TitleItem::Sound);
    app.tick(press_confirm());
    CHECK(!app.sound_on());
    Pad left;
    left.left = true;
    app.tick(left);
    CHECK(app.sound_on());
}

TEST(pause_resume_restart_quit)
{
    App app("", 1.6);
    app.start_game();
    for (int i = 0; i < 30; ++i) app.tick(Pad{});
    Pad pause;
    pause.pause = true;
    app.tick(pause);
    CHECK(app.screen() == Screen::Pause);
    const double t = app.game()->play_time();
    for (int i = 0; i < 30; ++i) app.tick(Pad{});
    CHECK(app.game()->play_time() == t);  // frozen while paused
    app.tick(pause);
    CHECK(app.screen() == Screen::Play);
    app.focus_lost();
    CHECK(app.screen() == Screen::Pause);
    Pad down;
    down.down = true;
    for (int i = 0; i < 3; ++i) app.tick(down);  // RESUME, RESTART, OPTIONS, QUIT TO TITLE
    app.tick(press_confirm());
    CHECK(app.screen() == Screen::Title);
    CHECK(app.game() == nullptr);
}

TEST(game_over_to_initials_to_table)
{
    App app("", 1.6);  // in-memory: an empty table
    app.start_game();
    Game *g = app.game_mut();
    for (int i = 0; i < 130; ++i) app.tick(Pad{});
    g->add_score(4321);
    for (int life = 0; life < kStartLives; ++life) {
        int guard = 0;
        while (g->phase() != Phase::Playing && guard++ < 1000) app.tick(Pad{});
        g->set_invulnerable(0);
        g->lose_ship();
    }
    int guard = 0;
    while (app.screen() == Screen::Play && guard++ < 1000) app.tick(Pad{});
    CHECK(app.screen() == Screen::GameOver);
    for (int i = 0; i < 200; ++i) app.tick(Pad{});
    CHECK(app.screen() == Screen::Entry);
    for (int i = 0; i < 60; ++i) app.tick(Pad{});  // entry ignores confirm for its first second
    Pad up;
    up.up = true;
    app.tick(up);  // A -> B
    app.tick(press_confirm());
    Pad typed;
    typed.typed = 'z';
    app.tick(typed);
    app.tick(press_confirm());
    CHECK(app.initials() == "BZA");
    CHECK(app.screen() == Screen::Scores);
    CHECK(app.last_rank() == 0);
    CHECK(app.scores().entries()[0].score == 4321 + 0 || app.scores().entries()[0].score >= 4321);
    app.tick(press_confirm());
    CHECK(app.screen() == Screen::Title);
}

TEST(low_score_skips_entry)
{
    App app("", 1.6);
    app.scores_mut() = HighScores::defaults();
    app.start_game();
    Game *g = app.game_mut();
    for (int life = 0; life < kStartLives; ++life) {
        int guard = 0;
        while (g->phase() != Phase::Playing && g->phase() != Phase::WaveIntro && guard++ < 1000) app.tick(Pad{});
        g->set_invulnerable(0);
        g->lose_ship();
        guard = 0;
        while (g->phase() == Phase::Dying && guard++ < 1000) app.tick(Pad{});
    }
    for (int i = 0; i < 400; ++i) app.tick(Pad{});
    CHECK(app.screen() == Screen::Scores);
    CHECK(app.last_rank() == -1);
}

TEST(attract_cycle)
{
    App app("", 1.6);
    for (int i = 0; i < 60 * 21; ++i) app.tick(Pad{});
    CHECK(app.screen() == Screen::Scores);
    for (int i = 0; i < 60 * 9; ++i) app.tick(Pad{});
    CHECK(app.screen() == Screen::Demo);
    CHECK(app.demo() != nullptr);
    for (int i = 0; i < 120; ++i) app.tick(Pad{});
    Pad any;
    any.any = true;
    app.tick(any);
    CHECK(app.screen() == Screen::Title);
}

TEST(scores_and_settings_persist)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-app";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        App app(dir.string(), 1.6);
        CHECK(app.scores().entries().size() == HighScores::kSize);  // defaults on first run
        app.toggle_sound();  // on -> off, and off is remembered
        app.set_display(DisplayMode::CrtColor);
        app.scores_mut().insert({"PER", 77777, 4});
        app.scores_mut().save((dir / "highscores.txt").string());
    }
    {
        App app(dir.string(), 1.6);
        CHECK(!app.sound_on());
        CHECK(app.display() == DisplayMode::CrtColor);
        CHECK(app.scores().best() == 77777);
    }
    fs::remove_all(dir);
}

TEST(world_width_follows_aspect)
{
    CHECK_NEAR(App::world_width_for(16.0 / 9.0), 1600, 1e-6);
    CHECK_NEAR(App::world_width_for(1.6), 1440, 1e-6);
    CHECK_NEAR(App::world_width_for(4.0), 900 * 2.4, 1e-6);
    App app("", 1.6);
    app.start_game();
    app.set_aspect(16.0 / 9.0);
    CHECK_NEAR(app.game()->world_w(), 1600, 1e-6);
}

TEST_MAIN()
