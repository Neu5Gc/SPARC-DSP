// SPDX-License-Identifier: AGPL-3.0-only
#include "CallbackAllocationProbe.h"
#include "../apps/processor/Audio/VirtualAvr/PcmQueue.h"
#include <cstdio>
#include <limits>

int main(int argc, char** argv)
{
    using namespace xtc::avr;
    PcmQueue queue;
    std::vector<Frame> source(12000);
    for (size_t i = 0; i < source.size(); ++i)
        source[i][0] = .1f * std::sin(.007f * float(i));
    FILE* dump = argc == 2 ? std::fopen(argv[1], "wb") : nullptr;
    if (argc == 2 && !dump) return 2;
    if (!dump)
    {
        source[200][0] = NAN;
        source[500][0] = INFINITY;
        source[800][0] = -INFINITY;
        source[1100][0] = std::numeric_limits<float>::denorm_min();
    }
    float buffer[4096]{};
    float* dst[]{buffer};
    int bad = 0, frames = 0, clicks = 0;
    float last = 0, peak = 0;
    counting = true;
    queue.reset();
    bool ok = queue.push(source);
    for (int n : {0, 1, 16, 32, 64, 128, 512, 4096})
    {
        const auto epoch = queue.pull(dst, 1, n);
        ok &= (epoch != 0) == (n != 0);
        for (int i = 0; i < n; ++i)
        {
            bad += !std::isfinite(buffer[i]);
            clicks += std::abs(buffer[i] - last) >= .005f;
            peak = std::max(peak, std::abs(buffer[i]));
            last = buffer[i];
        }
        if (dump) std::fwrite(buffer, sizeof(float), n, dump);
        frames += n;
    }
    counting = false;
    if (dump) std::fclose(dump);
    std::printf("PCM bad=%d/%d new=%u peak=%g steps=%d\n", bad, frames, allocations, peak, clicks);
    return !ok || bad || allocations || peak < .05f || (dump && clicks);
}
