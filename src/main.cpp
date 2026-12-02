// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// SDL3 window, keyboard and gamepad input, optional synthesized beeps, and
// the frame loop. Each frame is painted by cairo into an image surface and
// shown through an SDL streaming texture.

#include "app.hpp"
#include "draw.hpp"
#include "synth.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <cairo.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <functional>
#include <iostream>
#include <string>

namespace {

using namespace space;

constexpr const char *kTitle = "Lunduke Space";

bool env_on(const char *name)
{
    const char *v = SDL_getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}

std::string data_dir()
{
    if (const char *home = SDL_getenv("LUNDUKE_SPACE_HOME"); home && *home) return home;
    char *p = SDL_GetPrefPath("", "lunduke-space");
    if (!p) return "";
    std::string s(p);
    SDL_free(p);
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}

struct Sound {
    Synth synth;
    SDL_AudioStream *stream = nullptr;
    bool failed = false;

    static void SDLCALL feed(void *user, SDL_AudioStream *st, int additional, int)
    {
        auto *self = static_cast<Sound *>(user);
        float buf[1024];
        int want = additional / int(2 * sizeof(float));  // stereo frames
        while (want > 0) {
            const int n = std::min(want, 512);
            self->synth.render_stereo(buf, n);
            SDL_PutAudioStreamData(st, buf, n * int(2 * sizeof(float)));
            want -= n;
        }
    }
    void enable(bool on)
    {
        if (on && !stream && !failed) {
            if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
                failed = true;
                return;
            }
            SDL_AudioSpec spec{SDL_AUDIO_F32, 2, synth.rate()};
            stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, this);
            if (!stream) {
                failed = true;
                return;
            }
            SDL_ResumeAudioStreamDevice(stream);
        } else if (!on && stream) {
            SDL_DestroyAudioStream(stream);
            stream = nullptr;
        }
    }
    ~Sound()
    {
        if (stream) SDL_DestroyAudioStream(stream);
    }
};

// Music mood, volumes and the held engine / shield tones for this tick.
void feed_music(Synth &synth, const App &app)
{
    synth.set_volumes(app.music_volume() / 10.0, app.sfx_volume() / 10.0);
    synth.set_music(app.sound_on() && app.music_volume() > 0);
    const Game *g = app.game();
    const bool live = g && (app.screen() == Screen::Play);
    if (live) {
        synth.set_mood(mood_of(*g));
        const Ship &s = g->ship();
        synth.set_drone(s.alive ? s.plume : 0.0, std::min(1.0, length(s.vel) / 420.0));
        synth.set_hum(g->shield_on(), g->shield(), g->shield_flash());
    } else {
        Mood calm;
        calm.calm = true;
        calm.sector = g ? g->sector() : 1;
        synth.set_mood(calm);
        synth.set_drone(0, 0);
        synth.set_hum(false, 0, 0);
    }
}

struct Controls {
    SDL_Gamepad *pad = nullptr;
    Pad edges;            // presses since the last logic step
    double stick_rep = 0; // menu repeat for the stick
    int stick_dir = 0;

