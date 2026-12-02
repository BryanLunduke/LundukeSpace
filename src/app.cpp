// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "app.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace space {

namespace {
constexpr double kGameOverHold = 3.0;
constexpr double kTitleIdle = 20.0;
constexpr double kScoresAttract = 8.0;
constexpr double kDemoTime = 25.0;
const char kLetters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
constexpr int kLetterCount = 36;

int letter_index(char c)
{
    for (int i = 0; i < kLetterCount; ++i) {
        if (kLetters[i] == c) return i;
    }
    return 0;
}
}  // namespace

double App::world_width_for(double aspect)
{
    aspect = std::clamp(aspect, 1.25, 2.4);
    return kWorldH * aspect;
}

const char *App::item_label(TitleItem it, bool sound_on, DisplayMode display, bool motion_fx, bool beam)
{
    switch (it) {
    case TitleItem::Play: return "PLAY";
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
    }
    return "";
}

App::App(std::string data_dir, double aspect, bool show_quit) : dir_(std::move(data_dir)), world_w_(world_width_for(aspect))
{
    items_ = {TitleItem::Play, TitleItem::Scores, TitleItem::Controls, TitleItem::Options};
    options_ = {TitleItem::Display, TitleItem::Effects, TitleItem::Beam, TitleItem::Sound, TitleItem::Music, TitleItem::Sfx, TitleItem::Back};
    if (show_quit) items_.push_back(TitleItem::Quit);
    scores_ = HighScores::defaults();
    if (!dir_.empty()) {
        HighScores loaded;
        if (loaded.load(dir_ + "/highscores.txt")) scores_ = loaded;
        load_settings();
    } else {
        scores_ = HighScores();
    }
}

void App::load_settings()
{
    std::ifstream f(dir_ + "/settings.txt");
    std::string key, value;
    while (f >> key >> value) {
        if (key == "sound") sound_ = (value != "0" && value != "off" && value != "false");
        else if (key == "display") display_ = parse_display(value);
        else if (key == "fx") fx_ = (value != "0" && value != "off" && value != "false");
        else if (key == "beam") beam_ = (value != "0" && value != "off" && value != "false");
        else if (key == "music") music_vol_ = std::clamp(std::atoi(value.c_str()), 0, 10);
        else if (key == "sfx") sfx_vol_ = std::clamp(std::atoi(value.c_str()), 0, 10);
    }
}

void App::save_settings() const
{
    if (dir_.empty()) return;
    std::ofstream f(dir_ + "/settings.txt", std::ios::trunc);
    f << "sound " << (sound_ ? 1 : 0) << "\n";
    f << "display " << display_id(display_) << "\n";
    f << "fx " << (fx_ ? 1 : 0) << "\n";
    f << "beam " << (beam_ ? 1 : 0) << "\n";
    f << "music " << music_vol_ << "\n";
    f << "sfx " << sfx_vol_ << "\n";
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
    if (it == TitleItem::Music || it == TitleItem::Sfx) {
        const int v = it == TitleItem::Music ? music_vol_ : sfx_vol_;
        return std::string(it == TitleItem::Music ? "MUSIC: " : "EFFECTS: ") + (v == 0 ? std::string("OFF") : std::to_string(v));
    }
    return item_label(it, sound_, display_, fx_, beam_);
}

// Left/right (dir -1/+1) or confirm (dir 0) on an options item.
void App::adjust_option(TitleItem it, int dir)
{
    switch (it) {
    case TitleItem::Display: cycle_display(dir < 0 ? -1 : 1); break;
    case TitleItem::Effects: toggle_motion_fx(); break;
    case TitleItem::Beam: toggle_beam(); break;
    case TitleItem::Sound: toggle_sound(); break;
    case TitleItem::Music: set_music_volume(dir == 0 ? (music_vol_ + 1) % 11 : music_vol_ + dir); break;
    case TitleItem::Sfx: set_sfx_volume(dir == 0 ? (sfx_vol_ + 1) % 11 : sfx_vol_ + dir); break;
    case TitleItem::Back: if (dir == 0) go(Screen::Title); break;
    default: break;
    }
}

