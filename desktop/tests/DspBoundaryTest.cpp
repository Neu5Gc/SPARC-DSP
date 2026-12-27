// SPDX-License-Identifier: AGPL-3.0-only
#include "CallbackAllocationProbe.h"
#include "VirtualRoomFixture.h"
#include "AdaptiveXtc/AsymmetricRoomXtcRenderer.h"
#include "AdaptiveXtc/MasterFlagshipV2Renderer.h"
#include "AdaptiveXtc/MasterFlagshipXtcRenderer.h"
#include "AdaptiveXtc/MultiListener3PersonXtcRenderer.h"
#include "AdaptiveXtc/MultiRateXtcRenderer.h"
#include "AdaptiveXtc/R14BoundedXtcRenderer.h"
#include "AdaptiveXtc/ReverberantXtcRenderer.h"
#include "AdaptiveXtc/SpeakerHeadphoneBridge.h"
#include "RoomCorrection/AutoRoomCalibrator.h"
#include "Spatialization/DualPathUpmixer.h"
#include "Spatialization/VocalLockUpmixer.h"
#include "Spatialization/NearfieldDistanceProcessor.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>

namespace
{
using namespace xtc::adaptive;
using namespace xtc::spatial;
constexpr int capacity = 4096;
float x[capacity * 4], y[capacity * 12];
const float* inputs[]{x, x + capacity};
float* outputs[]{y, y + capacity, y + 2 * capacity, y + 3 * capacity,
                 y + 4 * capacity, y + 5 * capacity, y + 6 * capacity};
bool failed = false;
bool clean = false;
FILE* dump = nullptr;

void check(bool ok)
{
    if (!ok) { std::puts("invalid fixture or unexpected process status"); failed = true; }
}

// A nonzero hop denotes a fixed-size API. For variable blocks the callback
// checks acceptance against its own documented size contract.
template<class Render>
void audit(const char* name, int channels, int hop, int plane, int inputStride, Render render)
{
    int bad = 0, frames = 0, jumps = 0;
    float peakStep = 0, previous[12]{};
    allocations = 0;
    for (int n : {0, 1, 16, 32, 64, 128, 512, 4096})
    {
        if (hop && n != hop) continue;
        for (int k = 0; k < (hop ? 96 : 12); ++k)
        {
            for (int i = 0; i < 4 * capacity; ++i)
                x[i] = .025f * std::sin(.013f * float(i + frames * inputStride));
            if (!clean && k < 4)
            {
                const float poison[]{NAN, INFINITY, -INFINITY, std::numeric_limits<float>::denorm_min()};
                for (int i : {0, 1, 2, 3, capacity}) x[i] = poison[k];
            }
            std::fill_n(y, capacity * 12, NAN);
            counting = true;
            const bool accepted = render(n, k);
            counting = false;
            if (hop) check(accepted);
            if (!accepted) continue;
            for (int t = 0; t < n; ++t)
            {
                bool invalid = false;
                for (int c = 0; c < channels; ++c)
                {
                    const float v = y[plane ? c * plane + t : t * channels + c];
                    invalid |= !std::isfinite(v);
                    if (clean)
                    {
                        if (dump) std::fwrite(&v, sizeof(v), 1, dump);
                        const float step = std::abs(v - previous[c]);
                        peakStep = std::max(peakStep, step);
                        jumps += step >= .005f;
                        previous[c] = v;
                    }
                }
                bad += invalid;
                ++frames;
            }
        }
    }
    std::printf("%s bad=%d/%d new=%u steps=%d peak=%g\n", name, bad, frames, allocations, jumps, peakStep);
    failed |= bad || !frames || allocations || jumps;
}
}