    void open_first()
    {
        if (pad) return;
        int n = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&n);
        if (ids && n > 0) pad = SDL_OpenGamepad(ids[0]);
        SDL_free(ids);
    }
    void event(const SDL_Event &e, App &app, bool &fullscreen_toggle)
    {
        switch (e.type) {
        case SDL_EVENT_KEY_DOWN: {
            const SDL_Keycode k = e.key.key;
            edges.any = true;
            if (k == SDLK_UP || k == SDLK_W) edges.up = true;
            if (k == SDLK_DOWN || k == SDLK_S) edges.down = true;
            if (k == SDLK_LEFT || k == SDLK_A) edges.left = true;
            if (k == SDLK_RIGHT || k == SDLK_D) edges.right = true;
            if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) edges.confirm = true;
            if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE) edges.back = true;
            if (k == SDLK_ESCAPE || k == SDLK_P) edges.pause = true;
            if (!e.key.repeat && k == SDLK_F11) fullscreen_toggle = true;
            if (!e.key.repeat && k == SDLK_M && app.screen() != Screen::Entry) app.toggle_sound();
            if (!e.key.repeat && k == SDLK_C && app.screen() != Screen::Entry) app.cycle_display();
            if (!e.key.repeat && k == SDLK_F && app.screen() != Screen::Entry) app.toggle_motion_fx();
            if (app.screen() == Screen::Entry && ((k >= SDLK_A && k <= SDLK_Z) || (k >= SDLK_0 && k <= SDLK_9))) {
                // In initials entry the letter keys type; W/A/S/D do not move.
                edges.typed = char(k >= SDLK_A && k <= SDLK_Z ? 'A' + (k - SDLK_A) : '0' + (k - SDLK_0));
                edges.up = edges.down = edges.left = edges.right = false;
            }
            break;
        }
        case SDL_EVENT_GAMEPAD_ADDED:
            open_first();
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (pad && SDL_GetGamepadID(pad) == e.gdevice.which) {
                SDL_CloseGamepad(pad);
                pad = nullptr;
                open_first();
                app.focus_lost();  // pause when the pad drops out
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            edges.any = true;
            switch (e.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: edges.up = true; break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: edges.down = true; break;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: edges.left = true; break;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: edges.right = true; break;
            case SDL_GAMEPAD_BUTTON_SOUTH: edges.confirm = true; break;
            case SDL_GAMEPAD_BUTTON_EAST:
            case SDL_GAMEPAD_BUTTON_BACK: edges.back = true; break;
            case SDL_GAMEPAD_BUTTON_START: edges.pause = true; if (app.screen() != Screen::Play) edges.confirm = true; break;
            case SDL_GAMEPAD_BUTTON_NORTH:
                if (app.screen() != Screen::Entry) app.cycle_display();
                break;
            default: break;
            }
            break;
        default:
            break;
        }
    }
    // Held state, read once per logic step.
    Pad step_pad(App &app)
    {
        Pad p = edges;
        edges = Pad{};
        const bool *ks = SDL_GetKeyboardState(nullptr);
        double turn = 0;
        if (ks[SDL_SCANCODE_LEFT] || ks[SDL_SCANCODE_A]) turn -= 1;
        if (ks[SDL_SCANCODE_RIGHT] || ks[SDL_SCANCODE_D]) turn += 1;
        bool thrust = ks[SDL_SCANCODE_UP] || ks[SDL_SCANCODE_W];
        bool fire = ks[SDL_SCANCODE_SPACE] || ks[SDL_SCANCODE_LCTRL] || ks[SDL_SCANCODE_RCTRL];
        bool shield = ks[SDL_SCANCODE_DOWN] || ks[SDL_SCANCODE_S] || ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_RSHIFT];
        if (pad) {
            const double lx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) / 32767.0;
            const double ly = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) / 32767.0;
            const double rt = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) / 32767.0;
            const double lt = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) / 32767.0;
            if (std::fabs(lx) > 0.25) turn += (std::fabs(lx) - 0.25) / 0.75 * (lx < 0 ? -1 : 1);
            if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT)) turn -= 1;
            if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) turn += 1;
            thrust = thrust || rt > 0.35 || ly < -0.6 || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) ||
                     SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP);
            fire = fire || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH) || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST);
            shield = shield || lt > 0.35 || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST) ||
                     SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) ||
                     SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
            // Stick as a menu D-pad with repeat.
            int dir = ly < -0.6 ? -1 : (ly > 0.6 ? 1 : 0);
            int hdir = lx < -0.6 ? -2 : (lx > 0.6 ? 2 : 0);
            if (dir == 0) dir = hdir;
            if (dir != stick_dir) {
                stick_dir = dir;
                stick_rep = 0.35;
                if (dir != 0 && app.screen() != Screen::Play) {
                    p.up |= dir == -1;
                    p.down |= dir == 1;
                    p.left |= dir == -2;
                    p.right |= dir == 2;
                }
            } else if (dir != 0 && app.screen() != Screen::Play) {
                stick_rep -= kStep;
                if (stick_rep <= 0) {
                    stick_rep = 0.12;
                    p.up |= dir == -1;
                    p.down |= dir == 1;
                    p.left |= dir == -2;
                    p.right |= dir == 2;
                }
            }
        }
        p.game.turn = std::max(-1.0, std::min(1.0, turn));
        p.game.thrust = thrust;
        p.game.fire = fire;
        p.game.shield = shield;
        if (app.screen() == Screen::Play) {
            // In play, Space and A are the fire button, not menu confirm.
            p.confirm = false;
        }
        return p;
    }
};

