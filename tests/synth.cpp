// SPDX-License-Identifier: GPL-3.0-or-later
// Synthesized beeps.
#include "check.hpp"
#include "synth.hpp"

#include <vector>

using namespace space;

TEST(silence_when_idle)
{
    Synth s;
    std::vector<float> buf(512, 1.0f);
    s.render(buf.data(), int(buf.size()));
    for (float f : buf) CHECK(f == 0.0f);
}

TEST(every_event_makes_a_bounded_sound_that_ends)
{
    const Event all[] = {Event::PlayerShot, Event::EnemyShot, Event::HitSmall,   Event::HitLarge,   Event::ShipLost,
                         Event::ExtraLife,  Event::WaveStart, Event::WaveClear, Event::ShieldBump, Event::CrateCaught,
                         Event::Graze,      Event::Combo,     Event::Bonus};
    for (Event e : all) {
        Synth s;
        s.trigger(e);
        CHECK(s.active() > 0);
        std::vector<float> buf(44100);
        s.render(buf.data(), int(buf.size()));
        float peak = 0;
        for (float f : buf) peak = std::max(peak, std::fabs(f));
        CHECK(peak > 0.01f && peak <= 0.9f);
        s.render(buf.data(), int(buf.size()));
        CHECK(s.active() == 0);
    }
}

TEST_MAIN()
