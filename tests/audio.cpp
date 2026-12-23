// SPDX-License-Identifier: GPL-3.0-or-later
// Stage D: stereo effects with Doppler, the engine drone and shield hum,
// the four-channel adaptive chip music, and separate music / effects volume.
#include "app.hpp"
#include "check.hpp"
#include "synth.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace space;

struct Energy {
    double l = 0, r = 0, peak = 0;
};

static Energy listen(Synth &s, double seconds)
{
    const int frames = int(seconds * s.rate());
    std::vector<float> lr(size_t(2 * 512));
    Energy e;
    for (int done = 0; done < frames; done += 512) {
        const int n = std::min(512, frames - done);
        s.render_stereo(lr.data(), n);
        for (int i = 0; i < n; ++i) {
            e.l += double(lr[size_t(2 * i)]) * lr[size_t(2 * i)];
            e.r += double(lr[size_t(2 * i + 1)]) * lr[size_t(2 * i + 1)];
            e.peak = std::max(e.peak, double(std::max(std::fabs(lr[size_t(2 * i)]), std::fabs(lr[size_t(2 * i + 1)]))));
        }
    }
    return e;
}

TEST(stereo_silence_when_idle_and_music_off_by_default)
{
    Synth s;
    const Energy e = listen(s, 0.5);
    CHECK(e.l == 0.0 && e.r == 0.0);
    CHECK(s.music_steps() == 0);
}

TEST(every_event_is_bounded_and_ends)
{
    for (int k = 0; k < kEventCount; ++k) {
        Synth s;
        s.trigger(Event(k));
        CHECK(s.active() > 0);
        const Energy e = listen(s, 3.0);
        CHECK(e.peak > 0.005 && e.peak <= 0.9);
        CHECK(s.active() == 0);
    }
}

TEST(spatial_cue_pans_and_dopplers)
{
    const double w = 1440, h = 900;
    const Vec2 ear{720, 450};
    const Cue left = spatial_cue({100, 450}, {0, 0}, ear, {0, 0}, w, h);
    const Cue right = spatial_cue({1340, 450}, {0, 0}, ear, {0, 0}, w, h);
    CHECK(left.pan < -0.5 && right.pan > 0.5);
    CHECK(std::abs(left.pitch - 1.0) < 1e-9);
    // Coming at the ship: higher. Going away: lower. Bounded both ways.
    const Cue in = spatial_cue({400, 450}, {500, 0}, ear, {0, 0}, w, h);
    const Cue out = spatial_cue({400, 450}, {-500, 0}, ear, {0, 0}, w, h);
    CHECK(in.pitch > 1.1 && out.pitch < 0.9);
    const Cue fast = spatial_cue({400, 450}, {90000, 0}, ear, {0, 0}, w, h);
    CHECK(fast.pitch <= 1.22 + 1e-9);
    // The ship's own motion counts too.
    const Cue chase = spatial_cue({400, 450}, {0, 0}, ear, {-500, 0}, w, h);
    CHECK(chase.pitch > 1.1);
    // Distant sounds are a little quieter.
    CHECK(spatial_cue({720, 470}, {0, 0}, ear, {0, 0}, w, h).gain > left.gain);
}

TEST(a_left_explosion_is_louder_on_the_left)
{
    Synth s;
    Cue c;
    c.pan = -0.85;
    s.trigger(Event::HitLarge, c);
    const Energy e = listen(s, 0.6);
    CHECK(e.l > e.r * 4);
    Synth t;
    c.pan = 0.85;
    t.trigger(Event::HitLarge, c);
    const Energy f = listen(t, 0.6);
    CHECK(f.r > f.l * 4);
}

TEST(game_events_carry_their_source)
{
    Game g(1440, 900, 7);
    g.start_wave(2);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {120, 450}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {1300, 120}, {0, 0}));
    g.destroy_enemy(0);
    bool found = false;
    for (size_t i = 0; i < g.events().size(); ++i) {
        if (g.events()[i] == Event::HitLarge) {
            const EventSource src = g.event_source(i);
            CHECK(src.positional);
            CHECK(std::abs(src.pos.x - 120) < 1e-9);
            CHECK(event_cue(g, i).pan < -0.5);
            found = true;
        }
    }
    CHECK(found);
    // Events with no place of their own come from the ship.
    g.step(Input{});
    Input fire;
    fire.fire = true;
    g.step(fire);
    bool shot = false;
    for (size_t i = 0; i < g.events().size(); ++i) {
        if (g.events()[i] == Event::PlayerShot) {
            CHECK(!g.event_source(i).positional);
            shot = true;
        }
    }
    CHECK(shot);
}

