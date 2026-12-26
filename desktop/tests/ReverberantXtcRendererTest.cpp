// Build with ReverberantXtcRenderer.cpp, MSVC x64 /EHsc /std:c++17 /O2 /W4 /WX.
// No arguments: self-contained contract tests and 144,000-block benchmark.
// Optional: test.exe input.bin output.bin actual.bin rt.csv
// First two paths are a research BENCH input and reference output (12,000
// blocks per room/filter). Last two receive product floats and measurements.
#include "../src/core/AdaptiveXtc/ReverberantXtcRenderer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <thread>
#ifdef _MSC_VER
#include <malloc.h>
#endif

namespace
{
thread_local bool watching = false;
std::atomic<unsigned> allocations {0};
}

void* operator new(std::size_t n)
{
    if (watching) ++allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void* operator new(std::size_t n, std::align_val_t a)
{
    if (watching) ++allocations;
    const auto alignment = std::size_t(a);
#ifdef _MSC_VER
    void* p = _aligned_malloc(n ? n : 1, alignment);
#else
    void* p = std::aligned_alloc(alignment, ((n ? n : 1) + alignment - 1) / alignment * alignment);
#endif
    if (p) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n, std::align_val_t a) { return ::operator new(n, a); }
void operator delete(void* p, std::align_val_t) noexcept
{
#ifdef _MSC_VER
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p, std::align_val_t a) noexcept { ::operator delete(p, a); }
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept { ::operator delete(p, a); }
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept { ::operator delete(p, a); }

namespace
{
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d failed: %s\n", __LINE__, #expr); std::exit(1); } } while (false)
using DSP = xtc::adaptive::ReverberantXtcRenderer;
using Bank = DSP::Bank;
using Matrix = std::array<float, DSP::taps * 4>;
constexpr int B = DSP::block, D = DSP::delay, I = DSP::interval;
constexpr int blocks = 12000, total = 12 * blocks;
using Audio = float[blocks][2][B];
Audio input, expected, actual;
double elapsed[total];
unsigned news[total];

Bank diagonal(float gain)
{
    Matrix h {};
    h[4 * D] = h[4 * D + 3] = gain;
    return Bank::certify(h.data(), h.size());
}

void certification()
{
    Matrix h {};
    CHECK(!Bank::certify(nullptr, h.size()));
    CHECK(!Bank::certify(h.data(), h.size()));
    CHECK(diagonal(1.319f) && !diagonal(1.321f));
    h[4 * D] = 1;
    CHECK(!Bank::certify(h.data(), h.size() - 1));
    h[4 * D - 1] = std::numeric_limits<float>::denorm_min();
    CHECK(!Bank::certify(h.data(), h.size()));
    h[4 * D - 1] = 0;
    h.back() = std::numeric_limits<float>::infinity();
    CHECK(!Bank::certify(h.data(), h.size()));
    h.back() = std::numeric_limits<float>::quiet_NaN();
    CHECK(!Bank::certify(h.data(), h.size()));
    h.back() = 0;
    h[4 * D + 1] = 1; // A single speaker sums both inputs, sigma = sqrt(2).
    CHECK(!Bank::certify(h.data(), h.size()));
    h[4 * D + 1] = 0;
    h[4 * (D + 1)] = -0.4f; // DC passes, Nyquist fails.
    CHECK(!Bank::certify(h.data(), h.size()));
}

void switching()
{
    DSP dsp;
    const auto a = diagonal(1), b = diagonal(0.25f), c = diagonal(0.5f);
    std::array<float, 3 * I> l, r;
    l.fill(1);
    r.fill(-1);
    watching = true;
    CHECK(!dsp.setConfig(a));
    CHECK(!dsp.prepare(44100) && !dsp.prepare(48000, 0));
    CHECK(dsp.prepare(48000, 2 * I) && dsp.latencySamples() == D);
    auto run = [&](int pos, int n) {
        return dsp.process(l.data() + pos, r.data() + pos, l.data() + pos, r.data() + pos, n);
    };
    CHECK(!run(0, B) && !run(0, 0) && !run(0, 2 * I + 1));
    CHECK(dsp.setConfig(a));
    CHECK(!dsp.process(nullptr, r.data(), l.data(), r.data()));
    CHECK(!dsp.process(l.data(), r.data(), l.data(), l.data()));
    CHECK(l.front() == 1 && r.front() == -1);
    CHECK(run(0, 17));
    CHECK(dsp.setConfig(c) && dsp.setConfig(b) && !dsp.setConfig({}));
    CHECK(run(17, I + 13)); // cross an 8 ms boundary in a split block
    CHECK(dsp.setConfig(c));
    CHECK(run(I + 30, 2 * I - 30));
    for (int j = 0; j < 3 * I; ++j)
    {
        const double w = 0.5 - 0.5 * std::cos(3.141592653589793 * (j % I) / (I - 1));
        const double gain = j < D ? 0 : j < I ? 1 : j < 2 * I ? 1 - 0.75 * w : 0.25 + 0.25 * w;
        CHECK(std::abs(l[j] - gain) < 1e-6 && r[j] == -l[j]);
    }

    CHECK(dsp.setConfig(b) && run(0, B));
    CHECK(dsp.setConfig(a));
    dsp.reset();
    l.fill(1);
    r.fill(-1);
    CHECK(run(0, I));
    CHECK(l[D - 1] == 0 && l[D] == 1 && r[D] == -1);
    CHECK(dsp.prepare(48000) && !run(0, B));
    watching = false;
}

void concurrentPublication()
{
    DSP dsp;
    const auto a = diagonal(1), b = diagonal(0.25f);
    CHECK(dsp.prepare(48000) && dsp.setConfig(a));
    std::atomic<bool> ready {false}, stop {false};
    std::thread producer([&] {
        watching = true;
        CHECK(dsp.setConfig(b));
        ready = true;
        do { CHECK(dsp.setConfig(b) && dsp.setConfig(a)); } while (!stop.load());
        watching = false;
    });
    std::array<float, B> x, l, r;
    x.fill(1);
    while (!ready.load()) std::this_thread::yield();
    watching = true;
    for (int n = 0; n < 12000; ++n)
    {
        CHECK(dsp.process(x.data(), x.data(), l.data(), r.data()));
        for (int j = 0; j < B; ++j)
            CHECK(l[j] == r[j] && (n < 2 ? l[j] == 0 : l[j] >= 0.25f && l[j] <= 1));
    }
    watching = false;
    stop = true;
    producer.join();
}

bool measure(const Bank& a, const Bank& b, int count, const char* csv)
{
    using Clock = std::chrono::steady_clock;
    DSP dsp;
    CHECK(a && a.driveBound() <= DSP::driveLimit);
    // The test stores every output block for comparison. Commit those pages
    // before timing, as a host would do with its reusable audio buffers.
    std::memset(actual, 0, sizeof actual);
    watching = true;
    CHECK(dsp.prepare(48000, B) && dsp.setConfig(a));
    dsp.reset();
    CHECK(allocations.load() == 0);
    for (int n = 0; n < count; ++n)
    {
        const int j = n % blocks;
        const auto before = allocations.load();
        const auto start = Clock::now();
        if (b && n && n % 60 == 0) CHECK(dsp.setConfig(n % 120 ? b : a));
        CHECK(dsp.process(input[j][0], input[j][1], actual[j][0], actual[j][1]));
        const auto end = Clock::now();
        news[n] = allocations.load() - before;
        elapsed[n] = std::chrono::duration<double, std::micro>(end - start).count();
    }
    watching = false;
    CHECK(allocations.load() == 0);
    if (csv)
    {
        std::ofstream log(csv);
        log << "us,new\n";
        for (int n = 0; n < count; ++n) log << elapsed[n] << ',' << news[n] << '\n';
        log.close();
        CHECK(log);
    }
    std::sort(elapsed, elapsed + count);
    const double index = 0.999 * (count - 1);
    const int lower = int(index);
    const double p999 = elapsed[lower] + (index - lower) * (elapsed[lower + 1] - elapsed[lower]);
    std::printf("blocks=%d driveBound=%.8f new=%u p99.9=%.3f us max=%.3f us\n",
                count, a.driveBound(), allocations.load(), p999, elapsed[count - 1]);
    return p999 <= 30 && elapsed[count - 1] < 1e6 * B / 48000;
}

void parity(char** args)
{
    Matrix h;
    std::ifstream in(args[1], std::ios::binary), ref(args[2], std::ios::binary);
    CHECK(in.read(reinterpret_cast<char*>(input), sizeof input));
    CHECK(in.read(reinterpret_cast<char*>(h.data()), sizeof h) && in.peek() == EOF);
    CHECK(ref.read(reinterpret_cast<char*>(expected), sizeof expected) && ref.peek() == EOF);
    const bool withinBudget = measure(Bank::certify(h.data(), h.size()), {}, blocks, args[4]);
    CHECK(std::memcmp(expected, actual, sizeof actual) == 0);
    for (int n = 0; n < blocks; ++n)
        for (const auto& channel : actual[n])
            for (float x : channel) CHECK(std::isfinite(x) && (n >= D / B || x == 0));
    std::ofstream out(args[3], std::ios::binary);
    out.write(reinterpret_cast<const char*>(actual), sizeof actual);
    out.close();
    CHECK(out);
    std::puts("Research parity: bit exact");
    CHECK(withinBudget);
}

void standalone()
{
    certification();
    switching();
    concurrentPublication();
    Matrix h {};
    h[4 * D] = h[4 * D + 3] = 0.91f;
    for (int k = D + 1; k < DSP::taps; ++k)
        for (int j = 0; j < 4; ++j)
            h[4 * k + j] = float(0.0002 * std::sin(1.7 * k + j));
    const auto a = Bank::certify(h.data(), h.size());
    h[4 * D + 3] = 0.72f;
    const auto b = Bank::certify(h.data(), h.size());
    CHECK(a && b);
    unsigned state = 49;
    for (auto& frame : input)
        for (auto& channel : frame)
            for (float& x : channel)
            {
                state = 1664525U * state + 1013904223U;
                x = float(state >> 8) / 16777216.0f - 0.5f;
            }

    // Independent sample-by-sample convolution including the very last tap.
    DSP dsp;
    CHECK(dsp.prepare(48000) && dsp.setConfig(b));
    for (int n = 0; n < 12; ++n)
    {
        CHECK(dsp.process(input[n][0], input[n][1], actual[n][0], actual[n][1]));
        for (int s = 0; s < 2; ++s)
            for (int j = 0; j < B; ++j)
            {
                float y = 0;
                for (int i = 0; i < 2; ++i)
                    for (int k = D; k < DSP::taps; ++k)
                    {
                        const int pos = n * B + j - k;
                        if (pos >= 0)
                            y = std::fma(input[pos / B][i][pos % B], h[4 * k + 2 * s + i], y);
                    }
                CHECK(y == actual[n][s][j]);
            }
    }
    CHECK(measure(a, b, total, nullptr));
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 1) standalone();
    else if (argc == 5) parity(argv);
    else return 2;
    std::puts("ReverberantXtcRenderer PASS");
}