int main(int argc, char** argv)
{
    clean = argc > 1;
    if (argc == 3 && !(dump = std::fopen(argv[2], "wb"))) return 2;
    static R14BoundedXtcRenderer r14;
    static float keys[40]{}, filters[24 * 960]{};
    for (int j = 0; j < 4; ++j) { keys[10*j] = float(j); filters[6*960*j + 208] = .05f*j; }
    check(r14.prepare(R14BoundedXtcRenderer::Bank::certify(keys, 40, filters, 24*960, 3)));
    audit("R14", 3, 0, capacity, 1, [&](int n, int k) {
        R14BoundedXtcRenderer::Config c;
        c.key[0] = k % 2 ? 3.f : -1.e6f;
        c.enabled = k % 3 != 0;
        check(r14.setConfig(c) == (!c.enabled || k%2 != 0));
        const bool ok = r14.process(inputs, outputs, n);
        check(ok == (n == 128));
        return ok;
    });

    static ReverberantXtcRenderer rev;
    float taps[4096]{};
    taps[1024] = taps[1027] = 1;
    auto a = ReverberantXtcRenderer::Bank::certify(taps, 4096);
    taps[1024] = taps[1027] = .25f;
    auto b = ReverberantXtcRenderer::Bank::certify(taps, 4096);
    check(rev.prepare(48000, capacity));
    audit("Reverb", 2, 0, capacity, 1, [&](int n, int k) {
        check(rev.setConfig(k % 2 ? a : b));
        auto ok = rev.process(x, inputs[1], y, outputs[1], n);
        check(ok == (n > 0));
        return ok;
    });

    static MasterFlagshipV2Renderer v2;
    static MasterFlagshipXtcRenderer::Bank bank{};
    for (int i = 0; i < 4; ++i) bank[i*768] = bank[i*768+3] = .25f*(i+1);
    check(v2.prepare(48000, bank, 192));
    audit("Master2", 2, 0, capacity, 1, [&](int n, int k) {
        auto ok = v2.process(x, inputs[1], y, outputs[1], k%2 ? 50.f : -1.e6f, true, n);
        check(ok == (n > 0 && n <= 128));
        return ok;
    });
    static MultiRateXtcRenderer rate;
    check(rate.prepare(48000, bank, 192));
    audit("MultiRate", 2, 32, 0, 2, [&](int, int) { return rate.process(x, y); });

    static MasterFlagshipXtcRenderer master;
    static AsymmetricRoomXtcRenderer asym;
    static MultiListener3PersonXtcRenderer multi;
    for (int i = 0; i < 34; ++i) bank[i*960] = bank[i*960+3] = .25f;
    check(master.prepare(bank, true) && asym.prepare(bank) && multi.prepare(bank, 7));
    auto planar = [](int n, bool ok) {
        check(ok == (n == 32 || n == 64 || n == 128));
        return ok;
    };
    audit("Master", 2, 0, capacity, 1, [&](int n, int) {
        return planar(n, master.process(x, inputs[1], y, outputs[1], n, nullptr) >= 0);
    });
    audit("Asym", 2, 0, capacity, 1, [&](int n, int) {
        return planar(n, asym.process(x, inputs[1], y, outputs[1], n));
    });
    audit("Multi", 7, 0, capacity, 1, [&](int n, int) {
        return planar(n, multi.process(x, inputs[1], outputs, n));
    });

    static SpeakerHeadphoneBridge bridge;
    SpeakerHeadphoneBridge::Coefficients eq{1,0,0,1,0,0,1,0,0,1,0,0,1,0,0,1,0,0};
    check(bridge.prepare(48000, eq));
    audit("Bridge", 2, 0, 0, 4, [&](int n, int k) {
        bridge.setConfig(k % 2 != 0);
        static float in[capacity][4], out[capacity][2];
        std::memcpy(in, x, size_t(n) * sizeof(in[0]));
        bridge.process(in, out, n);
        std::memcpy(y, out, size_t(n) * sizeof(out[0]));
        return true;
    });
    static VocalLockUpmixer vocal;
    vocal.prepare({});
    audit("Vocal", 12, 0, 0, 2, [&](int n, int k) {
        vocal.setConfig({!clean && k == 5 ? NAN : (k%2 ? 1.e6 : -1.e6)});
        vocal.process(x, y, n);
        return true;
    });
    static DualPathUpmixer dual;
    SpatialLayout layout;
    for (double az : {-30., 30., 0., -110., 110.}) layout.channels.push_back({"", "", az, 0});
    check(dual.prepare(48000, layout));
    layout.channels.front().azimuthDegrees = NAN;
    check(!dual.setConfig(layout));
    audit("Dual", 5, 128, 128, 1, [&](int, int) { return dual.process(x, inputs[1], y); });

    static xtc::room::AutoCalibrationProcessor cal;
    xtc::room::AutoCalibrationProcessor::Profile profile;
    profile.channels = 2;
    check(cal.prepare(48000, 2) && cal.setConfig(profile));
    profile.channel[0].gain = INFINITY;
    check(!cal.setConfig(profile));
    audit("Cal", 2, 0, 0, 2, [&](int n, int) { return cal.process(x, y, n); });
    static NearfieldDistanceProcessor nearfield;
    check(nearfield.prepare(48000, 128, 1));
    check(!nearfield.setConfig(0, {NAN, 0}) && !nearfield.setConfig(0, {2, INFINITY}));
    audit("Near", 2, 128, 0, 2, [&](int, int k) {
        check(nearfield.setConfig(0, k%2 ? NearfieldDistanceProcessor::Config{.3, -1}
                                         : NearfieldDistanceProcessor::Config{3, 1}));
        return nearfield.process(inputs, y);
    });
    static VirtualRoomFixture fixture;
    static DynamicVirtualRoomProcessor room;
    check(fixture.setup() && room.prepare(48000, 128, 1) && room.setBank(fixture.bank));
    audit("Virtual", 2, 128, 0, 1, [&](int, int k) {
        DynamicVirtualRoomProcessor::Config cfg;
        cfg.distanceMetres = k%2 ? 1.e6 : -1.e6;
        check(room.setConfig(cfg));
        return room.process(inputs, y);
    });
    if (dump) std::fclose(dump);
    return failed ? 1 : 0;
}
