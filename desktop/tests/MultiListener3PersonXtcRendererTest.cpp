#include "AdaptiveXtc/MultiListener3PersonXtcRenderer.h"
#include "XtcStreamProbe.h"
using Renderer = xtc::adaptive::MultiListener3PersonXtcRenderer;
int main(int argc, char **argv)
{
    Renderer dsp;
    float l[128]{}, r[128]{};
    watching = true;

    float bank[64 * 9 * 2]{}, buf[9][128]{}, *out[9];
    for (int i = 0; i < 9; ++i)
        out[i] = buf[i];
    CHECK(!dsp.prepare(bank, 8));
    CHECK(!dsp.process(l, r, out, 128));
    for (int n : {7, 9})
    {
        std::fill_n(bank, 64 * 9 * 2, 0.f);
        for (int s = 0; s < n; ++s)
        {
            bank[s * 2 + 1] = float(s + 1);
            bank[(63 * n + s) * 2] = -float(s + 1);
        }
        CHECK(dsp.prepare(bank, n));
        l[0] = 1;
        r[0] = .5f;
        CHECK(!dsp.process(l, r, out, 33));
        CHECK(dsp.process(l, r, out, 32));
        for (int s = 0; s < n; ++s)
            CHECK(out[s][0] == .5f * (s + 1));
        if (n == 7)
            CHECK(out[7][0] == 0);
        l[0] = r[0] = 0;
        CHECK(dsp.process(l, r, out, 64));
        for (int s = 0; s < n; ++s)
            CHECK(out[s][31] == -float(s + 1));
        dsp.reset();
        CHECK(dsp.process(l, r, out, 128) && out[0][31] == 0);
        l[31] = std::numeric_limits<float>::quiet_NaN();
        r[31] = .25f;
        CHECK(dsp.process(l, r, out, 32));
        for (int s = 0; s < n; ++s)
            CHECK(out[s][31] == .25f * (s + 1));
        l[31] = r[31] = 0;
        CHECK(dsp.process(l, r, out, 64));
        for (int s = 0; s < n; ++s)
            for (int i = 0; i < 64; ++i)
                CHECK(out[s][i] == 0);
    }
    watching = false;
    if (argc == 3)
        probe<9>(
            argv, bank, [&] { return dsp.prepare(bank, 9); },
            [&](auto x, auto y, auto o, int) { return dsp.process(x, y, o, 128); });
    CHECK(allocations == 0);
}
