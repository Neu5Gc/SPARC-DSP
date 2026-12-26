#include "AdaptiveXtc/MultiRateXtcRenderer.h"
#include "RealtimeTestSupport.h"
using Module = xtc::adaptive::MultiRateXtcRenderer;

int main(int argc, char **argv)
{
    Module e;
    float bank[4 * Module::N]{}, x[64]{}, y[64]{};
    static double times[20000];
    constexpr int rates[] = {44100, 48000, 88200, 96000}, counts[] = {176, 192, 353, 384};
    watching = true;
    CHECK(!e.process(x, y) && !e.prepare(32000, bank, 192));
    for (int i = 0; i < 4 * Module::N; ++i)
        bank[i] = float(i + 1) / 2048;
    for (int a = 0; a < 4; ++a)
        for (int s = 0; s < 2; ++s)
        {
            CHECK(e.prepare(rates[a], bank, counts[a]));
            CHECK(!e.prepare(rates[a], bank, counts[a] - 1));
            for (int k = 0; k < 384; k += 32)
            {
                std::fill_n(x, 64, 0.f);
                if (!k)
                    x[s] = 1;
                CHECK(e.process(x, x));
                for (int j = 0; j < 32; ++j)
                    for (int o = 0; o < 2; ++o)
                        CHECK(x[2 * j + o] == (k + j < counts[a] ? bank[4 * (k + j) + 2 * o + s] : 0.f));
            }
            CHECK(e.process(bank, y));
        }
    for (int i = 0; i < 20000; ++i)
    {
        int a = i % 4;
        auto start = Clock::now();
        CHECK(e.prepare(rates[a], bank, counts[a]));
        CHECK(e.process(bank, y));
        times[i] = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
    }

    watching = false;
    CHECK(!allocations.load());
    std::sort(times, times + 20000);
    std::printf("new,p99_us,p999_us\n%u,%.3f,%.3f\n", allocations.load(), times[19799], times[19979]);

    // Optional parity input contains a rate-specific bank then stereo blocks.
    if (argc == 4)
    {
        int fs = std::atoi(argv[1]);
        std::ifstream in(argv[2], std::ios::binary);
        std::ofstream out(argv[3], std::ios::binary);
        CHECK(in.read(reinterpret_cast<char *>(bank), 4 * e.taps(fs) * sizeof(float)));
        CHECK(e.prepare(fs, bank, e.taps(fs)));
        while (in.read(reinterpret_cast<char *>(x), sizeof x))
        {
            CHECK(e.process(x, y));
            CHECK(out.write(reinterpret_cast<char *>(y), sizeof y));
        }
        CHECK(in.eof() && in.gcount() == 0);
    }
}