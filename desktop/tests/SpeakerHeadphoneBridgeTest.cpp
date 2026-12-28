#include "AdaptiveXtc/SpeakerHeadphoneBridge.h"
#include "RealtimeTestSupport.h"
using Module = xtc::adaptive::SpeakerHeadphoneBridge;

int main(int argc, char **argv)
{
    static Module b;
    Module::Coefficients c{1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0};
    static float x[96000][4], y[96000][2];
    static double times[20000];
    watching = true;
    CHECK(!b.prepare(44100, c));
    c[2] = 1;
    CHECK(!b.prepare(48000, c));
    c[2] = 0;
    Module::Coefficients eq{.5, .125, -.25, .8, 0, 0, .75, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0};
    CHECK(b.prepare(48000, eq));
    b.setConfig(true);
    b.process(x, y, 384);
    x[0][2] = 1;
    b.process(x, y, 2);
    CHECK(std::abs(y[0][0] - .3f) < 1e-6 && std::abs(y[1][0] - .15f) < 1e-6 && y[0][1] == 0);
    CHECK(b.prepare(48000, c));
    x[0][0] = std::numeric_limits<float>::infinity();
    x[0][1] = .125f;
    x[0][2] = std::numeric_limits<float>::quiet_NaN();
    x[0][3] = -.25f;
    b.process(x, y, 1);
    CHECK(y[0][0] == 0 && y[0][1] == .125f);
    x[0][0] = x[0][1] = 0;
    for (auto &f : x)
        f[2] = f[3] = .25f;
    b.setConfig(true);
    b.process(x, y, 384);
    CHECK(std::abs(y[191][0] - .125f) < 1e-6 && y[383][1] == .25f);
    x[0][3] = -std::numeric_limits<float>::infinity();
    b.process(x, y, 2);
    CHECK(y[0][0] == .25f && y[0][1] == 0 && y[1][0] == .25f && y[1][1] == .25f);
    x[0][3] = .25f;
    b.setConfig(false);
    b.process(x, y, 384);
    CHECK(y[383][0] == 0);
    b.reset();
    for (int i = 0; i < 96000; ++i)
        for (int j = 0; j < 2; ++j)
        {
            x[i][j] = float(.2 * std::sin((.07 + .03 * j) * i));
            x[i][2 + j] = .625f * x[i][j];
        }
    for (int i = 0; i < 96000; i += 128)
    {
        b.setConfig(i >= 28800 && i < 67200);
        b.process(x + i, y + i, 128);
    }
    for (int i = 60000; i < 96000; ++i)
        for (int j = 0; j < 2; ++j)
            CHECK(std::abs(y[i][j] - x[i][j]) < 1e-5f);
    watching = false;
    if (argc == 2)
        dumpAudio(argv[1], y[0], 192000);
    watching = true;
    for (int i = 0; i < 20000; ++i)
    {
        auto start = Clock::now();
        b.setConfig((i / 5) % 2 != 0);
        b.process(x + (i % 700) * 128, y, 128);
        times[i] = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
    }

    watching = false;
    CHECK(!allocations.load());
    std::sort(times, times + 20000);
    std::printf("new,p99_us,p999_us\n%u,%.3f,%.3f\n", allocations.load(), times[19799], times[19979]);
}