#include "RobustPoseTracker.h"
#include "DualPathUpmixer.h"
#include "Fine32DynamicRenderer.h"
#include "AnchorXtcRenderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <malloc.h>
#include <new>
#include <numeric>
#ifdef _DEBUG
#include <crtdbg.h>
#endif

namespace
{
bool watching = false;
int allocations = 0;
#ifdef _DEBUG
int heapCalls = 0;
int __cdecl hook (int op, void*, size_t, int, long, const unsigned char*, int)
{
    if (watching && (op == _HOOK_ALLOC || op == _HOOK_REALLOC)) ++heapCalls;
    return 1;
}
#endif
}

void* operator new (size_t n)
{
    if (watching) ++allocations;
    if (auto p = std::malloc (n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[] (size_t n) { return ::operator new (n); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, size_t) noexcept { std::free (p); }
void operator delete[] (void* p, size_t) noexcept { std::free (p); }
void* operator new (size_t n, std::align_val_t a)
{
    if (watching) ++allocations;
    if (auto p = _aligned_malloc (n ? n : 1, size_t (a))) return p;
    throw std::bad_alloc();
}
void* operator new[] (size_t n, std::align_val_t a) { return ::operator new (n, a); }
void operator delete (void* p, std::align_val_t) noexcept { _aligned_free (p); }
void operator delete[] (void* p, std::align_val_t) noexcept { _aligned_free (p); }
void operator delete (void* p, size_t, std::align_val_t) noexcept { _aligned_free (p); }
void operator delete[] (void* p, size_t, std::align_val_t) noexcept { _aligned_free (p); }

#define CHECK(x) do { if (!(x)) { std::fprintf (stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main()
{
    using namespace xtc::head_tracking;
    using namespace xtc::spatial;
    using Xtc = xtc::adaptive::AnchorXtcRenderer;
    using Clock = std::chrono::steady_clock;
    constexpr int rate = 48000, n = 128, blocks = 12000, fault = blocks - 375;
    constexpr double tau = 6.283185307179586;
    constexpr double angles[] {30, -30, 0, 100, -100};
    SpatialLayout layout;
    for (double a : angles) layout.channels.push_back ({"", "", a, 0});

    // Direction-dependent synthetic HRIRs. No external measurements required.
    auto bank = Fine32PackedBank::create ([tau] (double az, double, Fine32PackedBank::Response& r) {
        for (int ear = 0; ear < 2; ++ear)
        {
            const float side = float (std::sin (az * tau / 360)) * (ear ? -1.f : 1.f);
            r.delay[ear] = 64 - 10 * side;
            r.h[ear][0] = .4f + .1f * side;
            r.h[ear][37] = .05f;
        }
        return true;
    });
    CHECK (bank);
    constexpr float mm[] {0, 65}, deg[] {0, 10};
    Xtc::Filter filters[4] {};
    for (int i = 0; i < 4; ++i)
    {
        const float gain = .2f / (1 + i);
        filters[i].z[0][1][104] = filters[i].z[2][0][104] = -gain;
        filters[i].z[1][0][104] = filters[i].z[1][1][104] = gain;
    }
    RobustPoseTracker tracker;
    DualPathUpmixer up;
    Fine32DynamicRenderer fine[5];
    Xtc xtc;
    tracker.prepare();
    CHECK (up.prepare (rate, layout));
    for (auto& f : fine) CHECK (f.prepare (*bank, rate, n));
    CHECK (xtc.prepare ({filters, 4, {mm, 2}, {deg, 2}}, rate));

    float left[n], right[n], channels[5*n], stereo[2*n], mix[2][n], out[3][n];
    const float* input[] {mix[0], mix[1]};
    float* output[] {out[0], out[1], out[2]};
    float dry[2][Xtc::dryDelay] {}, previous[3] {};
    double energy[3] {}, previousYaw = 0, peakSigma = 0, wet = 0, dryPower = 0;
    int clicks = 0, off = -1, checked = 0;
    unsigned flags = 0;
    RobustPoseInput sensor;
    sensor.imuEnabled = true;
    std::vector<double> times (blocks);
#ifdef _DEBUG
    auto old = _CrtSetAllocHook (hook);
#endif
    watching = true;
    void* probe = ::operator new (16);
    watching = false;
    ::operator delete (probe);
    CHECK (allocations == 1);
    allocations = 0;
#ifdef _DEBUG
    CHECK (heapCalls > 0);
    heapCalls = 0;
#endif
    for (int b = 0; b < blocks; ++b)
    {
        const double t = double (b*n) / rate;
        for (int i = 0; i < n; ++i)
        {
            const double phase = tau * (b*n+i) / rate;
            left[i] = float (.15 * std::sin (317*phase));
            right[i] = float (.13 * std::sin (431*phase));
        }
        // 30 Hz camera and 250 Hz IMU. Lose camera, saturate IMU, then freeze both.
        if (b < fault)
        {
            sensor.cameraSeconds = std::floor (30*t) / 30;
            sensor.camera.yawDegrees = 15 * std::sin (2*sensor.cameraSeconds);
        }
        if (b < fault + 24)
        {
            sensor.imuSeconds = std::floor (250*t) / 250;
            sensor.degreesPerSecond[0] = 30 * std::cos (2*sensor.imuSeconds);
            sensor.saturated = b >= fault;
            if (sensor.saturated) sensor.millimetresPerSecondSquared = {39240, 39240, 0};
        }

        watching = true;
        const auto start = Clock::now();
        const auto pose = tracker.process (sensor, t);
        CHECK (up.process (left, right, channels));
        for (auto& ear : mix) std::fill_n (ear, n, 0.f);
        for (int j = 0; j < 5; ++j)
        {
            Fine32DynamicRenderer::Config path;
            for (int k = 0; k <= 4; ++k)
                path[k] = {angles[j] - (previousYaw + (pose.leadYawDegrees-previousYaw)*k/4), 0};
            CHECK (fine[j].setConfig (path));
            fine[j].process (channels + j*n, stereo);
            for (int i = 0; i < n; ++i)
                for (int e = 0; e < 2; ++e) mix[e][i] += stereo[2*i+e];
        }
        previousYaw = pose.leadYawDegrees;
        Xtc::Config cfg;
        cfg.sigma_pos_mm = float (pose.sigmaPositionMillimetres);
        cfg.sigma_rot_deg = float (pose.sigmaRotationDegrees);
        CHECK (xtc.setConfig (cfg));
        CHECK (xtc.process (input, output, n));
        const auto end = Clock::now();
        watching = false;
        times[b] = std::chrono::duration<double, std::micro> (end-start).count();

        if (b >= fault)
        {
            flags |= pose.flags;
            peakSigma = std::max (peakSigma, pose.sigmaPositionMillimetres);
            if (off < 0 && (cfg.sigma_pos_mm >= mm[1] || cfg.sigma_rot_deg >= deg[1])) off = b;
        }
        for (int i = 0; i < n; ++i)
        {
            // Check every sample, including block boundaries, against healthy first-difference RMS.
            for (int c = 0; c < 3; ++c)
            {
                CHECK (std::isfinite (out[c][i]));
                const double d = out[c][i] - previous[c];
                previous[c] = out[c][i];
                if (b >= fault-375 && b < fault) energy[c] += d*d;
                if (b >= fault && d*d > 64*energy[c]/rate) ++clicks;
            }
            if (b == fault-1) wet += std::abs (out[1][i]);
            const int slot = (b*n+i) % Xtc::dryDelay;
            if (off >= 0 && b >= off+3) // 8 ms crossfade
            {
                CHECK (out[0][i] == dry[0][slot] && out[2][i] == dry[1][slot] && out[1][i] == 0);
                dryPower += std::abs (out[0][i]) + std::abs (out[2][i]);
                ++checked;
            }
            for (int e = 0; e < 2; ++e) dry[e][slot] = mix[e][i];
        }
    }
#ifdef _DEBUG
    _CrtSetAllocHook (old);
    std::printf ("CRT allocations=%d\n", heapCalls);
    CHECK (heapCalls == 0);
#endif
    std::sort (times.begin(), times.end());
    const double p999 = times[(blocks*999+999)/1000-1];
    const auto bytes = bank->bytes() + sizeof (*bank) + sizeof (filters) + sizeof (tracker)
                     + sizeof (up) + sizeof (fine) + sizeof (xtc);
    std::printf ("%d blocks mean=%.3f us p99.9=%.3f us max=%.3f us new=%d bank=%zu DSP=%zu bytes "
                 "peakSigma=%.1f mm flags=%u offBlock=%d drySamples=%d clicks=%d\n",
                 blocks, std::accumulate (times.begin(), times.end(), 0.)/blocks, p999, times.back(),
                 allocations, bank->bytes(), bytes, peakSigma, flags, off, checked, clicks);
    using S = PoseUncertaintySnapshot;
    constexpr unsigned required = S::blind | S::clipped | S::stale | S::invalid;
    CHECK ((flags & required) == required && peakSigma >= 1000);
    CHECK (wet > .001 && dryPower > 1 && checked >= rate/4 && clicks == 0);
    CHECK (allocations == 0);
#ifndef _DEBUG
    CHECK (p999 <= 800);
#endif
}