void set_icon(SDL_Window *w)
{
    const int size = 64;
    SDL_Surface *s = SDL_CreateSurface(size, size, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return;
    cairo_surface_t *cs = cairo_image_surface_create_for_data(static_cast<unsigned char *>(s->pixels), CAIRO_FORMAT_ARGB32, size,
                                                              size, s->pitch);
    cairo_t *cr = cairo_create(cs);
    draw_icon(cr, size);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);
    SDL_SetWindowIcon(w, s);
    SDL_DestroySurface(s);
}

// Self-test modes, used by CI (windows-smoke) and the test suite:
//   LUNDUKE_SPACE_SMOKE=1    open a window, draw title and play frames, quit
//   LUNDUKE_SPACE_UI_TEST=1  drive every screen with scripted input, quit
// Neither writes scores or settings.
int run_ui_script(App &app, const std::function<void()> &frame)
{
    auto press = [&](Pad p) {
        app.tick(p);
        frame();
    };
    int ticks = 0;
    auto idle = [&](int n) {
        for (int i = 0; i < n; ++i) press(Pad{});
        ticks += n;
    };
    auto expect = [&](Screen s, const char *what) {
        if (app.screen() != s) {
            std::cerr << "ui-test: expected " << what << "\n";
            return false;
        }
        return true;
    };
    idle(5);
    if (!expect(Screen::Title, "title")) return 1;
    Pad down;
    down.down = true;
    press(down);
    press(down);  // Controls
    Pad ok;
    ok.confirm = true;
    press(ok);
    if (!expect(Screen::Controls, "controls")) return 1;
    Pad back;
    back.back = true;
    press(back);
    Pad up;
    up.up = true;
    press(up);
    press(up);
    press(ok);  // PLAY
    if (!expect(Screen::Story, "story intro")) return 1;
    idle(90);
    press(ok);  // skip the story
    if (!expect(Screen::Play, "play")) return 1;
    idle(60);
    Pad pause;
    pause.pause = true;
    press(pause);
    if (!expect(Screen::Pause, "pause")) return 1;
    press(pause);
    if (!expect(Screen::Play, "resume")) return 1;
    // Fly into the closest enemy until the ships run out.
    for (int i = 0; i < 60 * 600 && app.screen() == Screen::Play; ++i) {
        Pad p;
        const Game *g = app.game();
        const Ship &s = g->ship();
        double best = 1e18;
        Vec2 to{};
        for (const auto &e : g->enemies()) {
            const Vec2 d = torus_delta(s.pos, e.pos, g->world_w(), g->world_h());
            if (length(d) < best) {
                best = length(d);
                to = d;
            }
        }
        if (best < 1e17) {
            double diff = std::remainder(std::atan2(to.y, to.x) - s.angle, 2 * 3.14159265358979323846);
            p.game.turn = std::max(-1.0, std::min(1.0, diff * 4));
            p.game.thrust = std::fabs(diff) < 0.4;
        }
        app.tick(p);
        if (i % 30 == 0) frame();
    }
    if (!expect(Screen::GameOver, "game over")) return 1;
    idle(60 * 4);
    if (!expect(Screen::Entry, "initials entry")) return 1;
    Pad letter;
    letter.typed = 'U';
    press(letter);
    letter.typed = 'I';
    press(letter);
    letter.typed = 'T';
    press(letter);
    press(ok);
    if (!expect(Screen::Scores, "high scores")) return 1;
    if (app.last_rank() != 0 || app.scores().entries().empty() || app.scores().entries()[0].name != "UIT") {
        std::cerr << "ui-test: score not recorded\n";
        return 1;
    }
    press(ok);
    if (!expect(Screen::Title, "back to title")) return 1;
    // Options and back; every play mode on the menu and back to Endless.
    for (int i = 0; i < 3; ++i) press(down);
    press(ok);
    if (!expect(Screen::Options, "options")) return 1;
    press(back);
    if (!expect(Screen::Title, "title after options")) return 1;
    for (int i = 0; i < 3; ++i) press(up);
    Pad right;
    right.right = true;
    Pad left;
    left.left = true;
    for (int i = 0; i < kModeCount; ++i) press(right);
    if (app.mode() != GameMode::Endless) {
        std::cerr << "ui-test: mode cycle\n";
        return 1;
    }
    press(right);
    press(left);
    std::cout << "ui-test ok (" << ticks << " idle ticks, best " << app.scores().best() << ")\n";
    return 0;
}

}  // namespace

