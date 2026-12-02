// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Screens and menus: title, play, pause, game over, initials entry, the
// high-score table and the controls page. No SDL here; main.cpp turns
// keyboard and gamepad input into a Pad, and draw.cpp paints the state.

#pragma once

#include "crt.hpp"
#include "game.hpp"
#include "highscores.hpp"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace space {

enum class Screen { Title, Play, Pause, GameOver, Entry, Scores, Controls, Demo, Options, Story, Ending };

// One logic step of input. Menu fields are presses (edges); game is held state.
struct Pad {
    bool up = false, down = false, left = false, right = false;
    bool confirm = false, back = false, pause = false;
    bool any = false;  // any key or button press (leaves the attract demo)
    char typed = 0;    // letter or digit typed on a keyboard
    Input game;
};

// Title menu items, and the OPTIONS screen's items (Display .. Back).
// The vector story: the intro (before the first game, and in the attract
// loop) and the ending (after a won run, or one that downed a mothership).
// Each panel is one staged scene with a typed caption.
struct StoryPanel {
    const char *caption;  // tokens %N (sector reached), %FALL, %STATS, %CLOSE are filled in by the renderer
    double dur;           // seconds
};
const std::vector<StoryPanel> &story_panels(bool ending);
double story_length(bool ending);
// Panel index at time t (seconds into the story), and the time into that panel.
int story_panel_at(bool ending, double t, double *local = nullptr);

enum class TitleItem { Play, Scores, Controls, Display, Effects, Sound, Beam, Quit, Options, Music, Sfx, Back };

class App {
public:
    // data_dir: where scores and settings live ("" keeps everything in memory).
    App(std::string data_dir, double aspect, bool show_quit = true);

    void tick(const Pad &pad);
    void set_aspect(double aspect);
    void focus_lost();
    void toggle_sound();
    void set_display(DisplayMode mode);
    void cycle_display(int dir = 1);
    void set_motion_fx(bool on);
    void toggle_motion_fx();
    void toggle_beam();

    Screen screen() const { return screen_; }
    double screen_time() const { return screen_t_; }
    const Game *game() const { return game_.get(); }
    Game *game_mut() { return game_.get(); }
    const Game *demo() const { return demo_.get(); }
    // High scores of the selected mode (each mode keeps its own table).
    const HighScores &scores() const { return scores_[size_t(mode_)]; }
    HighScores &scores_mut() { return scores_[size_t(mode_)]; }
    const HighScores &scores_for(GameMode m) const { return scores_[size_t(m)]; }
    GameMode mode() const { return mode_; }
    void set_mode(GameMode m);
    // The story intro plays before the first game of a session (fire skips it).
    bool story_seen() const { return story_seen_; }
    bool story_from_attract() const { return story_attract_; }
    const std::vector<TitleItem> &title_items() const { return items_; }
    int menu_index() const { return menu_; }
    const std::vector<TitleItem> &option_items() const { return options_; }
    int option_index() const { return option_; }
    // Music and effects volume, 0..10 each. Both play only with SOUND on.
    int music_volume() const { return music_vol_; }
    int sfx_volume() const { return sfx_vol_; }
    void set_music_volume(int v);
    void set_sfx_volume(int v);
    // The label for an item with the current settings.
    std::string label(TitleItem it) const;
    int pause_index() const { return pause_menu_; }
    bool sound_on() const { return sound_; }
    DisplayMode display() const { return display_; }
    // Screen shake, flicker and beam jitter (off for accessibility).
    bool motion_fx() const { return fx_; }
    // XY beam look (dwell-modulated lines); off draws plain even strokes.
    bool beam() const { return beam_; }
    bool quit_requested() const { return quit_; }
    const std::string &initials() const { return initials_; }
    int entry_pos() const { return entry_pos_; }
    int last_rank() const { return last_rank_; }
    double world_w() const { return world_w_; }
    double extra_life_flash() const { return extra_flash_; }
    // Game events from the last tick (for the beeps).
    const std::vector<Event> &events() const { return events_; }

    void start_game();
    static double world_width_for(double aspect);
    static const char *item_label(TitleItem it, bool sound_on, DisplayMode display, bool motion_fx = true, bool beam = true);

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
    std::array<HighScores, kModeCount> scores_;
    GameMode mode_ = GameMode::Endless;
    bool story_seen_ = false, story_attract_ = false, attract_story_next_ = false;
    std::string score_path(GameMode m) const;
    void finish_entry();
    std::vector<TitleItem> items_;
    int menu_ = 0;
    std::vector<TitleItem> options_;
    int option_ = 0;
    int music_vol_ = 6, sfx_vol_ = 8;
    void adjust_option(TitleItem it, int dir);
    int pause_menu_ = 0;
    bool sound_ = false;
    DisplayMode display_ = DisplayMode::Vector;
    bool fx_ = true;
    bool beam_ = true;
    bool quit_ = false;
    std::string initials_ = "AAA";
    int entry_pos_ = 0;
    int last_rank_ = -1;
    double extra_flash_ = 0.0;
    uint64_t seed_ = 1982;
    std::vector<Event> events_;
};

}  // namespace space
