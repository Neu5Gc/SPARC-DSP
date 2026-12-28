#include "RoomCorrection/AutoRoomCalibrator.h"
#include "RoomCorrection/HybridArtifact.h"
#include "RoomCorrection/RoomSite.h"
#include "Persistence/LowbandMimoSerializer.h"
#include "Persistence/PlaybackOutputStateSerializer.h"
#include "CallbackAllocationProbe.h"
#include <chrono>
#include <fstream>
#include <cstdio>
using namespace xtc;
using Cal = room::AutoRoomCalibrator;
using Processor = room::AutoCalibrationProcessor;
constexpr int N = 48000;
static float paths[28][N], output[N][4], input[N][2], stereo[2][N + 256], render[4][N + 256];
static double ir[6][3][N];
#define CHECK(x)                                                                                                  \
    do                                                                                                            \
    {                                                                                                             \
        if (!(x))                                                                                                 \
        {                                                                                                         \
            printf("failed %d %s\n", __LINE__, #x);                                                               \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (false)
struct Tracker : spatial::PosePort
{
    bool latest(spatial::ListenerPose &p, std::uint64_t &time) const noexcept override
    {
        p.position[0] = .05;
        time = 100;
        return true;
    }
};
int main()
{
    Tracker port;
    room::Site site;
    CHECK(room::TrackingPort{port}.tryLatest(2, site) && site.listener.position[0] == .05 && site.frameId == 2);
    std::ifstream file("measure.bin", std::ios::binary);
    CHECK(file.read((char *)paths, sizeof paths));
    const float *ptr[28];
    for (int i = 0; i < 28; i++)
        ptr[i] = paths[i];
    for (int e = 0; e < 6; e++)
        for (int t = 0; t < N; t++)
        {
            ir[e][0][t] = paths[e * 4][t];
            ir[e][1][t] = paths[e * 4 + 1][t];
            ir[e][2][t] = .5 * (paths[e * 4 + 2][t] + paths[e * 4 + 3][t]);
        }
    double probe[] = {1, 0, 1, 0, 1, 0};
    Cal::Result res;
    CHECK(Cal::solve({**ir, probe, N, 1, 6, 3, N, 2}, res) == Cal::Status::ok);
    Processor base;
    CHECK(base.prepare(N, 3) && base.setConfig(res.profile));
    Cal::HybridResult result;
    // The original 144-sample AR stride folds 185 Hz down to 148.33 Hz.
    static float high[4][N];
    const float *upper[28];
    for (int ch = 0; ch < 4; ++ch)
    {
        high[ch][380] = 1;
        for (int t = 500; t < N; ++t)
            high[ch][t] = float((ch == 3 ? -.0005 : .0004) * std::exp(-8. * t / N)
                                * std::cos(6.283185307179586 * 185 * t / N));
    }
    for (int i = 0; i < 28; ++i)
        upper[i] = i < 24 ? high[i % 4] : paths[i];
    // Equal modal coupling cannot be cancelled at 185 Hz with bounded support.
    CHECK(Cal::solveHybrid(upper, 28, N, true, result) != Cal::Status::ok);
    for (int t = 500; t < N; ++t)
        high[3][t] *= 12.f;
    auto upperStatus = Cal::solveHybrid(upper, 28, N, true, result);
    printf("upper status %d mode %.3f\n", int(upperStatus), result.modeHz);
    CHECK(upperStatus == Cal::Status::ok);
    CHECK(std::abs(result.modeHz - 185) < .1);
    float saved = paths[27][0];
    paths[27][0] = NAN;
    CHECK(Cal::solveHybrid(ptr, 28, N, true, result) == Cal::Status::invalidInput);
    paths[27][0] = saved;
    // A spurious strong pre-echo must block publication.
    saved = paths[0][80];
    paths[0][80] = .1f;
    CHECK(Cal::solveHybrid(ptr, 28, N, true, result) == Cal::Status::excessCancellation && result.fir.empty());
    paths[0][80] = saved;
    std::ofstream dst("filters.bin", std::ios::binary);
    for (int mode = 0; mode < 4; mode++)
    {
        Processor eng;
        LowbandMimoCorrection runtime;
        if (mode)
        {
            auto status = Cal::solveHybrid(ptr, 28, N, mode >= 2, result);
            printf("mode %d status %d\n", mode, int(status));
            CHECK(status == Cal::Status::ok);
            auto p = result.plan;
            if (mode == 3)
                memset(p.support, 0, sizeof p.support);
            CHECK(eng.setHybridConfig(p));
            p.eq[0][0].b = NAN;
            CHECK(!eng.setHybridConfig(p));
            float bad[] = {NAN, INFINITY, 0, 0}, clean[8]{};
            CHECK(eng.processHybrid(bad, clean, 2));
            for (auto x : clean)
                CHECK(x == 0);
            if (mode == 2)
            {
                auto dir = juce::File::getCurrentWorkingDirectory();
                auto meta = room::designHybrid(dir.getChildFile("input.wav"), dir, true);
                std::shared_ptr<const LowbandMimoArtifact> artifact;
                juce::String error;
                PlaybackOutputState session, restored;
                auto& bank = session.active();
                bank.mimoEnabled = bank.correctionReviewed = bank.configured = true;
                bank.includeSubs = true;
                bank.includedSubCount = 2;
                bank.mimoFile = meta["artifact"].toString();
                bank.mimoSha256 = meta["sha256"].toString();
                bank.mimoOutputIds = {"FL", "FR", "SUB1", "SUB2"};
                auto json = juce::JSON::toString(persistence::serialisePlaybackOutputs(session));
                CHECK(persistence::deserialisePlaybackOutputs(juce::JSON::parse(json), restored));
                CHECK(restored.active().mimoEnabled && !restored.banks[1].mimoEnabled);
                CHECK(restored.active().mimoSha256 == bank.mimoSha256);
                CHECK(restored.active().mimoOutputIds == bank.mimoOutputIds);
                CHECK(loadLowbandMimoArtifact(juce::File(restored.active().mimoFile), artifact, error));
                CHECK(artifact->fir == result.fir);
                CHECK(meta["sites"][6]["sensor"].toString() == "omni");
                printf("XO %d Hz delay %d polarity %.0f SUB2 %.2f mode %.2f Hz pre %.3f dB\n", result.plan.hz,
                       result.plan.delay, result.plan.sign, result.plan.split, result.modeHz, result.preDb);
                LowbandMimoCorrection::Binding binding;
                binding.inputIds = artifact->inputIds;
                binding.outputIds = artifact->outputIds;
                std::string why;
                CHECK(runtime.prepare(artifact, N, 128, binding, why));
            }
        }
        for (int i = 0; i < 2; i++)
        {
            if (mode)
            {
                memset(input, 0, sizeof input);
                input[0][i] = 1;
                eng.resetHybrid();
                for (int j = 0; j < N; j += 128)
                    CHECK(eng.processHybrid(input[j], output[j], 128));
                if (mode == 2)
                {
                    memset(stereo, 0, sizeof stereo);
                    stereo[i][0] = 1;
                    int delay = runtime.processingLatencySamples();
                    CHECK(delay == 0 || delay == 256);
                    counting = true;
                    runtime.reset();
                    for (int j = 0; j < N + delay; j += 128)
                    {
                        const float *src[] = {stereo[0] + j, stereo[1] + j};
                        float *target[] = {render[0] + j, render[1] + j, render[2] + j, render[3] + j};
                        CHECK(runtime.process(src, 2, target, 4, 128));
                    }
                    counting = false;
                    for (int t = 0; t < N; t++)
                        for (int c = 0; c < 4; c++)
                        {
                            CHECK(fabs(render[c][t + delay] - output[t][c]) < 1.e-6);
                            output[t][c] = render[c][t + delay];
                        }
                }
            }
            else
            {
                static float src[N][3], tmp[N][3];
                memset(src, 0, sizeof src);
                src[0][i] = 1;
                base.reset();
                CHECK(base.process(*src, *tmp, N));
                for (int t = 0; t < N; t++)
                {
                    output[t][0] = tmp[t][0];
                    output[t][1] = tmp[t][1];
                    output[t][2] = output[t][3] = tmp[t][2] * .5f;
                }
            }
            CHECK(dst.write((char *)output, sizeof output));
        }
        if (mode == 0 || mode == 2)
        {
            using Clock = std::chrono::steady_clock;
            double times[5000];
            float src[128 * 3] = {.1f};
            for (auto &time : times)
            {
                auto start = Clock::now();
                counting = true;
                CHECK(mode ? eng.processHybrid(src, *output, 128) : base.process(src, *output, 128));
                counting = false;
                time = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
            }
            std::sort(times, times + 5000);
            printf("%s %u %.6f %.6f\n", mode ? "active" : "public", allocations, times[4950], times[4995]);
            CHECK(allocations == 0);
        }
    }
    return 0;
}