int main(int argc, char **argv)
{
    const bool smoke = env_on("LUNDUKE_SPACE_SMOKE");
    const bool ui_test = env_on("LUNDUKE_SPACE_UI_TEST");
    bool fullscreen = env_on("SteamDeck");
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--fullscreen") == 0) fullscreen = true;
        if (std::strcmp(argv[i], "--windowed") == 0) fullscreen = false;
        if (std::strcmp(argv[i], "--version") == 0) {
            std::cout << "Lunduke Space " << LUNDUKE_SPACE_VERSION << "\n";
            return 0;
        }
    }
    SDL_SetAppMetadata(kTitle, LUNDUKE_SPACE_VERSION, "com.lunduke.LundukeSpace");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
        std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
        return 1;
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (fullscreen && !smoke && !ui_test) flags |= SDL_WINDOW_FULLSCREEN;
    int req_w = 1280, req_h = 800;
    if (const char *sz = SDL_getenv("LUNDUKE_SPACE_SIZE")) std::sscanf(sz, "%dx%d", &req_w, &req_h);
    SDL_Window *win = SDL_CreateWindow(kTitle, req_w, req_h, flags);
    if (!win) {
        std::cerr << "SDL_CreateWindow failed: " << SDL_GetError() << "\n";
        SDL_Quit();
        return 1;
    }
    SDL_Renderer *ren = SDL_CreateRenderer(win, nullptr);
    if (!ren) {
        std::cerr << "SDL_CreateRenderer failed: " << SDL_GetError() << "\n";
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(ren, 1);
    set_icon(win);
    if (fullscreen) SDL_HideCursor();

    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(win, &pw, &ph);
    const bool self_test = smoke || ui_test;
    App app(self_test ? std::string() : data_dir(), ph > 0 ? double(pw) / ph : 1.6);
    Sound sound;
    sound.enable(app.sound_on() && !self_test);

    SDL_Texture *tex = nullptr;
    cairo_surface_t *surf = nullptr;
    Afterglow afterglow;
    Uint64 last_paint_ns = 0;
    int tw = 0, th = 0;
    double clock = 0.0;
    auto frame = [&]() {
        SDL_GetWindowSizeInPixels(win, &pw, &ph);
        pw = std::max(1, pw);
        ph = std::max(1, ph);
        if (pw != tw || ph != th || !tex) {
            if (tex) SDL_DestroyTexture(tex);
            if (surf) cairo_surface_destroy(surf);
            tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, pw, ph);
            surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
            tw = pw;
            th = ph;
            app.set_aspect(double(pw) / ph);
            afterglow.reset();
        }
        cairo_t *cr = cairo_create(surf);
        DrawOptions opt;
        opt.time = clock;
        opt.frame = int(clock / kStep + 0.5);
        // Real time since the last paint, so the afterglow fades at the same speed on any refresh rate.
        const Uint64 now_ns = SDL_GetTicksNS();
        opt.dt = last_paint_ns ? std::clamp((now_ns - last_paint_ns) / 1e9, 1.0 / 240.0, 0.1) : kStep;
        last_paint_ns = now_ns;
        opt.afterglow = &afterglow;
        draw_app(cr, pw, ph, app, opt);
        cairo_destroy(cr);
        cairo_surface_flush(surf);
        SDL_UpdateTexture(tex, nullptr, cairo_image_surface_get_data(surf), cairo_image_surface_get_stride(surf));
        SDL_RenderClear(ren);
        SDL_RenderTexture(ren, tex, nullptr, nullptr);
        SDL_RenderPresent(ren);
    };

    int status = 0;
    if (ui_test) {
        status = run_ui_script(app, [&] {
            clock += kStep;
            frame();
        });
    } else if (smoke) {
        for (int i = 0; i < 30; ++i) {
            clock += kStep;
            app.tick(Pad{});
            frame();
        }
        app.start_game();
        for (int i = 0; i < 240; ++i) {
            clock += kStep;
            Pad p;
            p.game = autopilot(*app.game(), clock);
            app.tick(p);
            if (i % 8 == 0) frame();
        }
        std::cout << "smoke ok: " << pw << "x" << ph << " score " << app.game()->score() << "\n";
    } else {
        Controls input;
        input.open_first();
        Uint64 last = SDL_GetTicksNS();
        double acc = 0.0;
        bool running = true;
        const bool show_fps = env_on("LUNDUKE_SPACE_FPS");
        Uint64 fps_start = last, paint_ns = 0;
        int frames = 0;
        while (running && !app.quit_requested()) {
            SDL_Event e;
            bool toggle_fs = false;
            const bool was_sound = app.sound_on();
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT) running = false;
                if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) app.focus_lost();
                input.event(e, app, toggle_fs);
            }
            if (toggle_fs) {
                fullscreen = !fullscreen;
                SDL_SetWindowFullscreen(win, fullscreen);
                if (fullscreen) SDL_HideCursor(); else SDL_ShowCursor();
            }
            const Uint64 now = SDL_GetTicksNS();
            acc += std::min(0.25, (now - last) / 1e9);
            last = now;
            int steps = 0;
            while (acc >= kStep && steps < 8) {
                const Screen before = app.screen();
                const bool sound_before = app.sound_on();
                app.tick(input.step_pad(app));
                if (app.sound_on() != sound_before) sound.enable(app.sound_on());
                if (app.sound_on()) {
                    const Game *g = app.screen() == Screen::Play ? app.game() : nullptr;
                    for (size_t i = 0; i < app.events().size(); ++i) sound.synth.trigger(app.events()[i], g ? event_cue(*g, i) : Cue{});
                    feed_music(sound.synth, app);
                }
                (void)before;
                acc -= kStep;
                clock += kStep;
                ++steps;
            }
            if (app.sound_on() != was_sound) sound.enable(app.sound_on());
            const Uint64 f0 = SDL_GetTicksNS();
            frame();
            if (show_fps) {
                // LUNDUKE_SPACE_FPS=1: print frame rate and paint time every 5 s.
                paint_ns += SDL_GetTicksNS() - f0;
                ++frames;
                if (now - fps_start > 5000000000ULL) {
                    std::cout << "fps " << frames * 1e9 / double(now - fps_start) << "  paint+present ms "
                              << paint_ns / 1e6 / std::max(1, frames) << "  " << pw << "x" << ph << std::endl;
                    fps_start = now;
                    frames = 0;
                    paint_ns = 0;
                }
            }
        }
    }

    if (surf) cairo_surface_destroy(surf);
    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return status;
}
