#include "AdaptiveXtc/MasterFlagshipV2Renderer.h"
#include "XtcStreamProbe.h"
using Renderer = xtc::adaptive::MasterFlagshipV2Renderer;
int main(int argc, char **argv)
{
    Renderer dsp;
    float l[128]{}, r[128]{}, a[128]{}, b[128]{};
    watching = true;

    float bank[16 * 384]{};
    CHECK(!dsp.process(l, r, a, b, 0, true));
    CHECK(!dsp.prepare(32000, bank, 128));
    for (int rate : {44100, 48000, 88200, 96000})
    {
        int count = (rate * 192 + 24000) / 48000;
        std::fill_n(bank, 16 * 384, 0.f);
        for (int j = 0; j < 4; ++j)
            bank[4 * count * j] = bank[4 * count * j + 3] = float(j + 1) * .25f;
        CHECK(dsp.prepare(rate, bank, count));
        CHECK(!dsp.setConfig(rate, bank, count - 1));
        l[0] = std::numeric_limits<float>::quiet_NaN();
        r[0] = .125f;
        l[1] = .0625f;
        r[1] = -std::numeric_limits<float>::infinity();
        CHECK(dsp.process(l, r, a, b, 50, true, 2));
        CHECK(a[0] == 0 && b[0] == .125f && a[1] == .0625f && b[1] == 0);
        l[0] = r[0] = .125f;
        r[1] = 0;
        CHECK(dsp.process(l, r, a, b, 50, true, 1) && a[0] == .125f && b[0] == .125f);
        r[0] = 0;
        dsp.reset();
        std::fill_n(l, 128, .125f);
        CHECK(dsp.process(l, r, a, b, -25, true) && a[0] == .078125f);
        CHECK(dsp.process(l, r, a, b, 50, true) && a[0] == .078125f && a[127] == .125f);
        CHECK(dsp.process(l, r, a, b, 0, false) && a[0] == .125f && a[127] == .03125f);
        dsp.reset();
        CHECK(dsp.process(l, r, a, b, NAN, true) && a[0] == .03125f);
        std::fill_n(l, 128, 2.f);
        double pole = 1 - std::pow(1 - .020084, 48000. / rate), speed = 0, position = 0;
        for (int j = 0; j < 100; ++j)
        {
            CHECK(dsp.process(l, r, a, b, 50, true));
            for (float y : a)
            {
                speed += pole * (1.65 * y - speed);
                position += pole * (speed - position);
                CHECK(std::abs(y) <= .97601 && std::abs(position) < 1);
            }
        }
    }
    watching = false;
    float wall[16 * 192];
    if (argc == 3)
        probe<2>(
            argv, wall, [&] { return dsp.prepare(48000, wall, 192); },
            [&](auto x, auto y, auto o, int j) {
                return dsp.process(x, y, o[0], o[1], float(j % 101 - 50), j % 200 < 180);
            });
    CHECK(allocations == 0);
}