void App::toggle_beam()
{
    beam_ = !beam_;
    save_settings();
}

void App::cycle_display(int dir)
{
    display_ = cycle_display_mode(display_, dir);
    save_settings();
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
}

void App::start_game()
{
    save_settings();
    game_ = std::make_unique<Game>(world_w_, kWorldH, seed_++);
    game_->set_cinematic(fx_);
    extra_flash_ = 0.0;
    go(Screen::Play);
}

void App::finish_game()
{
    if (!game_) return;
    if (scores_.qualifies(game_->score())) {
        initials_ = "AAA";
        entry_pos_ = 0;
        go(Screen::Entry);
    } else {
        last_rank_ = -1;
        go(Screen::Scores);
    }
}

void App::tick(const Pad &pad)
{
    events_.clear();
    screen_t_ += kStep;
    extra_flash_ = std::max(0.0, extra_flash_ - kStep);
    const bool moved = pad.any || pad.up || pad.down || pad.left || pad.right || pad.confirm || pad.back;
    idle_ = moved ? 0.0 : idle_ + kStep;

    switch (screen_) {
    case Screen::Title: {
        const int n = int(items_.size());
        if (pad.up) menu_ = (menu_ + n - 1) % n;
        if (pad.down) menu_ = (menu_ + 1) % n;
        if (pad.confirm) {
            switch (items_[size_t(menu_)]) {
            case TitleItem::Play: start_game(); break;
            case TitleItem::Scores: last_rank_ = -1; go(Screen::Scores); break;
            case TitleItem::Controls: go(Screen::Controls); break;
            case TitleItem::Options: option_ = 0; go(Screen::Options); break;
            case TitleItem::Quit: quit_ = true; break;
            default: break;
            }
        } else if (idle_ > kTitleIdle) {
            last_rank_ = -1;
            go(Screen::Scores);
            idle_ = 0.0;
            demo_t_ = -1.0;  // marks "attract cycle" so Scores moves on by itself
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
            if (demo_->phase() == Phase::GameOver && demo_->phase_time() > 2.0) demo_t_ = kDemoTime;
        }
        if (pad.any || pad.confirm || pad.back || pad.pause || demo_t_ >= kDemoTime) {
            demo_.reset();
            demo_t_ = 0.0;
            go(Screen::Title);
        }
        break;
    case Screen::Controls:
        if (pad.confirm || pad.back) go(Screen::Title);
        break;
    case Screen::Options: {
        const int n = int(options_.size());
        if (pad.up) option_ = (option_ + n - 1) % n;
        if (pad.down) option_ = (option_ + 1) % n;
        const TitleItem it = options_[size_t(option_)];
        if (pad.back) go(Screen::Title);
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
        if (game_) {
            game_->step(pad.game);
            events_ = game_->events();
            for (Event e : events_) {
                if (e == Event::ExtraLife) extra_flash_ = 2.0;
            }
            if (game_->phase() == Phase::GameOver) go(Screen::GameOver);
        }
        break;
    case Screen::Pause:
        if (pad.up) pause_menu_ = (pause_menu_ + 2) % 3;
        if (pad.down) pause_menu_ = (pause_menu_ + 1) % 3;
        if (pad.pause || pad.back) {
            go(Screen::Play);
        } else if (pad.confirm) {
            if (pause_menu_ == 0) {
                go(Screen::Play);
            } else if (pause_menu_ == 1) {
                start_game();
            } else {
                game_.reset();
                go(Screen::Title);
            }
        }
        break;
    case Screen::GameOver:
        if (game_) game_->step(Input{});  // let the wreckage drift
        if (screen_t_ > kGameOverHold || (screen_t_ > 1.0 && pad.confirm)) finish_game();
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
        } else if (pad.confirm) {
            if (entry_pos_ < 2) {
                ++entry_pos_;
            } else if (game_) {
                ScoreEntry e{initials_, game_->score(), game_->wave()};
                last_rank_ = scores_.insert(e);
                if (!dir_.empty()) scores_.save(dir_ + "/highscores.txt");
                demo_t_ = 0.0;
                go(Screen::Scores);
            }
        }
        break;
    }
    }
}

}  // namespace space
