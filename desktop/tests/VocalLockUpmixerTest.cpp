#include "Spatialization/VocalLockUpmixer.h"
#include "RealtimeTestSupport.h"
int main()
{

    static xtc::spatial::VocalLockUpmixer p;
    constexpr int n = 48000;
    static float in[2 * n], out[12 * n], again[12 * n];
    watching = true;
    p.prepare({});
    for (int i = 0; i < n; ++i)
        in[2 * i] = in[2 * i + 1] = float(.2 * std::sin(i * .028));
    p.process(in, out, n);
    for (int i = 0; i < n; ++i)
        for (int c = 4; c < 12; ++c)
            CHECK(out[12 * i + c] == 0);
    std::mt19937 rng(12);
    for (auto &x : in)
        x = float(int(rng() % 2001) - 1000) * .0001f;
    p.reset();
    p.process(in, out, n);
    p.reset();
    for (int i = 0; i < n; i += 97)
        p.process(in + 2 * i, again + 12 * i, std::min(97, n - i));
    CHECK(!std::memcmp(out, again, sizeof(out)));
    double ambient = 0;
    for (int i = 0; i < n; ++i)
    {
        auto y = out + 12 * i;
        CHECK(y[3] == 0);
        for (int c = 0; c < 2; ++c)
        {
            double fold = y[c] + .7071067811865475 * y[2];
            for (int k = 4 + c; k < 12; k += 2)
            {
                fold += .5 * y[k];
                ambient += y[k] * y[k];
            }
            CHECK(std::abs(fold - in[2 * i + c]) < 1e-7);
        }
    }
    CHECK(ambient > 1.);
    watching = false;
    CHECK(allocations.load() == 0);
    std::puts("PASS new=0");
}
