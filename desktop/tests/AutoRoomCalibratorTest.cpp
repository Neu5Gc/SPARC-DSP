// Standalone MSVC x64: cl /std:c++17 /O2 /W4 /WX /EHsc /MD AutoRoomCalibratorTest.cpp
//   ../src/core/RoomCorrection/AutoRoomCalibrator.cpp /Fe:auto_calib_rt.exe
#include "../src/core/RoomCorrection/AutoRoomCalibrator.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <random>
#include <vector>
#ifdef _MSC_VER
#include <fcntl.h>
#include <io.h>
#include <malloc.h>
#include <xmmintrin.h>
#endif

namespace
{
using Cal = xtc::room::AutoRoomCalibrator;
using Processor = xtc::room::AutoCalibrationProcessor;
constexpr int block = 128, runs = 30000;
thread_local bool watching = false;
thread_local unsigned allocations = 0;

void check (bool ok, const char* reason)
{
    if (!ok)
    {
        std::fprintf (stderr, "FAIL %s\n", reason);
        std::exit (1);
    }
}

void* allocate (size_t size, size_t alignment = 0)
{
    if (watching) ++allocations;
    if (!size) size = 1;
#ifdef _MSC_VER
    void* p = alignment ? _aligned_malloc (size, alignment) : std::malloc (size);
#else
    void* p = alignment ? std::aligned_alloc (alignment, (size+alignment-1)/alignment*alignment)
                        : std::malloc (size);
#endif
    if (!p) throw std::bad_alloc();
    return p;
}
} // namespace

void* operator new (size_t n) { return allocate (n); }
void* operator new[] (size_t n) { return allocate (n); }
void* operator new (size_t n, std::align_val_t a) { return allocate (n, size_t (a)); }
void* operator new[] (size_t n, std::align_val_t a) { return allocate (n, size_t (a)); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, size_t) noexcept { std::free (p); }
void operator delete[] (void* p, size_t) noexcept { std::free (p); }
void operator delete (void* p, std::align_val_t) noexcept
{
#ifdef _MSC_VER
    _aligned_free (p);
#else
    std::free (p);
#endif
}
void operator delete[] (void* p, std::align_val_t a) noexcept { ::operator delete (p,a); }
void operator delete (void* p, size_t, std::align_val_t a) noexcept { ::operator delete (p,a); }
void operator delete[] (void* p, size_t, std::align_val_t a) noexcept { ::operator delete (p,a); }

