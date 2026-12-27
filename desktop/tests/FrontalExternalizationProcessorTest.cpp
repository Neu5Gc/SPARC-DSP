#include "Spatialization/FrontalExternalizationProcessor.h"
#include "RealtimeTestSupport.h"

using Frontal = xtc::spatial::FrontalExternalizationProcessor;
int main(int argc, char **argv)
{
    Frontal f;
    Frontal::Hrir h{};
    h[0] = h[280] = 1;
    Frontal::Config c;
    float x[128]{}, yaw[128]{}, out[256];
    watching = true;
    CHECK(!f.process(x, yaw, out, 128));
    CHECK(f.prepare(h));
    c.delays[0] = 2048;
    CHECK(!f.setConfig(c));
    c.delays[0] = 521;
    c.delays[24] = 544;
    c.gains[0] = .06f;
    c.gains[24] = -.05f;
    c.shelf = .4f;
    CHECK(f.setConfig(c));
    CHECK(!f.process(x, yaw, out, 127));
    x[0] = .1f;
    CHECK(f.process(x, yaw, out, 32) && out[2] == .1f && out[3] == .1f);
    x[0] = 0;
    for (int i = 0; i < 8; i++)
        CHECK(f.process(x, yaw, out, 64));
    CHECK(std::abs(out[2 * 41] - .006f) < 1e-6f);
    f.reset();
    constexpr int N = 96000;
    static float audio[2 * N];
    std::array<double, 10000> times;
    for (int j = 0; j < 10000; j++)
    {
        for (int k = 0; k < 128; k++)
        {
            double t = (128 * j + k) / 48000.;
            x[k] = float(.08 * std::sin(6283 * t) + .03 * std::sin(53000 * t));
            yaw[k] = float(1.5 * std::sin(4.2 * t));
        }
        auto start = Clock::now();
        bool ok = f.process(x, yaw, out, 128);
        times[j] = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        CHECK(ok);
        if (!j)
            CHECK(out[2] < 0 && out[3] > 0);
        if (j < N / 128)
            std::copy_n(out, 256, audio + 256 * j);
    }

    watching = false;
    CHECK(allocations == 0);
    std::sort(times.begin(), times.end());
    std::printf("{\"new\":%u,\"p99_us\":%.3f,\"p999_us\":%.3f,\"budget_us\":50}\n", allocations.load(), times[9899],
                times[9989]);
    if (argc == 2)
        dumpAudio(argv[1], audio, 2 * N);
}