TEST(engine_drone_follows_thrust_and_fades)
{
    Synth s;
    s.set_drone(1.0, 0.5);
    const Energy on = listen(s, 0.3);
    CHECK(on.l > 1.0 && std::abs(on.l - on.r) < on.l * 0.01);  // centred
    s.set_drone(0.0, 0.0);
    listen(s, 0.5);
    const Energy off = listen(s, 0.2);
    CHECK(off.l < on.l * 0.001);
}

TEST(shield_hum_and_hit_flash)
{
    Synth s;
    s.set_hum(true, 1.0, 0.0);
    listen(s, 0.3);
    const Energy steady = listen(s, 0.2);
    CHECK(steady.l > 0.1);
    s.set_hum(true, 1.0, 1.0);
    const Energy hit = listen(s, 0.2);
    CHECK(hit.l > steady.l * 1.3);
    s.set_hum(false, 0, 0);
    listen(s, 0.8);
    const Energy off = listen(s, 0.2);
    CHECK(off.l < steady.l * 0.001);
}

TEST(music_plays_only_when_on_and_volume_splits)
{
    Synth s;
    s.set_music(true);
    Mood m;
    m.threat = 0.5;
    s.set_mood(m);
    const Energy on = listen(s, 2.0);
    CHECK(on.l > 1.0 && on.r > 1.0);
    CHECK(s.music_steps() > 10);
    // Music volume 0: silent even with music on; effects still play.
    s.set_volumes(0.0, 1.0);
    listen(s, 0.5);
    const Energy mute = listen(s, 1.0);
    CHECK(mute.l < 1e-9);
    s.trigger(Event::HitLarge);
    CHECK(listen(s, 0.5).l > 0.1);
    // Effects volume 0: an effect is silent, music still plays.
    Synth t;
    t.set_music(true);
    t.set_mood(m);
    t.set_volumes(1.0, 0.0);
    t.trigger(Event::HitLarge);
    const Energy only_music = listen(t, 1.0);
    CHECK(only_music.l > 0.1);
    Synth u;
    u.set_volumes(1.0, 0.0);
    u.trigger(Event::HitLarge);
    CHECK(listen(u, 1.0).l < 1e-9);
}

TEST(music_follows_threat_boss_and_alert)
{
    Mood calm;
    calm.calm = true;
    Mood low, high, boss, alert;
    low.threat = 0.1;
    high.threat = 1.0;
    boss.boss = true;
    boss.threat = 0.7;
    alert.alert = true;
    alert.threat = 0.6;
    CHECK(music_bpm(calm) < music_bpm(low));
    CHECK(music_bpm(low) < music_bpm(high));
    CHECK(music_bpm(boss) > music_bpm(Mood{1, 0.7, false, false, false}));
    CHECK(music_bpm(high) <= 160.0);
    const ChannelMask c = music_channels(calm), l = music_channels(low), h = music_channels(high), b = music_channels(boss),
                      a = music_channels(alert);
    CHECK(c.bass && c.arp && !c.lead && !c.drums);
    CHECK(l.bass && !l.arp && !l.lead && !l.drums);
    CHECK(h.bass && h.arp && h.lead && h.drums);
    CHECK(b.lead && b.drums && b.arp);
    CHECK(a.lead);
    // Faster music plays more sixteenths in the same time.
    Synth s, t;
    s.set_music(true);
    t.set_music(true);
    s.set_mood(calm);
    t.set_mood(high);
    listen(s, 3.0);
    listen(t, 3.0);
    CHECK(t.music_steps() > s.music_steps() * 1.5);
    CHECK(std::abs(s.music_steps() - 3.0 * 84.0 / 60.0 * 4.0) <= 2.0);
}

TEST(each_sector_has_its_own_key_and_progression)
{
    std::vector<int> roots;
    for (int sec = 1; sec <= kThemeCount; ++sec) roots.push_back(music_root(sec, 0));
    std::sort(roots.begin(), roots.end());
    CHECK(std::unique(roots.begin(), roots.end()) == roots.end());
    // A progression moves (not one chord for four bars).
    for (int sec = 1; sec <= kThemeCount; ++sec) {
        int changes = 0;
        for (int bar = 0; bar < 4; ++bar) changes += music_root(sec, bar) != music_root(sec, bar + 1);
        CHECK(changes >= 2);
        CHECK(music_root(sec, 0) == music_root(sec, 4));  // loops every four bars
    }
}

