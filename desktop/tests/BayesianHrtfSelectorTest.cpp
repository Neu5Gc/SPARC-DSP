// Standalone x64: cl /std:c++17 /O2 /EHsc BayesianHrtfSelectorTest.cpp
//                    ../src/core/Spatialization/BayesianHrtfSelector.cpp
// No arguments: synthetic checks. Full replay: pass bench.bin and trace.csv
// from the research harness (or a Python policy trace in the same format).
// Optional third input: float64 dB spectra [5 directions][2 ears][N][257].
// A final --print-taps prints unquantized filters for offline audio checks.
// Keep all evaluation data outside the public tree.
//
// To rebuild the inputs in an empty scratch directory (absolute Path d),
// use the local hrtf-60s-selector research environment with python -B:
//   from export import *
//   l = read()
//   data, decision, arrays = build(l)
//   with (d/'bench.bin').open('wb') as f:
//       for x in (*arrays, inputs(data['nodes'][340]['ir']), pulse().astype('f')/32768):
//           x.tofile(f)
//   l[:,:5].transpose(1,2,0,3).astype('<f8').tofile(d/'spectra.bin')
//   with (d/'python.csv').open('w') as f:
//       for i in range(2048):
//           path, j = divmod(i, 8)
//           q, ids, w = decision[(1 << (j+1)) - 1 + (path >> (7-j))]
//           print(path, j, q, *(v for pair in zip(ids,w) for v in pair), sep=',', file=f)
// Run the research C++ harness built with /DWAVE4_TEST in d for trace.csv.
// Replay once with each CSV. The reference tolerance is 1e-12 for weights.
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "../src/core/Spatialization/BayesianHrtfSelector.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#ifdef _MSC_VER
#include <malloc.h>
#endif

