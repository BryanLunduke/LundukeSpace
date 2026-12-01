// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Screens and menus: title, play, pause, game over, initials entry, the
// high-score table and the controls page. No SDL here; main.cpp turns
// keyboard and gamepad input into a Pad, and draw.cpp paints the state.

#pragma once

#include "game.hpp"
#include "highscores.hpp"

#include <memory>
#include <string>
#include <vector>

namespace space {

enum class Screen { Title, Play, Pause, GameOver, Entry, Scores, Controls, Demo };

// One logic step of input. Menu fields are presses (edges); game is held state.
struct Pad {
    bool up = false, down = false, left = false, right = false;
    bool confirm = false, back = false, pause = false;
    bool any = false;  // any key or button press (leaves the attract demo)
    char typed = 0;    // letter or digit typed on a keyboard
    Input game;
};

enum class TitleItem { Solo, Linked, Scores, Controls, Sound, Quit };

class App {
public:
    // data_dir: where scores and settings live ("" keeps everything in memory).
    App(std::string data_dir, double aspect, bool show_quit = true);

    void tick(const Pad &pad);
    void set_aspect(double aspect);
    void focus_lost();
    void toggle_sound();

    Screen screen() const { return screen_; }
    double screen_time() const { return screen_t_; }
    const Game *game() const { return game_.get(); }
    Game *game_mut() { return game_.get(); }
    const Game *demo() const { return demo_.get(); }
    const HighScores &scores() const { return scores_; }
    HighScores &scores_mut() { return scores_; }
    const std::vector<TitleItem> &title_items() const { return items_; }
    int menu_index() const { return menu_; }
    int pause_index() const { return pause_menu_; }
    bool sound_on() const { return sound_; }
    bool quit_requested() const { return quit_; }
    const std::string &initials() const { return initials_; }
    int entry_pos() const { return entry_pos_; }
    int last_rank() const { return last_rank_; }
    Mode last_mode() const { return mode_; }
    double world_w() const { return world_w_; }
    double extra_life_flash() const { return extra_flash_; }
    // Game events from the last tick (for the beeps).
    const std::vector<Event> &events() const { return events_; }

    void start_game(Mode mode);
    static double world_width_for(double aspect);
    static const char *item_label(TitleItem it, bool sound_on);

private:
    void go(Screen s);
    void finish_game();
    void save_settings() const;
    void load_settings();

    std::string dir_;
    double world_w_;
    Screen screen_ = Screen::Title;
    double screen_t_ = 0.0;
    double idle_ = 0.0;
    std::unique_ptr<Game> game_;
    std::unique_ptr<Game> demo_;
    double demo_t_ = 0.0;
    HighScores scores_;
    std::vector<TitleItem> items_;
    int menu_ = 0;
    int pause_menu_ = 0;
    bool sound_ = false;
    bool quit_ = false;
    Mode mode_ = Mode::Solo;
    std::string initials_ = "AAA";
    int entry_pos_ = 0;
    int last_rank_ = -1;
    double extra_flash_ = 0.0;
    uint64_t seed_ = 1982;
    std::vector<Event> events_;
};

}  // namespace space
