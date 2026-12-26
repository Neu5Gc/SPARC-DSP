#include "AdaptiveXtc/SpeakerProtectionProcessor.h"
#include "RealtimeTestSupport.h"
int main()
{

    xtc::adaptive::SpeakerProtectionProcessor p;
    constexpr int n = 48000;
    static float in[n * 2], out[n * 2];
    for (int i = 0; i < 2 * n; ++i)
        in[i] = float(.075 * std::sin(i * .011));
    watching = true;
    p.prepare({});
    p.process(in, out, n);
    CHECK(!std::memcmp(in, out, sizeof(in)));
    p.reset();
    for (int i = 0; i < n; i++)
        in[i * 2] = in[i * 2 + 1] = i < 1024 ? 0.f : float(2.1 * std::sin(.003 * i));
    p.process(in, out, n);
    double v = 0, x = 0, peak = 0;
    for (int i = 0; i < n; ++i)
    {
        double y = out[2 * i];
        CHECK(i >= 1024 || y == 0);
        CHECK(std::abs(y) < .977 && out[2 * i + 1] == y);
        v += .020084 * (1.65 * y - v);
        x += .020084 * (v - x);
        CHECK(std::abs(x) <= 1);
        peak = std::max(peak, std::abs(x));
    }
    CHECK(peak > .7);
    p.reset();
    p.process(in, in, 127);
    p.process(in + 254, in + 254, n - 127);
    CHECK(!std::memcmp(in, out, sizeof(in)));
    watching = false;
    CHECK(allocations.load() == 0);
    std::puts("PASS new=0");
}