namespace
{
void configure (Processor& proc, const Cal::Profile& cfg, bool split = true)
{
    watching = true;
    check (proc.prepare (48000, cfg.channels, split) && proc.setConfig (cfg), "config");
    proc.reset();
    watching = false;
}

void process (Processor& proc, const float* in, float* out, int frames)
{
    watching = true;
    check (proc.process (in, out, frames), "process");
    watching = false;
}

void benchmark (Processor& proc, int n, bool save)
{
    using Clock = std::chrono::steady_clock;
    float in[Cal::maxChannels*block], out[Cal::maxChannels*block];
    std::vector<double> times (runs);
    unsigned u = 1337;
    double energy = 0;
    for (int i = -750; i < runs; ++i)
    {
        for (int j = 0; j < n*block; ++j)
        {
            u = 1664525*u + 1013904223;
            in[j] = float (int (u>>16) - 32768) / 524288.f;
        }
        watching = true;
        const auto start = Clock::now();
        const bool ok = proc.process (in, out, block);
        const auto stop = Clock::now();
        watching = false;
        check (ok, "benchmark");
        if (i >= 0) times[i] = std::chrono::duration<double, std::micro> (stop-start).count();
        for (int j = 0; j < n*block; ++j) energy += out[j]*out[j];
    }
    check (std::isfinite (energy) && energy > 0, "energy");
    if (save)
    {
        FILE* file = nullptr;
#ifdef _MSC_VER
        fopen_s (&file, "timing.bin", "wb");
#else
        file = std::fopen ("timing.bin", "wb");
#endif
        check (file && std::fwrite (times.data(), sizeof (double), runs, file) == runs
               && !std::fclose (file), "timing output");
    }
    std::sort (times.begin(), times.end());
    std::fprintf (stderr, "%dch %d blocks p99.9=%.2f us max=%.2f us new=%u\n",
                  n, runs, times[29969], times.back(), allocations);
    check (times[29969] <= 30 && times.back() < 1.e6*block/48000, "deadline");
}

void timingTest ()
{
    const double longestProbe[720] = { 1 };
    double shortestIr[1400]{};
    Cal::Arrival boundary{};
    shortestIr[679] = -1;
    check (Cal::estimateArrival (shortestIr, 1400, longestProbe, 720, boundary)
           && boundary.samples == 679 && boundary.polarity == -1, "last arrival");
    shortestIr[679] = 0;
    shortestIr[680] = -1;
    check (!Cal::estimateArrival (shortestIr, 1400, longestProbe, 720, boundary),
           "arrival past upper bound");

    std::mt19937 rng (5791);
    std::normal_distribution<double> noise;
    std::uniform_real_distribution<double> distance (1.2, 3.8);
    double worst = 0;
    for (int i = 0; i < 2400; ++i)
    {
        const int sign = i%2 ? -1 : 1;
        const double t = distance (rng)*48000/343;
        const int k = int (t);
        const double f = t-k;
        const double probe[] = { 1, 0.5, 0.25, 0.1 };
        double ir[1600]{};
        for (int rep = 0; rep < 4; ++rep)
            for (double& x : ir) x += 0.0125 * noise (rng);
        for (int j = 0; j < 4; ++j)
        {
            ir[k+j] += sign*(1-f)*probe[j];
            ir[k+j+1] += sign*f*probe[j];
            ir[k+j+30] -= sign*2.4*probe[j];
        }
        Cal::Arrival a{};
        check (Cal::estimateArrival (ir, 1600, probe, 4, a) && a.polarity == sign, "first peak");
        worst = std::max (worst, std::abs (a.samples-t)/48);
    }
    check (worst <= 0.05, "TOA");
    std::printf ("Synthetic TOA + polarity 2400/2400 worst %.6f ms\n", worst);
}

// Independent direct-form I, entire signal, noncircular delay. Exercises the
// interleaved DF-II implementation across wraps, short blocks and aliasing.
void compare (Processor& proc, const Cal::Profile& cfg)
{
    constexpr int frames = 16387;
    const int n = cfg.channels;
    std::vector<float> input (frames*n);
    std::mt19937 rng (321);
    std::uniform_real_distribution<float> feed (-0.035f, 0.035f);
    for (auto& x : input) x = feed (rng);
    auto output = input;
    for (int start = 0; start < frames; start += 97)
    {
        float* p = output.data() + start*n;
        process (proc, p, p, std::min (97, frames-start));
    }
    double minimum = 999;
    for (int c = 0; c < n; ++c)
    {
        const auto& row = cfg.channel[c];
        std::vector<double> x (frames);
        for (int i = 0; i < frames; ++i)
        {
            if (c < n-1) x[i] = input[i*n+c];
            else for (int j = 0; j < n; ++j) x[i] += input[i*n+j];
        }
        for (auto s : row.filter)
        {
            double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
            for (auto& sample : x)
            {
                const double y = s.b0*sample + s.b1*x1 + s.b2*x2 - s.a1*y1 - s.a2*y2;
                x2 = x1; x1 = sample; y2 = y1; y1 = y;
                sample = y;
            }
        }
        const int d = int (row.delay);
        double energy = 0, error = 0;
        for (int i = 0; i < frames; ++i)
        {
            const double a = i >= d ? x[i-d] : 0, b = i > d ? x[i-d-1] : 0;
            const double expected = row.gain*(a + (row.delay-d)*(b-a));
            const double diff = expected-output[i*n+c];
            energy += expected*expected;
            error += diff*diff;
        }
        const double snr = 10*std::log10 (energy/std::max (1.e-30, error));
        check (snr >= 120, "reference SNR");
        minimum = std::min (minimum, snr);
    }
    std::printf ("%dch min direct-form I SNR %.3f dB\n", n, minimum);
}

void checkEq (Processor& proc, Cal::Profile cfg)
{
    for (int i = 0; i < cfg.channels; ++i)
    {
        auto& row = cfg.channel[i];
        row.delay = 0;
        row.gain = 1;
        for (int k = 0; k < 3; ++k) row.filter[k] = {};
        for (int k = 3; k < Cal::sections; ++k)
        {
            auto s = row.filter[k];
            check (std::abs (s.b2) < s.b0 && std::abs (s.b1) < s.b0+s.b2, "EQ zeros");
        }
    }
    configure (proc, cfg, false);
    std::vector<float> x (4096*cfg.channels);
    std::fill_n (x.begin()+512*cfg.channels, cfg.channels, 1.f);
    process (proc, x.data(), x.data(), 4096);
    for (int i = 0; i < 512*cfg.channels; ++i) check (x[i] == 0, "pre-ringing");
    for (int c = 0; c < cfg.channels; ++c)
    {
        const float peak = x[512*cfg.channels+c];
        check (peak > 0, "missing impulse");
        for (int i = 513; i < 4096; ++i) check (std::abs (x[i*cfg.channels+c]) < peak, "late EQ peak");
    }
}

void layout (int n)
{
    constexpr int taps = 2048, seats = 3, repeats = 4;
    std::vector<double> ir (repeats*seats*n*taps), probes (n*2);
    for (int c = 0; c < n; ++c)
    {
        probes[2*c] = 1;
        for (int r = 0; r < repeats; ++r)
            for (int s = 0; s < seats; ++s)
            {
                double* x = ir.data() + ((r*seats+s)*n+c)*taps;
                const int t = 170+27*c+s;
                const double gain = (c%2 ? -1 : 1) / (1+0.05*c);
                x[t] = gain*0.75;
                x[t+1] = gain*0.25;
                x[t+192+c] = 0.12*gain;
                x[132] = r%2 ? 2 : -2; // only synchronous averaging removes this peak
            }
    }
    Cal::Measurement m{ir.data(), probes.data(), 48000, repeats, seats, n, taps, 2};
    Cal::Result result{};
    check (Cal::solve (m, result) == Cal::Status::ok, "solve");
    check (result.crossoverHz >= 60 && result.crossoverHz <= 120 && result.worstCancellationDb <= 1,
           "crossover");
    for (int c = 0; c < n; ++c)
        check (std::abs (result.reference[c].samples - (170.25+27*c)) <= 2.4 &&
               result.reference[c].polarity == (c%2 ? -1 : 1), "measured arrival");

    Processor proc;
    auto cfg = result.profile;
    float sample[Cal::maxChannels]{};
    watching = true;
    check (!proc.setConfig (cfg) && !proc.prepare (44100, n) && !proc.prepare (48000, 13)
           && proc.prepare (48000, n) && !proc.process (sample, sample, 1), "unconfigured");
    check (proc.setConfig (cfg), "valid profile");
    auto bad = cfg;
    bad.channel[n-1].filter[6].a2 = 1;
    check (!proc.setConfig (bad), "unstable");
    bad = cfg;
    bad.channel[0].delay = std::numeric_limits<double>::quiet_NaN();
    check (!proc.setConfig (bad) && !proc.process (nullptr, sample, 1), "bad input");
    watching = false;
    compare (proc, cfg);
    checkEq (proc, cfg);
    configure (proc, cfg);
    if (n == 12) benchmark (proc, n, false);
    if (n == 3)
    {
        for (int r = 0; r < repeats; ++r)
            for (int i = 0; i < taps; ++i) ir[((r*seats+1)*n)*taps+i] *= -1;
        check (Cal::solve (m, result) == Cal::Status::polarityMismatch && !result.profile.channels,
               "seat disagreement");
        ir[0] = std::numeric_limits<double>::quiet_NaN();
        check (Cal::solve (m, result) == Cal::Status::invalidInput, "nonfinite");
        std::fill (ir.begin(), ir.end(), 0.0);
        check (Cal::solve (m, result) == Cal::Status::ambiguousArrival, "silence");
        // A severe inverted early sub reflection makes every crossover unsafe.
        for (int j = 0; j < repeats*seats*n; ++j)
        {
            ir[j*taps+200] = 1;
            if (j%n == n-1) ir[j*taps+208] = -2;
        }
        check (Cal::solve (m, result) == Cal::Status::excessCancellation && !result.profile.channels,
               "unsafe cancellation");
        m.probeTaps = 721;
        check (Cal::solve (m, result) == Cal::Status::invalidInput, "probe");
    }
}

// Optional bridge for the research WAV/guardrail harness. Run in a scratch
// directory with listen_test.render's in.bin (44 doubles/channel, then f32).
void render (int n, bool split, bool bench)
{
    static_assert (sizeof (Cal::Channel) == 44*sizeof (double));
    check (n >= 2 && n <= 12, "channels");
    FILE *in = nullptr, *out = nullptr;
#ifdef _MSC_VER
    fopen_s (&in, "in.bin", "rb");
    fopen_s (&out, "out.bin", "wb");
#else
    in = std::fopen ("in.bin", "rb");
    out = std::fopen ("out.bin", "wb");
#endif
    Cal::Profile cfg{};
    cfg.channels = n;
    check (in && out && std::fread (cfg.channel.data(), sizeof (Cal::Channel), n, in) == size_t (n),
           "read config");
    Processor proc;
    configure (proc, cfg, split);
    float x[block*Cal::maxChannels], y[block*Cal::maxChannels];
    while (const size_t frames = std::fread (x, sizeof (float)*n, block, in))
    {
        process (proc, x, y, int (frames));
        check (std::fwrite (y, sizeof (float)*n, frames, out) == frames, "render");
    }
    check (!std::ferror (in) && !std::fclose (in) && !std::fclose (out), "render IO");
    if (bench) benchmark (proc, n, true);
    std::printf ("{\"new\":%u,\"bytes\":%zu,\"x64\":%d}\n", allocations, sizeof (proc), int (sizeof (void*)==8));
}

// Binary stdin for independent fixtures. --arrival reads rows of 1600 IR +
// 256 probe doubles. --solve N reads trials.room(N)'s first five IR seats
// (12000 taps) then N probes (256 taps) and writes the research profile.
void fixture (int n)
{
#ifdef _MSC_VER
    _setmode (_fileno (stdin), _O_BINARY);
#endif
    if (n == 0)
    {
        double x[1856];
        while (std::fread (x, sizeof (double), 1856, stdin) == 1856)
        {
            Cal::Arrival a{};
            check (Cal::estimateArrival (x, 1600, x+1600, 256, a), "fixture arrival");
            std::printf ("%.15g %d\n", a.samples, a.polarity);
        }
        return;
    }
    check (n == 3 || n == 6 || n == 12, "fixture layout");
    std::vector<double> data ((5*12000+256)*n);
    check (std::fread (data.data(), sizeof (double), data.size(), stdin) == data.size(), "fixture");
    Cal::Result result{};
    const Cal::Measurement m{ data.data(), data.data()+5*12000*n, 48000, 1, 5, n, 12000, 256 };
    check (Cal::solve (m, result) == Cal::Status::ok, "fixture solve");
    std::fprintf (stderr, "%dch %dHz %.3fms fit dip %.6f dB\n",
                  n, result.crossoverHz, result.allPassMs, result.worstCancellationDb);
#ifdef _MSC_VER
    _setmode (_fileno (stdout), _O_BINARY);
#endif
    check (std::fwrite (result.profile.channel.data(), sizeof (Cal::Channel), n, stdout) == size_t (n),
           "profile output");
}
} // namespace

int main (int argc, char** argv)
{
#ifdef _MSC_VER
    _mm_setcsr (_mm_getcsr() | 0x8040u);
#endif
    if (argc == 4) render (std::atoi (argv[1]), std::atoi (argv[2]) != 0, std::atoi (argv[3]) != 0);
    else if (argc == 3 && !std::strcmp (argv[1], "--solve")) fixture (std::atoi (argv[2]));
    else if (argc == 2 && !std::strcmp (argv[1], "--arrival")) fixture (0);
    else
    {
        check (argc == 1, "arguments");
        timingTest();
        for (const int n : {3,6,12}) layout (n);
        std::printf ("PASS EQ pre-samples=0 new=%u\n", allocations);
    }
    check (!allocations, "RT allocation");
}
