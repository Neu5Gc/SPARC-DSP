#include "AnchorXtcRenderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#ifdef _DEBUG
#include <crtdbg.h>
#endif

#ifndef _M_X64
#error Run the standalone test with MSVC x64
#endif

using Renderer = xtc::adaptive::AnchorXtcRenderer;
static unsigned newCalls, crtCalls;
static bool watching;
void* operator new (std::size_t n)
{
    if (watching) ++newCalls;
    if (auto* p = std::malloc (n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n) { return ::operator new (n); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

#ifdef _DEBUG
static int __cdecl hook (int op, void*, std::size_t, int, long, const unsigned char*, int)
{
    if (watching && (op == _HOOK_ALLOC || op == _HOOK_REALLOC)) ++crtCalls;
    return 1;
}
#endif

#define CHECK(expr) do { if (!(expr)) { std::printf ("failed line %d: %s\n", __LINE__, #expr); std::exit (1); } } while (false)

namespace
{
Renderer renderer;
Renderer::Filter bank[13*6*5];
float x[2][512], y[3][512];
const float* input[] { x[0], x[1] };
float* output[] { y[0], y[1], y[2] };

void checkNonFinite()
{
    const float axis[] { 0, 1 };
    const Renderer::Bank view { bank, 4, { axis, 2 }, { axis, 2 } };
    bank[3].z[2][1][767] = std::numeric_limits<float>::quiet_NaN();
    CHECK (! renderer.prepare (view));
    bank[3] = {};
    bank[0].z[1][1][0] = 1;
    CHECK (renderer.prepare (view) && renderer.setConfig ({}));
    CHECK (renderer.process (input, output, 512));
    x[0][0] = std::numeric_limits<float>::infinity();
    x[1][1] = .25f;
    CHECK (renderer.process (input, output, 512));
    for (int i = 0; i < 512; ++i)
    {
        CHECK (y[0][i] == 0);
        CHECK (y[1][i] == (i == 97 ? .25f : 0.f));
        CHECK (y[2][i] == (i == 201 ? .25f : 0.f));
    }
    x[0][0] = x[1][1] = 0;
    bank[0] = {};
}

void checkOriginalGrid()
{
    const float pos[] { 0, 5, 15, 30, 50, 80 }, rot[] { 0, .6f, 4, 8, 12 };
    const Renderer::Bank view { bank, 30, { pos, 6 }, { rot, 5 } };
    for (int i = 0; i < 30; ++i) bank[i].z[0][1][767] = float (i);
    Renderer::Config cfg;
    cfg.sigma_pos_mm = 65;
    cfg.sigma_rot_deg = 10;
    cfg.delaySamples[0] = 144;
    watching = true;
    CHECK (renderer.prepare (view));
    CHECK (renderer.setConfig (cfg));
    x[1][0] = 1;
    CHECK (renderer.process (input, output, 512));
    x[1][0] = 0;
    cfg.delaySamples[0] = 143.5f;
    CHECK (renderer.setConfig (cfg));
    CHECK (renderer.process (input, output, 512));
    // Mean of corners 23,24,28,29 at delay 767+143.5. Cubic half-sample weights.
    for (int i = 0; i < 512; ++i)
    {
        const int t = 512+i;
        const int weight = t == 910 || t == 911 ? 9 : t == 909 || t == 912 ? -1 : 0;
        CHECK (std::abs (y[0][i]-26.f*weight/16) < 1e-5f);
    }
    watching = false;
    for (int i = 0; i < 30; ++i) bank[i].z[0][1][767] = 0;
}

void checkDelaySweep()
{
    const float axis[] { 0, 1, 2, 3 };
    const Renderer::Bank view { bank, 16, { axis, 4 }, { axis, 4 } };
    bank[0].z[1][1][0] = 1;
    Renderer::Config cfg;
    cfg.delaySamples[1] = 48;
    watching = true;
    CHECK (renderer.prepare (view, 96000));
    CHECK (renderer.setConfig (cfg));
    for (int part = 0; part < 2; ++part)
    {
        for (int i = 0; i < 384; ++i) x[1][i] = float (part*384+i-768)/1024;
        CHECK (renderer.process (input, output, 384));
    }
    cfg.delaySamples[1] = 144;
    CHECK (renderer.setConfig (cfg));
    for (int part = 0; part < 2; ++part)
    {
        for (int i = 0; i < 384; ++i) x[1][i] = float (part*384+i)/1024;
        CHECK (renderer.process (input, output, 384));
        for (int i = 0; i < 384; ++i)
        {
            const int n = part*384+i;
            CHECK (std::abs (y[1][i]-(n-48-96.0*n/767)/1024) < 1e-6);
        }
    }
    watching = false;
    bank[0].z[1][1][0] = 0;
}

void run (int cells)
{
    const float pos[] { 0, 5, 15, 80 }, rot[] { 0, .6f, 4, 12 };
    const Renderer::Bank view { bank, std::size_t (cells*16), { pos, 4 }, { rot, 4 } };
    for (int n = 0; n < cells*16; ++n)
        bank[n].z[1][0][0] = (n/16 == 0 ? 1.f : -1.f) * float (1 + (n%16/4)*(n%4));
    std::fill_n (x[0], 512, 1.f);
    std::fill_n (x[1], 512, -.5f);
    Renderer::Config cfg;
    cfg.sigma_pos_mm = 7.5f;
    cfg.sigma_rot_deg = 2.3f;
    constexpr float expected = 1 + 1.25f * 1.5f;
    watching = true;
    CHECK (renderer.prepare (view));
    renderer.reset();
    CHECK (renderer.setConfig (cfg));
    CHECK (renderer.process (input, output, 512));
    CHECK (std::abs (y[1][511]-expected) < 1e-5f);
    cfg.cell = cells-1;
    CHECK (renderer.setConfig (cfg));
    float last = expected, peak = 0;
    int n = 0;
    for (int count : { 77, 128, 179 })
    {
        CHECK (renderer.process (input, output, count));
        for (int i = 0; i < count; ++i, ++n)
        {
            CHECK (std::abs (y[1][i]-expected*std::cos (3.141592653589793*n/383)) < 2e-5);
            peak = std::max (peak, std::abs (y[1][i]-last));
            last = y[1][i];
            CHECK (y[0][i] == 1 && y[2][i] == -.5f);
        }
    }
    CHECK (peak < .009f*expected);
    cfg.cell = 0;
    CHECK (renderer.setConfig (cfg) && renderer.process (input, output, 128));
    last = y[1][127];
    cfg.sigma_pos_mm = 80;
    cfg.sigma_rot_deg = 12;
    CHECK (renderer.setConfig (cfg) && renderer.process (input, output, 384));
    for (int i = 0; i < 384; ++i)
        CHECK (std::abs (y[1][i]-last*.5*(1+std::cos (3.141592653589793*i/383))) < 2e-5);
    CHECK (y[1][383] == 0);
    for (int i = 0; i < 512; ++i)
    {
        x[0][i] = float (i%31-15)/16;
        x[1][i] = float (i%41-20)/32;
    }
    CHECK (renderer.process (input, output, 512));
    CHECK (renderer.latencySamples() == 200);
    for (int i = 200; i < 512; ++i)
        CHECK (y[0][i] == x[0][i-200] && y[2][i] == x[1][i-200] && y[1][i] == 0);
    cfg.cell = cells;
    CHECK (! renderer.setConfig (cfg));
    watching = false;

    // Full dense 2 -> 3 FIRs, continuously alternating poses every 8 ms.
    for (int f = 0; f < cells*16; ++f)
        for (auto& speaker : bank[f].z)
            for (auto& channel : speaker)
                for (int k = 0; k < Renderer::taps; ++k)
                    channel[k] = float ((f+k*17)%101-50)*.0001f;
    using Clock = std::chrono::steady_clock;
    double us = 0, checksum = 0;
    cfg = {};
    constexpr int iterations = 6000;
    for (int it = -60; it < iterations; ++it)
    {
        const bool odd = (it+60)/3%2 != 0;
        cfg.cell = odd ? cells-1 : 0;
        cfg.sigma_pos_mm = odd ? 10.f : 3.f;
        cfg.sigma_rot_deg = odd ? 2.f : .3f;
        cfg.delaySamples = odd ? std::array<float,3> { 48, 96, 144 }
                               : std::array<float,3> { 61.5f, 90.25f, 132 };
        watching = true;
        const auto start = Clock::now();
        CHECK (renderer.setConfig (cfg) && renderer.process (input, output, 128));
        const auto end = Clock::now();
        watching = false;
        if (it >= 0) us += std::chrono::duration<double, std::micro> (end-start).count();
        checksum += y[1][(it+60) & 127]*y[1][(it+60) & 127];
    }
    CHECK (checksum > 0 && std::isfinite (checksum));
    std::printf ("%d cells peakStep/fullStep=%.6f mean=%.3f us new=%u ", cells, peak/(2*expected), us/iterations, newCalls);
#ifdef _DEBUG
    std::printf ("CRT=%u (hook)\n", crtCalls);
#else
    std::puts ("Release");
    CHECK (us/iterations < 80);
#endif
    CHECK (newCalls == 0 && crtCalls == 0);
    for (int i = 0; i < cells*16; ++i) bank[i] = {};
}
}

int main()
{
#ifdef _DEBUG
    const auto previous = _CrtSetAllocHook (hook);
#endif
    // Positive control outside the measured region.
    watching = true;
    void* probe = ::operator new (32);
    watching = false;
    ::operator delete (probe);
    CHECK (newCalls == 1);
#ifdef _DEBUG
    CHECK (crtCalls > 0);
#endif
    newCalls = crtCalls = 0;
    checkNonFinite();
    checkOriginalGrid();
    checkDelaySweep();
    run (5);
    run (13);
#ifdef _DEBUG
    _CrtSetAllocHook (previous);
#endif
}