TEST(mood_reads_the_game)
{
    Game g(1440, 900, 11);
    g.start_wave(3);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    Mood m = mood_of(g);
    CHECK(!m.calm && !m.boss && !m.alert && m.sector == 1);
    CHECK(m.threat > 0.0 && m.threat <= 1.0);
    g.set_lives(1);
    g.step(Input{});
    CHECK(mood_of(g).alert);
    CHECK(mood_of(g).threat >= 0.6);
    Game b(1440, 900, 12);
    b.start_wave(5);
    for (int i = 0; i < 200 && b.phase() == Phase::WaveIntro; ++i) b.step(Input{});
    CHECK(mood_of(b).boss);
    CHECK(threat_level(b) >= 0.7);
    b.set_phase(Phase::Rest);
    CHECK(mood_of(b).calm);
    CHECK(threat_level(b) == 0.0);
    // Enemies close to the ship raise the threat.
    Game c(1440, 900, 13);
    c.start_wave(2);
    c.set_phase(Phase::Playing);
    c.clear_enemies();
    c.add_enemy(c.make_enemy(Kind::Cube, 1, c.ship().pos + Vec2{600, 300}, {0, 0}));
    const double lone = threat_level(c);
    for (int i = 0; i < 3; ++i) c.add_enemy(c.make_enemy(Kind::Cube, 1, c.ship().pos + Vec2{80.0 + 40 * i, 0}, {0, 0}));
    CHECK(threat_level(c) > lone + 0.2);
}

TEST(polynomial_noise_repeats_like_pokey)
{
    // A Poly4 voice clocked at f repeats every 15 clocks.
    Synth s(48000);
    Voice v;
    v.wave = Wave::Poly4;
    v.f0 = v.f1 = 4800;  // 10 samples per clock
    v.dur = 1.0;
    v.vol = 0.5;
    v.curve = 0.0;  // flat envelope
    s.add(v);
    std::vector<float> m(4000);
    s.render(m.data(), int(m.size()));
    // Compare a stretch with itself 150 samples (15 clocks) later.
    int same = 0, n = 0;
    for (int i = 200; i < 1700; ++i, ++n) same += (m[size_t(i)] > 0) == (m[size_t(i + 150)] > 0);
    CHECK(same > n * 0.95);
}

TEST(app_volumes_default_persist_and_adjust)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-audio";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        App app(dir.string(), 1.6);
        CHECK(app.sound_on());  // sound starts on for new prefs files
        CHECK(app.music_volume() == 0 && app.sfx_volume() == 8);  // music off; effects unchanged
        CHECK(app.label(TitleItem::Music) == "MUSIC: OFF");
        CHECK(app.label(TitleItem::Sfx) == "EFFECTS: 8");
        Pad down;
        down.down = true;
        Pad ok;
        ok.confirm = true;
        for (int i = 0; i < 3; ++i) app.tick(down);
        app.tick(ok);
        CHECK(app.screen() == Screen::Options);
        while (app.option_items()[size_t(app.option_index())] != TitleItem::Music) app.tick(down);
        Pad right;
        right.right = true;
        for (int i = 0; i < 6; ++i) app.tick(right);  // player turns music back on
        CHECK(app.music_volume() == 6);
        CHECK(app.label(TitleItem::Music) == "MUSIC: 6");
        app.tick(down);
        for (int i = 0; i < 20; ++i) app.tick(right);
        CHECK(app.sfx_volume() == 10);
        app.tick(ok);  // confirm wraps 10 -> 0
        CHECK(app.sfx_volume() == 0);
        app.tick(right);
        app.tick(right);
        app.tick(right);
        Pad back;
        back.back = true;
        app.tick(back);
        CHECK(app.screen() == Screen::Title);
    }
    {
        App app(dir.string(), 1.6);
        CHECK(app.music_volume() == 6 && app.sfx_volume() == 3);  // saved volumes kept
    }
    fs::remove_all(dir);
}

