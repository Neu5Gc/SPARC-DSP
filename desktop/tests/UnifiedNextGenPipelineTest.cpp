#include "RealtimeTestSupport.h"
#include "VirtualRoomFixture.h"

using Pipeline = xtc::spatial::NextGenStereoPipeline;
using Space = Pipeline::Space;
static Pipeline pipeline;
static VirtualRoomFixture fixture;
constexpr int period = 4096, N = 128 * period;
static float ref[2 * N], output[2 * N];
static int lengths[N / 32 + 128];
static double times[N / 32 + 128], ratios[N / 32 + 128];

static void checkRestartAfterFade(const Pipeline::Beat::Bank &bank)
{
    CHECK(pipeline.prepare(48000, 512));
    CHECK(pipeline.installRoom(fixture.bank) && pipeline.setBeatBank(bank));
    for (auto space : {Space::nearfield, Space::room, Space::off})
    {
        const Pipeline::Config active{space, space == Space::off};
        const auto restart = [&](int split)
        {
            pipeline.reset();
            std::array<float, 512> l, r;
            const auto process = [&](int n)
            {
                l.fill(.1f);
                r.fill(.05f);
                pipeline.processSpace(l.data(), r.data(), n, 0, 0);
                pipeline.processBeat(l.data(), r.data(), l.data(), r.data(), n, true);
            };
            CHECK(pipeline.setConfig(active));
            process(512);
            process(512);
            CHECK(pipeline.setConfig({}));
            process(split);
            process(640 - split);
            CHECK(pipeline.setConfig(active));
            process(128);
            return std::array{l, r};
        };
        const auto separateDryBlock = restart(512);
        CHECK(restart(384) == separateDryBlock);
    }
}

int main(int argc, char **)
{
    CHECK(fixture.setup());
    float h[4 * Pipeline::Beat::activeTaps]{};
    h[0] = h[3] = .94f;
    h[21] = h[22] = -.06f;
    const auto bank = Pipeline::Beat::Bank::certifyR3(h, std::size(h));
    checkRestartAfterFade(bank);
    std::ofstream log;
    if (argc > 1)
    {
        log.open("pipeline.csv");
        log << "p99_us,budget_us,new\n";
    }
    for (int block : {128, 32, 64, 0})
    {
        watching = true;
        CHECK(pipeline.prepare(48000, 512));
        CHECK(pipeline.installRoom(fixture.bank) && pipeline.setBeatBank(bank));
        pipeline.reset();
        int count = 0, clicks = 0;
        double maxStep = 0;
        for (int pos = 0; pos < N;)
        {
            constexpr int sizes[]{32, 63, 128, 257, 512, 33, 92};
            int n = (std::min)(block ? block : sizes[count % 7], period - pos % period);
            float l[512], r[512];
            for (int i = 0; i < n; ++i)
            {
                l[i] = float(.08 * std::sin(.013 * (pos + i)) + .02 * std::sin(.071 * (pos + i)));
                r[i] = float(.07 * std::sin(.017 * (pos + i)) + .01 * std::sin(.095 * (pos + i)));
            }
            const int scene = (pos / period) % 4;
            const auto start = Clock::now();
            if (pos % period == 0)
            {
                constexpr Space spaces[]{Space::off, Space::nearfield, Space::room, Space::room};
                CHECK(pipeline.setConfig({spaces[scene], scene == 1 || scene == 2, 1.8 + .1 * scene, .1}));
            }
            pipeline.processSpace(l, r, n, 5. * scene, 0);
            pipeline.processBeat(l, r, l, r, n, true);
            double us = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
            lengths[count] = n;
            times[count] = us;
            ratios[count++] = us / (n * 1.e6 / 48000);
            for (int i = 0; i < n; ++i, ++pos)
            {
                output[2 * pos] = l[i];
                output[2 * pos + 1] = r[i];
                for (int s = 0; s < 2; ++s)
                {
                    int k = 2 * pos + s;
                    CHECK(std::isfinite(output[k]));
                    if (block == 128)
                        ref[k] = output[k];
                    else
                        CHECK(std::abs(output[k] - ref[k]) < 1.e-6f);
                    if (pos)
                    {
                        double step = std::abs(output[k] - output[k - 2]);
                        maxStep = (std::max)(maxStep, step);
                        if (step > .02)
                            ++clicks;
                    }
                }
            }
        }
        watching = false;
        if (argc > 1)
            for (int i = 0; i < count; ++i)
                log << times[i] << ',' << lengths[i] * 1.e6 / 48000 << ',' << allocations.load() << '\n';
        std::sort(times, times + count);
        std::sort(ratios, ratios + count);
        int p = int(std::ceil(.999 * count)) - 1;
        std::printf(
            "block=%d blocks=%d p99.9=%.2fus max=%.2fus p99.9_budget=%.3f new=%u nonfinite=0 clicks=%d maxStep=%.6f\n",
            block, count, times[p], times[count - 1], ratios[p], allocations.load(), clicks, maxStep);
        CHECK(!allocations.load() && !clicks && ratios[p] < 1);
    }
    if (argc > 1)
    {
        dumpAudio("pipeline.f32", output, 2 * N);
        dumpAudio("pipeline-ref.f32", ref, 2 * N);
    }
}
