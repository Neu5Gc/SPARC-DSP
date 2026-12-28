#include "../src/core/Convolution/LowLatencyPartitionedConvolver.h"
#include "../src/core/Dsp/FractionalDelay.h"
#include "RealtimeTestSupport.h"

using DSP = xtc::convolution::LowLatencyPartitionedConvolver;
constexpr int N = 96000;
static DSP dsp;
static double exact[2 * N];
static DSP::Tap h[DSP::capacity];
static float x[2][N], ref[2 * N], output[2 * N];

static void checkReset(DSP::Mode mode)
{
    constexpr int frames = DSP::capacity + 1;
    float l[frames], r[frames];
    std::fill_n(h, DSP::capacity, DSP::Tap{.5f, 0, -.25f, 0});
    CHECK(dsp.prepare(48000, frames, mode));
    dsp.reset();
    for (int length : {DSP::capacity, 33, 65, 257, 1025, DSP::capacity})
    {
        CHECK(dsp.setConfig(h, length));
        for (int pass = 0; pass < 2; ++pass)
        {
            if (pass)
                dsp.reset();
            std::fill_n(l, frames, 0.f);
            std::fill_n(r, frames, 0.f);
            l[0] = 1;
            CHECK(dsp.process(l, r, l, r, 1));
            DSP::Tap bad{0, 0, 0, std::numeric_limits<float>::quiet_NaN()};
            CHECK(!dsp.setConfig(&bad, 1));
            CHECK(dsp.process(l + 1, r + 1, l + 1, r + 1, frames - 1));
            for (int i = 0; i < frames; ++i)
            {
                CHECK(std::abs(l[i] - (i < length ? .5f : 0.f)) < 1.e-6f);
                CHECK(std::abs(r[i] - (i < length ? -.25f : 0.f)) < 1.e-6f);
            }
            // Leave every active history populated across reset and reconfiguration.
            std::fill_n(l, frames, 1.f);
            CHECK(dsp.process(l, r, l, r, frames));
        }
    }
}

int main(int argc, char **)
{
    using xtc::dsp::detail::fractionalDelayGuardSamples;
    constexpr int maxGuard = ((1 << 30) - 3) / 2;
    CHECK(fractionalDelayGuardSamples(3, -.25) == 9);
    CHECK(fractionalDelayGuardSamples(3, maxGuard - 8) == maxGuard);
    CHECK(fractionalDelayGuardSamples(3, maxGuard - 7.5) == 0);
    CHECK(fractionalDelayGuardSamples(3, -1.e20) == 0);
    CHECK(fractionalDelayGuardSamples(std::numeric_limits<std::size_t>::max(), 1.) == 0);
    watching = true;
    checkReset(DSP::Mode::uniform);
    checkReset(DSP::Mode::nonUniform);
    watching = false;
    CHECK(!allocations.load());

    std::mt19937 rng(529);
    std::uniform_real_distribution<float> noise(-.001f, .001f);
    for (auto &t : h)
        t = {noise(rng), noise(rng), noise(rng), noise(rng)};
    h[0] = {.85f, .03f, -.02f, .92f};
    for (auto &channel : x)
        for (auto &v : channel)
            v = noise(rng) * 160;
    for (int i = 0; i < N; ++i)
    {
        double l = 0, r = 0;
        for (int k = 0; k < DSP::capacity && k <= i; ++k)
        {
            double a = x[0][i - k], b = x[1][i - k];
            l += a * h[k].ll + b * h[k].lr;
            r += a * h[k].rl + b * h[k].rr;
        }
        exact[2 * i] = l;
        exact[2 * i + 1] = r;
        ref[2 * i] = float(l);
        ref[2 * i + 1] = float(r);
    }
    std::ofstream log;
    if (argc > 1)
    {
        log.open("convolver.csv");
        log << "p99_us,budget_us,new\n";
    }
    for (auto mode : {DSP::Mode::uniform, DSP::Mode::nonUniform})
    {
        watching = true;
        CHECK(dsp.prepare(48000, 512, mode));
        CHECK(!dsp.setConfig(nullptr, 1) && !dsp.setConfig(h, DSP::capacity + 1));
        CHECK(dsp.setConfig(h, DSP::capacity));
        DSP::Tap bad{0, 0, 0, std::numeric_limits<float>::infinity()};
        CHECK(!dsp.setConfig(&bad, 1));
        dsp.reset();
        double peak = 0;
        for (int j = 0, pos = 0; pos < N; ++j)
        {
            constexpr int sizes[]{32, 64, 128, 512, 33, 257, 91};
            int n = (std::min)(sizes[j % 7], N - pos);
            float l[512], r[512];
            std::copy_n(x[0] + pos, n, l);
            std::copy_n(x[1] + pos, n, r);
            auto start = Clock::now();
            CHECK(dsp.process(l, r, l, r, n));
            auto us = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
            peak = (std::max)(peak, us);
            if (argc > 1)
            {
                watching = false;
                log << us << ',' << n * 1e6 / 48000 << ',' << allocations.load() << '\n';
                watching = true;
            }
            for (int i = 0; i < n; ++i)
            {
                output[2 * pos] = l[i];
                output[2 * pos + 1] = r[i];
                ++pos;
            }
        }
        watching = false;
        double power = 0, error = 0;
        for (int i = 0; i < 2 * N; i++)
        {
            CHECK(std::isfinite(output[i]));
            power += exact[i] * exact[i];
            error += std::pow(double(output[i]) - exact[i], 2);
        }
        double snr = 10 * std::log10(power / (std::max)(error, 1.e-30));
        std::printf("%s SNR=%.2f dB max=%.2f us new=%u\n", mode == DSP::Mode::uniform ? "UPOLS" : "NUPOLS", snr, peak,
                    allocations.load());
        CHECK(snr >= 141.7 && !allocations.load());
    }
    if (argc > 1)
    {
        dumpAudio("convolver.f32", output, 2 * N);
        dumpAudio("convolver-ref.f32", ref, 2 * N);
    }
}
