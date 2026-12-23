// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "app.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace space {

namespace {
constexpr double kGameOverHold = 3.0;
constexpr double kEntryArm = 1.0;  // initials entry ignores confirm this long (a mashed fire button)
constexpr double kTitleIdle = 20.0;
constexpr double kScoresAttract = 8.0;
constexpr double kDemoTime = 25.0;
const char kLetters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
constexpr int kLetterCount = 36;

// A whole number 0..10 from a settings value; anything else keeps `fallback`.
int volume_value(const std::string &v, int fallback)
{
    errno = 0;
    char *end = nullptr;
    const long n = std::strtol(v.c_str(), &end, 10);
    if (errno != 0 || end == v.c_str() || *end != '\0') return fallback;
    return int(std::clamp(n, 0L, 10L));
}

bool truthy(const std::string &v) { return v != "0" && v != "off" && v != "false"; }

int letter_index(char c)
{
    for (int i = 0; i < kLetterCount; ++i) {
        if (kLetters[i] == c) return i;
    }
    return 0;
}
}  // namespace

const std::vector<StoryPanel> &story_panels(bool ending)
{
    static const std::vector<StoryPanel> intro = {
        {"DEEP SPACE DOCK SEVEN.  0400 HOURS.", 5.5},
        {"THE KESTREL CLEARS THE DOCK.", 4.5},
        {"ONE JUMP TO THE OUTER BELT.", 4.5},
        {"SOMETHING IS ALREADY OUT THERE.", 5.0},
        {"AND MOTHERSHIPS HOLD EVERY SECTOR.", 5.5},
        {"HOLD THE LINE, PILOT.", 5.0},
    };
    static const std::vector<StoryPanel> end = {
        {"%FALL", 4.5},
        {"YOU HELD THE LINE THROUGH SECTOR %N.", 5.0},
        {"%STATS", 4.5},
        {"%CLOSE", 5.0},
    };
    return ending ? end : intro;
}

double story_length(bool ending)
{
    double t = 0;
    for (const auto &p : story_panels(ending)) t += p.dur;
    return t;
}

int story_panel_at(bool ending, double t, double *local)
{
    const auto &ps = story_panels(ending);
    double start = 0;
    for (size_t i = 0; i < ps.size(); ++i) {
        if (t < start + ps[i].dur || i + 1 == ps.size()) {
            if (local) *local = std::max(0.0, t - start);
            return int(i);
        }
        start += ps[i].dur;
    }
    if (local) *local = 0;
    return 0;
}

double App::world_width_for(double aspect)
{
    aspect = std::clamp(aspect, 1.25, 2.4);
    return kWorldH * aspect;
}

const char *App::item_label(TitleItem it, bool sound_on, DisplayMode display, bool motion_fx, bool beam)
{
    switch (it) {
    case TitleItem::Play: return "PLAY";  // App::label adds the mode
    case TitleItem::Scores: return "HIGH SCORES";
    case TitleItem::Controls: return "CONTROLS";
    case TitleItem::Display:
        switch (display) {
        case DisplayMode::Vector: return "DISPLAY: VECTOR";
        case DisplayMode::CrtColor: return "DISPLAY: CRT COLOR TV";
        case DisplayMode::CrtBw: return "DISPLAY: CRT B&W TV";
        }
        return "DISPLAY: VECTOR";
    case TitleItem::Effects: return motion_fx ? "SHAKE/FLICKER: ON" : "SHAKE/FLICKER: OFF";
    case TitleItem::Sound: return sound_on ? "SOUND: ON" : "SOUND: OFF";
    case TitleItem::Beam: return beam ? "BEAM: XY" : "BEAM: FLAT";
    case TitleItem::Quit: return "QUIT";
    case TitleItem::Options: return "OPTIONS";
    case TitleItem::Music: return "MUSIC";
    case TitleItem::Sfx: return "EFFECTS VOLUME";
    case TitleItem::Back: return "BACK";
    case TitleItem::Fullscreen: return "FULLSCREEN";
    case TitleItem::Threat: return "THREAT HUD";
    case TitleItem::Steering: return "STEERING";
    }
    return "";
}

