#include "AdaptiveXtc/MasterFlagshipXtcRenderer.h"
#include "RealtimeTestSupport.h"

using Master = xtc::adaptive::MasterFlagshipXtcRenderer;
int main(int argc, char **argv)
{
    static Master::Bank bank{};
    for (int i = 0; i < 34; i++)
    {
        auto *cell = bank + i * 960;
        cell[0] = cell[3] = i == 33 ? .8f : 1.f + (i - 16) * .01f;
        cell[21] = cell[22] = -.05f;
    }
    Master m;
    float l[128]{}, r[128]{}, a[128], b[128];
    Master::Sensor z{0, 0, 0, 0};
    watching = true;
    CHECK(m.process(l, r, a, b, 128, &z) == -1);
    CHECK(m.prepare(bank, true));
    CHECK(m.process(l, r, a, b, 129, &z) == -1);
    l[0] = .1f;
    CHECK(m.process(l, r, a, b, 32, &z) == 1);
    CHECK(a[0] == l[0] && std::abs(b[5] + .005f) < 1e-7f);
    m.reset();
    CHECK(m.process(l, r, a, b, 64, nullptr) == 1 && std::abs(a[0] - .08f) < 1e-6f);
    m.reset();
    std::fill_n(l, 128, .1f);
    z.mm = 7.5;
    CHECK(m.process(l, r, a, b, 128, &z) == 1);
    CHECK(std::abs(a[0] - .1015f) < 1e-6f);
    m.reset();
    z.flags = 8;
    for (int j = 0; j < 180; j++)
        CHECK(m.process(l, r, a, b, 128, &z) == int(j % 3 == 0));
    CHECK(std::abs(a[127] - .08f) < 1e-6f);
    std::fill_n(l, 128, 2.f);
    double v = 0, x = 0;
    for (int j = 0; j < 100; j++)
    {
        m.process(l, r, a, b, 128, &z);
        for (float y : a)
        {
            v += .020084 * (1.65 * y - v);
            x += .020084 * (v - x);
            CHECK(std::abs(y) <= .97601 && std::abs(x) < 1);
        }
    }
    CHECK(m.setConfig(bank, true));
    constexpr int N = 96000;
    static float audio[2 * N];
    std::array<double, 10000> times;
    for (int j = 0; j < 10000; j++)
    {
        z = {20 * std::sin(j * .01), 0, 0, 0};
        for (int k = 0; k < 128; k++)
        {
            double t = (128 * j + k) / 48000.;
            l[k] = float(.08 * std::sin(6283 * t) + .03 * std::sin(53000 * t));
            r[k] = float(.07 * std::sin(4520 * t) + .02 * std::sin(77000 * t));
        }
        auto start = Clock::now();
        int changed = m.process(l, r, a, b, 128, &z);
        times[j] = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        CHECK(changed == int(j % 3 == 0));
        if (j < N / 128)
            for (int k = 0; k < 128; k++)
            {
                audio[256 * j + 2 * k] = a[k];
                audio[256 * j + 2 * k + 1] = b[k];
            }
    }

    watching = false;
    CHECK(allocations == 0);
    std::sort(times.begin(), times.end());
    std::printf("{\"new\":%u,\"p99_us\":%.3f,\"p999_us\":%.3f,\"budget_us\":50}\n", allocations.load(), times[9899],
                times[9989]);
    if (argc == 2)
        dumpAudio(argv[1], audio, 2 * N);
}
