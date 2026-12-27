#include "AdaptiveXtc/AsymmetricRoomXtcRenderer.h"
#include "XtcStreamProbe.h"
using Renderer = xtc::adaptive::AsymmetricRoomXtcRenderer;
int main(int argc, char **argv)
{
    Renderer dsp;
    float l[128]{}, r[128]{}, a[128]{}, b[128]{};
    watching = true;

    float bank[256 * 4]{};
    bank[0] = 1;
    bank[1] = -.25f;
    bank[3] = .5f;
    bank[255 * 4 + 2] = -.125f;
    CHECK(!dsp.process(l, r, a, b, 32));
    CHECK(dsp.prepare(bank));
    bank[1] = NAN;
    CHECK(!dsp.setConfig(bank));
    l[0] = 1;
    r[0] = .5f;
    CHECK(!dsp.process(l, r, a, b, 96));
    CHECK(dsp.process(l, r, a, b, 32) && a[0] == .875f && b[0] == .25f);
    l[0] = r[0] = 0;
    CHECK(dsp.process(l, r, a, b, 64));
    CHECK(dsp.process(l, r, a, b, 128));
    CHECK(dsp.process(l, r, a, b, 32) && b[31] == -.125f);
    dsp.reset();
    CHECK(dsp.process(l, r, l, r, 128) && r[31] == 0);
    watching = false;
    if (argc == 3)
        probe<2>(
            argv, bank, [&] { return dsp.prepare(bank); },
            [&](auto x, auto y, auto o, int) { return dsp.process(x, y, o[0], o[1], 128); });
    CHECK(allocations == 0);
}
