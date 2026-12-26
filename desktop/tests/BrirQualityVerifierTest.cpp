#include "Diagnostics/BrirQualityVerifier.h"
#include "RealtimeTestSupport.h"

using V = xtc::diagnostics::BrirQualityVerifier;
constexpr int n = 48000;
int main(int argc, char **argv)
{
    static double r[2 * n], x[2 * n + 64], y[2 * n + 64];
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> noise(-.01, .01);
    for (int i = 0; i < 2 * n; i++)
        r[i] = noise(rng) * std::exp(-i / 16000.);
    r[120] = .6;
    r[143] = .7;
    auto check = [&](V::Issue expected, bool repaired = false, int frames = n) {
        auto result = V::verify(x, frames, r, n, y);
        CHECK(result.issue == expected && result.guidance[0]);
        CHECK(result.repairedFrames == (repaired ? n : 0));
        if (repaired)
            for (int i = 0; i < 2 * n; i++)
                CHECK(std::abs(y[i] - r[i]) < 1e-9);
        std::copy_n(r, 2 * n, x);
    };
    watching = true;
    CHECK(V::verify(nullptr, n).issue == V::Invalid);
    CHECK(V::verify(r, n).issue == V::Unknown);
    std::copy_n(r, 2 * n, x);
    check(V::Clean);
    x[120] = .3;
    check(V::Clip);
    for (int i = 0; i < n; i++)
        x[2 * i] *= .2;
    check(V::Fit);
    x[4096] += .2;
    check(V::Burst);
    for (int i = 0; i < 2 * n; i++)
        x[i] += noise(rng);
    check(V::Noise);
    for (int i = 0; i < n; i++)
        x[2 * i] *= -1;
    check(V::Inverted, true);
    for (int i = 0; i < 2 * n; i++)
        x[i] += .02;
    check(V::DC, true);
    std::fill_n(x, 64, 0.);
    std::copy_n(r, 2 * n, x + 64);
    check(V::Delay, true, n + 32);
    for (int i = 0; i < 2 * n; i++)
        x[i] = r[i ^ 1];
    std::array<double, 100> times;
    for (auto &t : times)
    {
        auto start = Clock::now();
        auto result = V::verify(x, n, r, n, y);
        t = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        CHECK(result.issue == V::Swap && result.repairedFrames == n);
    }
    CHECK(std::equal(y, y + 2 * n, r));
    watching = false;
    CHECK(allocations == 0);
    std::sort(times.begin(), times.end());
    std::printf("{\"new\":%u,\"p99_us\":%.3f,\"budget_us\":1000000}\n", allocations.load(), times[98]);
    if (argc == 3)
    {
        static float audio[2 * n];
        std::transform(r, r + 2 * n, audio, [](double value) { return static_cast<float>(value); });
        dumpAudio(argv[1], audio, 2 * n);
        std::transform(y, y + 2 * n, audio, [](double value) { return static_cast<float>(value); });
        dumpAudio(argv[2], audio, 2 * n);
    }
}