App::App(std::string data_dir, double aspect, bool show_quit) : dir_(std::move(data_dir)), world_w_(world_width_for(aspect))
{
    items_ = {TitleItem::Play, TitleItem::Scores, TitleItem::Controls, TitleItem::Options};
    options_ = {TitleItem::Display, TitleItem::Effects, TitleItem::Beam,   TitleItem::Sound,      TitleItem::Music,
                TitleItem::Sfx,     TitleItem::Threat,  TitleItem::Steering, TitleItem::Fullscreen, TitleItem::Back};
    if (show_quit) items_.push_back(TitleItem::Quit);
    // Endless starts with the default table; the short modes start empty.
    for (auto &t : scores_) t = HighScores();
    scores_[0] = HighScores::defaults();
    if (!dir_.empty()) {
        for (int m = 0; m < kModeCount; ++m) {
            HighScores loaded;
            if (loaded.load(score_path(GameMode(m)))) scores_[size_t(m)] = loaded;
        }
        load_settings();
    } else {
        scores_[0] = HighScores();
    }
}

void App::load_settings()
{
    std::ifstream f(std::filesystem::u8path(dir_ + "/settings.txt"));  // UTF-8 path, see HighScores::load
    std::string key, value;
    while (f >> key >> value) {
        if (key == "sound") sound_ = truthy(value);
        else if (key == "display") display_ = parse_display(value);
        else if (key == "fx") fx_ = truthy(value);
        else if (key == "beam") beam_ = truthy(value);
        else if (key == "threat") threat_ = truthy(value);
        else if (key == "steer") steer_point_ = value == "point";
        else if (key == "mode") mode_ = parse_mode(value);
        else if (key == "music") music_vol_ = volume_value(value, music_vol_);
        else if (key == "sfx") sfx_vol_ = volume_value(value, sfx_vol_);
        else if (key == "fullscreen") {
            fullscreen_pref_ = truthy(value);
            has_fullscreen_pref_ = true;
        }
    }
}

std::string App::settings_text() const
{
    std::ostringstream f;
    f << "sound " << (sound_ ? 1 : 0) << "\n";
    f << "display " << display_id(display_) << "\n";
    f << "fx " << (fx_ ? 1 : 0) << "\n";
    f << "beam " << (beam_ ? 1 : 0) << "\n";
    f << "threat " << (threat_ ? 1 : 0) << "\n";
    f << "steer " << (steer_point_ ? "point" : "rotate") << "\n";
    f << "mode " << mode_id(mode_) << "\n";
    f << "music " << music_vol_ << "\n";
    f << "sfx " << sfx_vol_ << "\n";
    if (has_fullscreen_pref_) f << "fullscreen " << (fullscreen_pref_ ? 1 : 0) << "\n";
    return f.str();
}

