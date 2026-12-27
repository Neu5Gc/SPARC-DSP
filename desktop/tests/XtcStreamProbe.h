#pragma once
#include "RealtimeTestSupport.h"
// Optional parity fixture: calibrated float coefficients, then 2 s of
// interleaved stereo at 48 kHz. Export every output plane interleaved.
template <int channels, size_t size, class Configure, class Process>
void probe(char **argv, float (&bank)[size], Configure configure, Process process)
{
    constexpr int frames = 96000;
    static float input[frames * 2], audio[frames * channels];
    std::ifstream file(argv[1], std::ios::binary);
    CHECK(file.read(reinterpret_cast<char *>(bank), sizeof bank));
    CHECK(file.read(reinterpret_cast<char *>(input), sizeof input));
    float l[128], r[128], buf[channels][128], *out[channels];
    for (int s = 0; s < channels; ++s)
        out[s] = buf[s];
    std::array<double, 10000> times;
    watching = true;
    CHECK(configure());
    for (int j = 0; j < 10000; ++j)
    {
        int offset = j * 128 % frames;
        for (int k = 0; k < 128; ++k)
        {
            l[k] = input[2 * (offset + k)];
            r[k] = input[2 * (offset + k) + 1];
        }
        auto start = Clock::now();
        CHECK(process(l, r, out, j));
        times[j] = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        if (j < frames / 128)
            for (int k = 0; k < 128; ++k)
                for (int s = 0; s < channels; ++s)
                    audio[(offset + k) * channels + s] = out[s][k];
    }
    watching = false;
    CHECK(allocations == 0);
    std::sort(times.begin(), times.end());
    std::printf("new,p99_us,p999_us\n%u,%.3f,%.3f\n", allocations.load(), times[9899], times[9989]);
    dumpAudio(argv[2], audio, frames * channels);
}