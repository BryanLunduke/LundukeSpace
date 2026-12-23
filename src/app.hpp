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
#include "sfx.hpp"
#include "highscores.hpp"
#include "input.hpp"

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

enum class TitleItem { Play, Scores, Controls, Display, Effects, Sound, Beam, Quit, Options, Music, Sfx, Back, Fullscreen, Threat, Steering };

// The hold after RESUME before play goes on, seconds.
inline constexpr double kResumeGrace = 0.6;

// Pause menu rows.
enum class PauseItem { Resume, Restart, Options, Quit };
inline constexpr int kPauseItems = 4;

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
    void toggle_threat_hud();
    void toggle_steering();

    Screen screen() const { return screen_; }
    double screen_time() const { return screen_t_; }
    const Game *game() const { return game_.get(); }
    Game *game_mut() { return game_.get(); }
    const Game *demo() const { return demo_.get(); }
    // Draw-only hit-stop: the frozen pose from the hit, while the live game keeps stepping.
    bool hit_stop() const { return hit_freeze_ != nullptr; }
    const Game *view_game() const { return hit_freeze_ ? hit_freeze_.get() : game_.get(); }
    // High scores of the selected mode (each mode keeps its own table).
    const HighScores &scores() const { return scores_[size_t(mode_)]; }
    HighScores &scores_mut() { return scores_[size_t(mode_)]; }
    const HighScores &scores_for(GameMode m) const { return scores_[size_t(m)]; }
    GameMode mode() const { return mode_; }
    void set_mode(GameMode m);
    // The story intro plays before the first game of a session (fire skips it);
    // it is not saved, so every launch shows it once.
    bool story_seen() const { return story_seen_; }
    bool story_from_attract() const { return story_attract_; }
    const std::vector<TitleItem> &title_items() const { return items_; }
    int menu_index() const { return menu_; }
    const std::vector<TitleItem> &option_items() const { return options_; }
    int option_index() const { return option_; }
    // Music and effects volume, 0..10 each. Both play only with SOUND on.
    // New settings start with music at 0 (off) and effects at 8.
    int music_volume() const { return music_vol_; }
    int sfx_volume() const { return sfx_vol_; }
    void set_music_volume(int v);
    void set_sfx_volume(int v);
    // The label for an item with the current settings.
    std::string label(TitleItem it) const;
    int pause_index() const { return pause_menu_; }
    // OPTIONS opened from the pause menu (BACK returns there, the run stays paused).
    bool options_from_pause() const { return options_return_ == Screen::Pause; }
    // Fullscreen: main.cpp reports the window state and takes the OPTIONS request.
    bool fullscreen() const { return fullscreen_; }
    // The pad whose names the prompts use (the last one pressed).
    PadKind pad_kind() const { return pad_kind_; }
    void set_pad_kind(PadKind k) { pad_kind_ = k; }
    // main.cpp reports the window's state every frame; a change the player
    // makes is saved and comes back next launch (fullscreen_pref()).
    void set_fullscreen_state(bool on);
    // The saved choice, if there is one (else the platform default is used).
    bool has_fullscreen_pref() const { return has_fullscreen_pref_; }
    bool fullscreen_pref() const { return fullscreen_pref_; }
    // Seconds left of the hold after RESUME (the field is frozen; "READY" shows).
    double resume_hold() const { return resume_t_; }
    // The settings file's text (for tests).
    std::string settings_text() const;
    bool take_fullscreen_request()
    {
        const bool r = fullscreen_req_;
        fullscreen_req_ = false;
        return r;
    }
    // True once the button held when a screen opened has been let go (initials
    // entry, game over and the ending ignore a fire button held from play).
    bool input_armed() const { return armed_; }
    // The epilogue has played this session (a later run only gets it again
    // for a new best or a won course).
    bool ending_shown() const { return ending_shown_; }
    // True when the last tick stepped the running game (the renderer
    // interpolates only then).
    bool game_advanced() const { return game_advanced_; }
    bool sound_on() const { return sound_; }
    DisplayMode display() const { return display_; }
    // Screen shake, flicker and beam jitter (off for accessibility).
    bool motion_fx() const { return fx_; }
    // XY beam look (dwell-modulated lines); off draws plain even strokes.
    bool beam() const { return beam_; }
    // THREAT HUD: chevrons for incoming shots and brackets on the nose target (L3).
    bool threat_hud() const { return threat_; }
    // STEERING: POINT (the stick sets the heading) or ROTATE (the classic, default).
    bool steer_point() const { return steer_point_; }
    bool quit_requested() const { return quit_; }
    const std::string &initials() const { return initials_; }
    int entry_pos() const { return entry_pos_; }
    int last_rank() const { return last_rank_; }
    double world_w() const { return world_w_; }
    double extra_life_flash() const { return extra_flash_; }
    // Game events from the last tick (for the beeps).
    const std::vector<Event> &events() const { return events_; }
    // Menu cues raised by the last tick (move, select, back).
    const std::vector<MenuCue> &menu_cues() const { return menu_cues_; }

    void start_game();
    static double world_width_for(double aspect);
    static const char *item_label(TitleItem it, bool sound_on, DisplayMode display, bool motion_fx = true, bool beam = true);

private:
    void go(Screen s);
    void finish_game();
    bool save_settings() const;
    void resume();
    void load_settings();

    std::string dir_;
    double world_w_;
    Screen screen_ = Screen::Title;
    double screen_t_ = 0.0;
    double idle_ = 0.0;
    std::unique_ptr<Game> game_;
    std::unique_ptr<Game> demo_;
    std::unique_ptr<Game> hit_freeze_;
    double demo_t_ = 0.0;
    std::array<HighScores, kModeCount> scores_;
    GameMode mode_ = GameMode::Endless;
    bool story_seen_ = false, story_attract_ = false, attract_story_next_ = false;
    bool armed_ = true;
    bool ending_shown_ = false;
    bool game_advanced_ = false;
    bool fullscreen_ = false, fullscreen_req_ = false;
    bool fullscreen_pref_ = false, has_fullscreen_pref_ = false, fullscreen_known_ = false;
    double resume_t_ = 0.0;
    Screen options_return_ = Screen::Title;
    PadKind pad_kind_ = PadKind::Generic;
    enum class AfterEntry { Scores, Restart };
    AfterEntry after_entry_ = AfterEntry::Scores;
    void leave_run(bool restart);  // pause menu RESTART / QUIT TO TITLE
    std::string score_path(GameMode m) const;
    void finish_entry();
    std::vector<TitleItem> items_;
    int menu_ = 0;
    std::vector<TitleItem> options_;
    int option_ = 0;
    int music_vol_ = 0, sfx_vol_ = 8;  // music off for new prefs; a saved volume is kept
    void adjust_option(TitleItem it, int dir);
    int pause_menu_ = 0;
    bool sound_ = true;  // on for new prefs files; a saved choice is kept
    DisplayMode display_ = DisplayMode::Vector;
    bool fx_ = true;
    bool beam_ = true;
    bool threat_ = true;
    bool steer_point_ = false;
    bool quit_ = false;
    std::string initials_ = "AAA";
    int entry_pos_ = 0;
    int last_rank_ = -1;
    double extra_flash_ = 0.0;
    uint64_t seed_ = 1982;
    std::vector<Event> events_;
    std::vector<MenuCue> menu_cues_;
};

}  // namespace space