static std::size_t allocations = 0;
void* operator new(std::size_t n)
{
    ++allocations;
    if (auto* p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

void* operator new(std::size_t n, std::align_val_t a)
{
    ++allocations;
    const auto alignment = static_cast<std::size_t>(a);
#ifdef _MSC_VER
    auto* p = _aligned_malloc(n ? n : 1, alignment);
#else
    auto* p = std::aligned_alloc(alignment, ((n ? n : 1) + alignment - 1) / alignment * alignment);
#endif
    if (p)
        return p;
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
using Selector = xtc::spatial::BayesianHrtfSelector;
using Clock = std::chrono::steady_clock;
static_assert(sizeof(void*) == 8, "Build the x64 test");

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (false)

void synthetic()
{
    const auto before = allocations;
    Selector s;
    Selector::Catalog catalog;
    Selector::Features features[4] {{1}, {-1}, {1}, {-1}};
    Selector::Pair pairs[2] {{0, 1}, {2, 3}};
    double likelihood[] {0.8, 0.8, 0.2, 0.2, 0.7, 0.3, 0.7, 0.3};
    double entropy[8], p[4];
    CHECK(s.ask() == -1 && !s.answer(false) && !s.result().count);
    CHECK(!s.prepare(catalog, p, 4));
    auto prepare = [&] { return catalog.prepare(features, 4, pairs, 2, likelihood, entropy, 8); };
    pairs[1][1] = 2;
    CHECK(!prepare());
    pairs[1][1] = 3;
    likelihood[0] = std::numeric_limits<double>::quiet_NaN();
    CHECK(!prepare());
    likelihood[0] = 0.8;
    CHECK(!catalog.prepare(features, 4, pairs, 2, likelihood, entropy, 7));
    CHECK(prepare() && !s.prepare(catalog, p, 3) && s.prepare(catalog, p, 4));
    CHECK(s.result().count == 4 && s.result().ids[3] == 3 && s.result(0).count == 0);
    // Pair 0 has more information, pair 1 better separates the features.
    CHECK(s.ask() == 1 && s.pendingPair() == pairs[1]);
    s.setConfig(false);
    CHECK(!s.answer(true) && s.ask() == 0 && s.answer(false));
    CHECK(s.result(1).ids[0] == 2 && s.result(1).weights[0] == 1);
    CHECK(s.ask() == 1 && s.answer(true) && !s.answer(false));
    CHECK(s.answered() == 2 && s.ask() == -1 && std::abs(p[2] - 0.56) < 1e-14);
    s.setConfig(true);
    CHECK(s.answered() == 0 && p[2] == 0.25 && s.ask() == 1);
    s.reset();
    CHECK(!s.answer(true) && s.ask() == 1);
    CHECK(!s.prepare(catalog, nullptr, 4) && s.ask() == -1);

    // Two different gains blend to unity in dB. Recover the causal
    // minimum-phase filter 1 - 0.5 z^-1 from its magnitude alone.
    Selector::Spectrum db[2];
    for (int i = 0; i <= Selector::taps / 2; ++i)
    {
        const double v = 10 * std::log10(1.25 - std::cos(6.283185307179586 * i / Selector::taps));
        db[0][i] = v + 6;
        db[1][i] = v - 2;
    }
    Selector::Impulse ir;
    Selector::Recommendation r {2, {0, 1}, {0.25, 0.75}};
    CHECK(Selector::blendMinimumPhase(r, db, 2, ir, false));
    for (int i = 0; i < Selector::taps; ++i)
        CHECK(std::abs(ir[i] - (i == 0 ? 1.0 : i == 1 ? -0.5 : 0.0)) < 1e-12);
    r.ids[1] = 2;
    CHECK(!Selector::blendMinimumPhase(r, db, 2, ir));
    r.ids[1] = 1;
    db[1][0] = std::numeric_limits<double>::infinity();
    CHECK(!Selector::blendMinimumPhase(r, db, 2, ir));
    CHECK(allocations == before);
}

void largerCatalog()
{
    constexpr int profiles = 513, questions = 257;
    static Selector::Features features[profiles] {};
    static Selector::Pair pairs[questions];
    static double likelihood[profiles * questions], entropy[profiles * questions];
    double p[profiles];
    for (int q = 0; q < questions; ++q)
        pairs[q] = {q, profiles - 1};
    std::fill_n(likelihood, profiles * questions, 0.5);
    likelihood[profiles * questions - 1] = 0.8;
    Selector::Catalog catalog;
    Selector s;
    const auto before = allocations;
    CHECK(catalog.prepare(features, profiles, pairs, questions, likelihood, entropy, profiles * questions));
    CHECK(s.prepare(catalog, p, profiles));
    CHECK(s.ask() == questions - 1 && s.answer(true));
    CHECK(s.result().ids[0] == profiles - 1 && s.ask() == 0);
    CHECK(allocations == before);
}

// These sizes describe the external research fixture only.
constexpr int n = 149, m = 256, steps = 256 * 8;
constexpr std::size_t sessionBytes = sizeof(Selector) + n * sizeof(double);
static_assert(sessionBytes <= 4096);
using Filters = std::array<Selector::Impulse, 10>;

void compareFilters(const char* input, const Selector::Recommendation& r, std::FILE* bench,
                    bool printTaps)
{
    auto* file = std::fopen(input, "rb");
    CHECK(file);
    static Selector::Spectrum db[n];
    Filters filters;
    double peak = 0;
    for (auto& ir : filters)
    {
        CHECK(std::fread(db, sizeof(db), 1, file) == 1);
        const auto before = allocations;
        CHECK(Selector::blendMinimumPhase(r, db, n, ir));
        CHECK(allocations == before);
        for (double v : ir)
            peak = std::max(peak, std::abs(v));
    }
    CHECK(std::fgetc(file) == EOF && peak > 0);
    std::fclose(file);
    for (const auto& ir : filters)
        for (double v : ir)
        {
            float expected;
            CHECK(std::fread(&expected, sizeof(expected), 1, bench) == 1);
            CHECK(std::nearbyint(v * (30000 / peak)) / 32768 == expected);
            if (printTaps)
                std::printf("%.17g\n", v);
        }
}

void replay(const char* input, const char* reference, const char* spectra, bool printTaps)
{
    static Selector::Features features[n];
    static Selector::Pair pairs[m];
    static double likelihood[m * n], entropy[m * n];
    auto* bench = std::fopen(input, "rb");
    auto* trace = std::fopen(reference, "r");
    CHECK(bench && trace);
    CHECK(std::fread(features, sizeof(features), 1, bench) == 1);
    CHECK(std::fread(likelihood, sizeof(likelihood), 1, bench) == 1);
    CHECK(std::fread(pairs, sizeof(pairs), 1, bench) == 1);

    Selector::Catalog catalog;
    Selector s;
    double p[n], times[steps], maxError = 0;
    Selector::Recommendation alternating;
    const auto before = allocations;
    CHECK(catalog.prepare(features, n, pairs, m, likelihood, entropy, m * n));
    CHECK(s.prepare(catalog, p, n));
    for (int path = 0; path < 256; ++path)
    {
        s.reset();
        for (int j = 0; j < 8; ++j)
        {
            const auto start = Clock::now();
            const int q = s.ask();
            CHECK(q >= 0 && q < m && q == s.ask() && s.pendingPair() == pairs[q]);
            CHECK(s.answer((path & (128 >> j)) == 0));
            const auto r = s.result();
            times[path * 8 + j] = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
            if (path == 0x55 && j == 7)
                alternating = r;

            int a, b, expected;
            CHECK(std::fscanf(trace, "%d,%d,%d", &a, &b, &expected) == 3);
            CHECK(a == path && b == j && expected == q && r.count == 8);
            for (int k = 0; k < 8; ++k)
            {
                double w;
                CHECK(std::fscanf(trace, ",%d,%lf", &expected, &w) == 2);
                CHECK(r.ids[k] == expected && std::abs(r.weights[k] - w) < 1e-12);
                maxError = std::max(maxError, std::abs(r.weights[k] - w));
            }
        }
        CHECK(s.ask() == -1 && !s.answer(true));
    }
    const auto calls = allocations - before;
    char extra;
    CHECK(std::fscanf(trace, " %c", &extra) == EOF);
    std::fclose(trace);
    if (spectra)
        compareFilters(spectra, alternating, bench, printTaps);
    std::fclose(bench);
    std::sort(times, times + steps);
    const double p99 = times[(steps * 99 + 99) / 100 - 1];
    std::printf("{\"steps\":%d,\"session_bytes\":%zu,\"new\":%zu,\"p99_us\":%.3f,"
                "\"budget_us\":150,\"max_weight_error\":%.17g,\"filters_checked\":%d}\n",
                steps, sessionBytes, calls, p99, maxError, spectra ? 10 : 0);
    CHECK(calls == 0 && p99 <= 150);
}
}

int main(int argc, char** argv)
{
    synthetic();
    largerCatalog();
    if (argc == 1)
        std::puts("Synthetic checks PASS. For research replay supply bench.bin trace.csv [spectra.bin [--print-taps]].");
    else
    {
        CHECK(argc == 3 || argc == 4 || (argc == 5 && std::strcmp(argv[4], "--print-taps") == 0));
        replay(argv[1], argv[2], argc >= 4 ? argv[3] : nullptr, argc == 5);
    }
}