bool App::save_settings() const
{
    if (dir_.empty()) return true;
    // Written whole to a temp file, then renamed over the old one: a crash or a
    // full disk mid-write leaves the previous settings, never a cut-off file.
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path target = fs::u8path(dir_ + "/settings.txt"), tmp = fs::u8path(dir_ + "/settings.txt.tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << settings_text();
        if (!f.flush()) {
            f.close();
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

void App::set_fullscreen_state(bool on)
{
    // The window's real state is what is remembered for the next launch. The
    // first report is the state the window opened in, not a choice.
    const bool changed = fullscreen_known_ && on != fullscreen_;
    fullscreen_ = on;
    fullscreen_known_ = true;
    if (changed && (!has_fullscreen_pref_ || fullscreen_pref_ != on)) {
        fullscreen_pref_ = on;
        has_fullscreen_pref_ = true;
        save_settings();
    }
}

void App::set_aspect(double aspect)
{
    world_w_ = world_width_for(aspect);
    if (game_) game_->resize(world_w_, kWorldH);
    if (demo_) demo_->resize(world_w_, kWorldH);
}

void App::toggle_sound()
{
    sound_ = !sound_;
    save_settings();
}

void App::set_display(DisplayMode mode)
{
    display_ = mode;
    save_settings();
}

void App::set_motion_fx(bool on)
{
    fx_ = on;
    if (game_) game_->set_cinematic(fx_);
    save_settings();
}

void App::toggle_motion_fx()
{
    fx_ = !fx_;
    if (game_) game_->set_cinematic(fx_);
    save_settings();
}

void App::set_music_volume(int v)
{
    music_vol_ = std::clamp(v, 0, 10);
    save_settings();
}

void App::set_sfx_volume(int v)
{
    sfx_vol_ = std::clamp(v, 0, 10);
    save_settings();
}

std::string App::label(TitleItem it) const
{
    if (it == TitleItem::Play) return std::string("PLAY: ") + mode_name(mode_);
    if (it == TitleItem::Music || it == TitleItem::Sfx) {
        const int v = it == TitleItem::Music ? music_vol_ : sfx_vol_;
        return std::string(it == TitleItem::Music ? "MUSIC: " : "EFFECTS: ") + (v == 0 ? std::string("OFF") : std::to_string(v));
    }
    if (it == TitleItem::Fullscreen) return fullscreen_ ? "FULLSCREEN: ON" : "FULLSCREEN: OFF";
    if (it == TitleItem::Threat) return threat_ ? "THREAT HUD: ON" : "THREAT HUD: OFF";
    if (it == TitleItem::Steering) return steer_point_ ? "STEERING: POINT" : "STEERING: ROTATE";
    return item_label(it, sound_, display_, fx_, beam_);
}

// Left/right (dir -1/+1) or confirm (dir 0) on an options item.
void App::adjust_option(TitleItem it, int dir)
{
    switch (it) {
    case TitleItem::Display: cycle_display(dir < 0 ? -1 : 1); break;
    case TitleItem::Effects: toggle_motion_fx(); break;
    case TitleItem::Beam: toggle_beam(); break;
    case TitleItem::Threat: toggle_threat_hud(); break;
    case TitleItem::Steering: toggle_steering(); break;
    case TitleItem::Sound: toggle_sound(); break;
    case TitleItem::Music: set_music_volume(dir == 0 ? (music_vol_ + 1) % 11 : music_vol_ + dir); break;
    case TitleItem::Sfx: set_sfx_volume(dir == 0 ? (sfx_vol_ + 1) % 11 : sfx_vol_ + dir); break;
    case TitleItem::Fullscreen: fullscreen_req_ = true; break;
    case TitleItem::Back: if (dir == 0) go(options_return_); break;
    default: break;
    }
}

void App::toggle_beam()
{
    beam_ = !beam_;
    save_settings();
}

void App::toggle_threat_hud()
{
    threat_ = !threat_;
    save_settings();
}

void App::toggle_steering()
{
    steer_point_ = !steer_point_;
    save_settings();
}

void App::cycle_display(int dir)
{
    display_ = cycle_display_mode(display_, dir);
    save_settings();
}

void App::resume()
{
    resume_t_ = kResumeGrace;
    go(Screen::Play);
}

void App::focus_lost()
{
    if (screen_ == Screen::Play) {
        pause_menu_ = 0;
        go(Screen::Pause);
    }
}

void App::go(Screen s)
{
    screen_ = s;
    screen_t_ = 0.0;
    idle_ = 0.0;
    // Screens that open by themselves at the end of a run wait for the fire
    // button held in play to be let go before a press counts.
    if (s == Screen::GameOver || s == Screen::Entry || s == Screen::Ending) armed_ = false;
}

std::string App::score_path(GameMode m) const
{
    if (m == GameMode::Endless) return dir_ + "/highscores.txt";
    return dir_ + "/highscores-" + mode_id(m) + ".txt";
}

void App::set_mode(GameMode m)
{
    mode_ = m;
    save_settings();
}

void App::start_game()
{
    save_settings();
    game_ = std::make_unique<Game>(world_w_, kWorldH, seed_++);
    hit_freeze_.reset();
    game_->set_cinematic(fx_);
    if (mode_ != GameMode::Endless) game_->begin(mode_);
    extra_flash_ = 0.0;
    resume_t_ = 0.0;
    go(Screen::Play);
}

void App::finish_game()
{
    if (!game_) return;
    // A run that won its course or downed a mothership gets the ending first.
    // After the first epilogue of a session, a run that only downed motherships
    // gets it again only for a new best.
    const bool best = game_->score() > scores().best();
    if (screen_ != Screen::Ending && (game_->won() || (game_->bosses_down() > 0 && (!ending_shown_ || best)))) {
        ending_shown_ = true;
        go(Screen::Ending);
        return;
    }
    finish_entry();
}

void App::finish_entry()
{
    if (!game_) return;
    if (scores().qualifies(game_->score())) {
        initials_ = "AAA";
        entry_pos_ = 0;
        go(Screen::Entry);
    } else {
        last_rank_ = -1;
        go(Screen::Scores);
    }
}

void App::leave_run(bool restart)
{
    // A run left from the pause menu still signs the table if it qualifies.
    if (game_ && scores().qualifies(game_->score())) {
        after_entry_ = restart ? AfterEntry::Restart : AfterEntry::Scores;
        initials_ = "AAA";
        entry_pos_ = 0;
        go(Screen::Entry);
        return;
    }
    if (restart) {
        start_game();
    } else {
        game_.reset();
        go(Screen::Title);
    }
}

void App::tick(const Pad &pad)
{
    events_.clear();
    menu_cues_.clear();
    const Screen menu_screen_before = screen_;
    const int menu_before = menu_, option_before = option_, pause_before = pause_menu_;
    screen_t_ += kStep;
    extra_flash_ = std::max(0.0, extra_flash_ - kStep);
    const bool moved = pad.any || pad.up || pad.down || pad.left || pad.right || pad.confirm || pad.back;
    idle_ = moved ? 0.0 : idle_ + kStep;
    if (!pad.confirm && !pad.game.fire) armed_ = true;
    game_advanced_ = false;

    switch (screen_) {
    case Screen::Title: {
        const int n = int(items_.size());
        if (pad.up) menu_ = (menu_ + n - 1) % n;
        if (pad.down) menu_ = (menu_ + 1) % n;
        if (pad.confirm) {
            switch (items_[size_t(menu_)]) {
            case TitleItem::Play:
                if (!story_seen_) {
                    story_attract_ = false;
                    go(Screen::Story);
                } else {
                    start_game();
                }
                break;
            case TitleItem::Scores: last_rank_ = -1; go(Screen::Scores); break;
            case TitleItem::Controls: go(Screen::Controls); break;
            case TitleItem::Options: option_ = 0; options_return_ = Screen::Title; go(Screen::Options); break;
            case TitleItem::Quit: quit_ = true; break;
            default: break;
            }
        } else if ((pad.left || pad.right) && items_[size_t(menu_)] == TitleItem::Play) {
            set_mode(cycle_mode(mode_, pad.right ? 1 : -1));
        } else if (idle_ > kTitleIdle) {
            // The attract loop alternates the story and the scores + demo.
            if (attract_story_next_) {
                attract_story_next_ = false;
                story_attract_ = true;
                go(Screen::Story);
            } else {
                attract_story_next_ = true;
                last_rank_ = -1;
                go(Screen::Scores);
                idle_ = 0.0;
                demo_t_ = -1.0;  // marks "attract cycle" so Scores moves on by itself
            }
        }
        break;
    }
    case Screen::Scores:
        if (pad.confirm || pad.back || pad.any) {
            demo_t_ = 0.0;
            go(Screen::Title);
        } else if (demo_t_ < 0.0 && screen_t_ > kScoresAttract) {
            demo_ = std::make_unique<Game>(world_w_, kWorldH, seed_ * 7919);
            ++seed_;
            demo_->start_wave(3);
            demo_t_ = 0.0;
            go(Screen::Demo);
        }
        break;
    case Screen::Demo:
        demo_t_ += kStep;
        if (demo_) {
            demo_->step(autopilot(*demo_, demo_t_));
            game_advanced_ = true;
            if (demo_->phase() == Phase::GameOver && demo_->phase_time() > 2.0) demo_t_ = kDemoTime;
        }
        // Any button, key or stick push leaves the demo.
        if (pad.any || pad.confirm || pad.back || pad.pause || pad.up || pad.down || pad.left || pad.right || demo_t_ >= kDemoTime) {
            demo_.reset();
            demo_t_ = 0.0;
            go(Screen::Title);
        }
        break;
    case Screen::Controls:
        if (pad.confirm || pad.back) go(Screen::Title);
        break;
    case Screen::Story:
        if (pad.confirm || pad.back || pad.pause || (story_attract_ && pad.any) || screen_t_ >= story_length(false)) {
            if (story_attract_) {
                go(Screen::Title);
            } else {
                story_seen_ = true;  // for this session only (not saved): every launch shows it once
                start_game();
            }
        }
        break;
    case Screen::Ending:
        if (game_) game_->step(Input{});
        game_advanced_ = game_ != nullptr;
        if ((screen_t_ > 0.5 && armed_ && (pad.confirm || pad.back || pad.pause)) || screen_t_ >= story_length(true)) finish_entry();
        break;
    case Screen::Options: {
        const int n = int(options_.size());
        if (pad.up) option_ = (option_ + n - 1) % n;
        if (pad.down) option_ = (option_ + 1) % n;
        const TitleItem it = options_[size_t(option_)];
        if (pad.back) go(options_return_);
        else if (pad.confirm) adjust_option(it, 0);
        else if (pad.left) adjust_option(it, -1);
        else if (pad.right) adjust_option(it, 1);
        break;
    }
    case Screen::Play:
        if (pad.pause) {
            pause_menu_ = 0;
            go(Screen::Pause);
            break;
        }
        if (resume_t_ > 0.0) {
            // Back from the pause menu: the field holds still for a moment
            // ("READY") so the run does not restart under the player's thumbs.
            resume_t_ = std::max(0.0, resume_t_ - kStep);
            break;
        }
        if (game_) {
            game_->step(pad.game);
            game_advanced_ = true;
            events_ = game_->events();
            for (Event e : events_) {
                if (e == Event::ExtraLife) extra_flash_ = 2.0;
            }
            if (game_->hit_hold() > 0) {
                if (!hit_freeze_) hit_freeze_ = std::make_unique<Game>(*game_);
            } else {
                hit_freeze_.reset();
            }
            if (game_->phase() == Phase::GameOver) go(Screen::GameOver);
        }
        break;
    case Screen::Pause:
        if (pad.up) pause_menu_ = (pause_menu_ + kPauseItems - 1) % kPauseItems;
        if (pad.down) pause_menu_ = (pause_menu_ + 1) % kPauseItems;
        if (pad.pause || pad.back) {
            resume();
        } else if (pad.confirm) {
            switch (PauseItem(pause_menu_)) {
            case PauseItem::Resume: resume(); break;
            case PauseItem::Restart: leave_run(true); break;
            case PauseItem::Options:
                option_ = 0;
                options_return_ = Screen::Pause;
                go(Screen::Options);
                break;
            case PauseItem::Quit: leave_run(false); break;
            }
        }
        break;
    case Screen::GameOver:
        if (game_) game_->step(Input{});  // let the wreckage drift
        game_advanced_ = game_ != nullptr;
        if (game_ && game_->hit_hold() > 0) {
            if (!hit_freeze_) hit_freeze_ = std::make_unique<Game>(*game_);
        } else {
            hit_freeze_.reset();
        }
        if (screen_t_ > kGameOverHold || (screen_t_ > 1.0 && armed_ && pad.confirm)) finish_game();
        break;
    case Screen::Entry: {
        int idx = letter_index(initials_[size_t(entry_pos_)]);
        if (pad.up) idx = (idx + 1) % kLetterCount;
        if (pad.down) idx = (idx + kLetterCount - 1) % kLetterCount;
        initials_[size_t(entry_pos_)] = kLetters[idx];
        if (pad.typed && std::isalnum(static_cast<unsigned char>(pad.typed))) {
            initials_[size_t(entry_pos_)] = char(std::toupper(static_cast<unsigned char>(pad.typed)));
            if (entry_pos_ < 2) ++entry_pos_;
        } else if (pad.left || pad.back) {
            entry_pos_ = std::max(0, entry_pos_ - 1);
        } else if (pad.right) {
            entry_pos_ = std::min(2, entry_pos_ + 1);
        } else if (pad.confirm && armed_ && screen_t_ >= kEntryArm) {
            if (entry_pos_ < 2) {
                ++entry_pos_;
            } else if (game_) {
                ScoreEntry e{initials_, game_->score(), game_->wave()};
                last_rank_ = scores_mut().insert(e);
                if (!dir_.empty()) scores().save(score_path(mode_));
                demo_t_ = 0.0;
                if (after_entry_ == AfterEntry::Restart) {
                    after_entry_ = AfterEntry::Scores;
                    start_game();
                } else {
                    go(Screen::Scores);
                }
            }
        }
        break;
    }
    }
    // Menu sounds: a move when the highlight changes, select on confirm (or a
    // left/right change), back on back / leaving a screen backwards.
    if (menu_screen_before != Screen::Play && menu_screen_before != Screen::Demo) {
        const bool moved = menu_ != menu_before || option_ != option_before || pause_menu_ != pause_before;
        const bool lr = pad.left || pad.right;
        if (pad.back && menu_screen_before != Screen::Title) {
            menu_cues_.push_back(MenuCue::Back);
        } else if (pad.confirm || (lr && (menu_screen_before == Screen::Title || menu_screen_before == Screen::Options)) ||
                   (menu_screen_before == Screen::Pause && pad.pause)) {
            menu_cues_.push_back(menu_screen_before == Screen::Pause && pad.pause && !pad.confirm ? MenuCue::Back : MenuCue::Select);
        } else if (moved) {
            menu_cues_.push_back(MenuCue::Move);
        }
    } else if (menu_screen_before == Screen::Play && pad.pause) {
        menu_cues_.push_back(MenuCue::Select);
    }
}

}  // namespace space
