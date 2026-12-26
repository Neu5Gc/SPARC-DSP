#include "Diagnostics/BlindBrirQualityVerifier.h"
#include "RealtimeTestSupport.h"
using Module = xtc::diagnostics::BlindBrirQualityVerifier;

int main(int argc, char **argv)
{
    constexpr int n = 16384;
    static double x[2 * n]{}, y[2 * n]{};
    watching = true;
    CHECK(Module::verify(nullptr, n, 48000).issue == Module::Invalid);
    CHECK(Module::verify(x, n, 96000).issue == Module::Invalid);
    CHECK(Module::verify(x, n, 48000).issue == Module::DC);
    x[128] = .5;
    x[145] = .4;
    CHECK(Module::verify(x, n, 44100, 1).issue == Module::Clean);
    CHECK(Module::verify(x, n, 48000, -1, y).issue == Module::Swap);
    CHECK(y[129] == .5 && y[144] == .4);
    CHECK(Module::verify(x, n, 48000, -1, x).repairedFrames == 0);
    x[145] = -.4;
    auto result = Module::verify(x, n, 48000, 1, y);
    CHECK(result.issue == Module::Inverted && result.repairedFrames == n);
    CHECK(y[128] == .5 && y[145] == .4 && x[145] == -.4);
    x[145] = .05;
    CHECK(Module::verify(x, n, 48000).issue == Module::Fit);
    x[145] = .4;
    x[130] = .5;
    CHECK(Module::verify(x, n, 48000).issue == Module::Clip);
    x[130] = 0;
    x[800] = .24;
    CHECK(Module::verify(x, n, 48000).issue == Module::Burst);
    x[800] = 0;
    x[145] = 0;
    x[401] = .4;
    CHECK(Module::verify(x, n, 48000).issue == Module::Delay);
    x[401] = 0;
    x[145] = .4;
    for (int i = n - n / 8; i < n; i++)
        x[2 * i] = (i % 2 ? .002 : -.002);
    CHECK(Module::verify(x, n, 48000).issue == Module::Noise);
    x[0] = std::numeric_limits<double>::quiet_NaN();
    CHECK(Module::verify(x, n, 48000).issue == Module::Invalid);
    watching = false;
    CHECK(!allocations.load());
    if (argc == 2)
    {
        static float repaired[2 * n];
        for (int i = 0; i < 2 * n; ++i)
            repaired[i] = static_cast<float>(y[i]);
        dumpAudio(argv[1], repaired, 2 * n);
    }
}