TEST(saved_music_volume_is_kept_missing_key_uses_new_default)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-audio-prefs";
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto write_settings = [&](const std::string &text) {
        std::ofstream f(dir / "settings.txt");
        f << text;
    };
    // An earlier version saved music 6 whenever any setting was written.
    write_settings("sound 1\nmusic 6\nsfx 8\n");
    {
        App app(dir.string(), 1.6);
        CHECK(app.sound_on());
        CHECK(app.music_volume() == 6 && app.sfx_volume() == 8);
        CHECK(app.label(TitleItem::Music) == "MUSIC: 6");
    }
    // A player who already muted music stays muted.
    write_settings("sound 1\nmusic 0\nsfx 8\n");
    {
        App app(dir.string(), 1.6);
        CHECK(app.music_volume() == 0 && app.sfx_volume() == 8);
    }
    // No music key: the new default (off). Effects keep their own default.
    write_settings("sound 1\ndisplay vector\n");
    {
        App app(dir.string(), 1.6);
        CHECK(app.sound_on());
        CHECK(app.music_volume() == 0 && app.sfx_volume() == 8);
        CHECK(app.label(TitleItem::Music) == "MUSIC: OFF");
    }
    fs::remove_all(dir);
}

// Spectral centroid (Hz) and share of energy above 4 kHz of a mono signal.
static void spectrum(const std::vector<float> &x, double rate, double *centroid, double *high)
{
    const size_t n = x.size();
    std::vector<double> re(n), im(n, 0.0);
    for (size_t i = 0; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * double(i) / double(n));
        re[i] = x[i] * w;
    }
    // iterative radix-2 FFT (n padded to a power of two)
    size_t m = 1;
    while (m < n) m *= 2;
    re.resize(m, 0.0);
    im.resize(m, 0.0);
    for (size_t i = 1, j = 0; i < m; ++i) {
        size_t bit = m >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
    }
    for (size_t len = 2; len <= m; len <<= 1) {
        const double ang = -2 * 3.14159265358979323846 / double(len);
        for (size_t i = 0; i < m; i += len)
            for (size_t k = 0; k < len / 2; ++k) {
                const double wr = std::cos(ang * double(k)), wi = std::sin(ang * double(k));
                const double ur = re[i + k], ui = im[i + k];
                const double vr = re[i + k + len / 2] * wr - im[i + k + len / 2] * wi;
                const double vi = re[i + k + len / 2] * wi + im[i + k + len / 2] * wr;
                re[i + k] = ur + vr; im[i + k] = ui + vi;
                re[i + k + len / 2] = ur - vr; im[i + k + len / 2] = ui - vi;
            }
    }
    double num = 0, den = 0, hi = 0;
    for (size_t k = 0; k < m / 2; ++k) {
        const double f = double(k) * rate / double(m);
        const double p = re[k] * re[k] + im[k] * im[k];
        num += f * p;
        den += p;
        if (f > 4000.0) hi += p;
    }
    *centroid = den > 0 ? num / den : 0;
    *high = den > 0 ? hi / den : 0;
}

TEST(deep_effects_stay_low_and_dark)
{
    for (int k = 0; k < kEventCount; ++k) {
        Synth s;
        s.set_volumes(0.0, 1.0);
        s.trigger(Event(k));
        std::vector<float> buf(44100 * 3);
        s.render(buf.data(), int(buf.size()));
        double c = 0, hi = 0;
        spectrum(buf, 44100, &c, &hi);
        CHECK(c < 600.0);     // deep: well under the ~1 kHz boom target
        CHECK(hi < 0.005);    // almost nothing above 4 kHz
    }
    for (MenuCue m : {MenuCue::Move, MenuCue::Select, MenuCue::Back}) {
        Synth s;
        s.set_volumes(0.0, 1.0);
        s.trigger_menu(m);
        CHECK(s.active() == 1);
        std::vector<float> buf(44100);
        s.render(buf.data(), int(buf.size()));
        double c = 0, hi = 0;
        spectrum(buf, 44100, &c, &hi);
        CHECK(c > 20.0 && c < 600.0);
        CHECK(hi < 0.005);
        CHECK(s.active() == 0);
    }
}

TEST(menus_raise_move_select_and_back_cues)
{
    App app("", 1.6);
    Pad down;
    down.down = true;
    Pad ok;
    ok.confirm = true;
    Pad back;
    back.back = true;
    app.tick(down);
    CHECK(app.menu_cues().size() == 1 && app.menu_cues()[0] == MenuCue::Move);
    app.tick(ok);  // HIGH SCORES
    CHECK(app.menu_cues().size() == 1 && app.menu_cues()[0] == MenuCue::Select);
    app.tick(Pad{});
    CHECK(app.menu_cues().empty());
    app.tick(back);
    CHECK(app.menu_cues().size() == 1 && app.menu_cues()[0] == MenuCue::Back);
    CHECK(app.screen() == Screen::Title);
}

TEST_MAIN()
