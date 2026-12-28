#include "RobustPoseTracker.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <malloc.h>
#include <thread>
#ifdef _DEBUG
#include <crtdbg.h>
#endif
#ifndef _M_X64
#error Requires x64 MSVC
#endif

static thread_local bool watching = false;
static thread_local unsigned allocations = 0, crt = 0;
void* operator new (size_t n)
{
    if (watching)
        ++allocations;
    if (auto p = std::malloc (n ? n : 1))
        return p;
    throw std::bad_alloc();
}
void* operator new[] (size_t n)
{
    return ::operator new (n);
}
void* operator new (size_t n, std::align_val_t alignment)
{
    if (watching)
        ++allocations;
    if (auto p = _aligned_malloc (n ? n : 1, static_cast<size_t> (alignment)))
        return p;
    throw std::bad_alloc();
}
void* operator new[] (size_t n, std::align_val_t alignment)
{
    return ::operator new (n, alignment);
}
void operator delete (void* p, std::align_val_t) noexcept
{
    _aligned_free (p);
}
void operator delete[] (void* p, std::align_val_t) noexcept
{
    _aligned_free (p);
}
void operator delete (void* p, size_t, std::align_val_t) noexcept
{
    _aligned_free (p);
}
void operator delete[] (void* p, size_t, std::align_val_t) noexcept
{
    _aligned_free (p);
}
void operator delete (void* p) noexcept
{
    std::free (p);
}
void operator delete[] (void* p) noexcept
{
    std::free (p);
}
void operator delete (void* p, size_t) noexcept
{
    std::free (p);
}
void operator delete[] (void* p, size_t) noexcept
{
    std::free (p);
}
#ifdef _DEBUG
int __cdecl hook (int op, void*, size_t, int, long, const unsigned char*, int)
{
    if (watching && (op == _HOOK_ALLOC || op == _HOOK_REALLOC))
        ++crt;
    return 1;
}
#endif

using namespace xtc::head_tracking;
using Snapshot = PoseUncertaintySnapshot;

namespace
{
void check (bool ok, int line)
{
    if (!ok)
    {
        std::fprintf (stderr, "Failure at line %d\n", line);
        std::abort();
    }
}
#define CHECK(expr) check ((expr), __LINE__)

void scenarios()
{
    RobustPoseTracker tracker;
    Snapshot s;
    CHECK (!tracker.poll (s));
    RobustPoseInput input;
    input.imuEnabled = true;
    input.degreesPerSecond[0] = 60;
    watching = true;
    tracker.prepare();
    tracker.setConfig ({});
    tracker.reset();
    auto initial = tracker.process (input, 0);
    for (int i = 1; i <= 75; ++i)
    {
        input.imuSeconds = i * .004;
        s = tracker.process (input, input.imuSeconds);
    }
    CHECK (s.sequence == 76 && (s.flags & Snapshot::blind) && !(s.flags & Snapshot::invalid));
    CHECK (std::abs (s.pose.yawDegrees - 18) < .001);
    CHECK (std::abs (s.leadYawDegrees - 18.84) < .001);
    CHECK (s.positionVarianceMm2() > initial.positionVarianceMm2());
    CHECK (tracker.poll (s) && s.sequence == 76 && !tracker.poll (s));
    input.cameraSeconds = input.imuSeconds = .304;
    input.camera.yawDegrees = 20;
    s = tracker.process (input, .304);
    CHECK ((s.flags & Snapshot::returning) && std::abs (s.pose.yawDegrees - 18) < .001);
    s = tracker.process (input, .96);
    CHECK ((s.flags & Snapshot::invalid) && (s.flags & Snapshot::stale));
    CHECK (s.sigmaPositionMillimetres >= 1000 && s.sigmaRotationDegrees >= 180);

    tracker.reset();
    input = {};
    input.camera.xCentimetres = 2;
    s = tracker.process (input, 0);
    CHECK (s.sequence == 1 && (s.flags & Snapshot::cameraOnly));
    CHECK (s.pose.xCentimetres == 2);
    CHECK (std::abs (s.positionVarianceMm2() - 25 * .97 * 1.16) < 1e-9);
    CHECK (std::abs (s.rotationVarianceDegrees2() - .16 * .85 * .80) < 1e-9);
    for (int i = 1; i <= 2000; ++i)
    {
        input.imuSeconds = i * .001;
        if (i % 16 == 0)
        {
            input.cameraSeconds = input.imuSeconds;
            input.camera.yawDegrees = 160 * input.cameraSeconds;
        }
        s = tracker.process (input, input.imuSeconds);
    }
    double base = s.pose.yawDegrees;
    for (int i = 1; i <= 300; ++i)
    {
        input.imuSeconds = 2. + i * .001;
        s = tracker.process (input, input.imuSeconds);
    }
    CHECK (s.pose.yawDegrees > base + 3.5 && s.pose.yawDegrees <= base + 4);
    CHECK ((s.flags & Snapshot::blind) && !(s.flags & Snapshot::invalid));

    for (bool clip : {false, true})
    {
        tracker.reset();
        input = {};
        input.imuEnabled = true;
        s = tracker.process (input, 0);
        input.imuSeconds = .004;
        input.saturated = clip;
        input.millimetresPerSecondSquared[0] = 39240;
        s = tracker.process (input, .004);
        CHECK (bool (s.flags & Snapshot::clipped) == clip);
        // Single-axis launch prior restores 175 mm/s of missing velocity.
        CHECK (std::abs (s.pose.xCentimetres - (156.96 + (clip ? 175 : 0)) * .004 / 10) < 1e-9);
    }
    tracker.reset();
    input = {};
    (void)tracker.process (input, 0);
    input.cameraSeconds = .016;
    input.camera.yawDegrees = 1e155;
    s = tracker.process (input, .016);
    CHECK ((s.flags & Snapshot::invalid) && isFinite (s.pose) && std::isfinite (s.leadYawDegrees));
    CHECK (s.sigmaPositionMillimetres >= 1000 && s.sigmaRotationDegrees >= 180);
    CHECK (tracker.poll (s) && s.sequence == 2 && (s.flags & Snapshot::invalid));
    input.cameraSeconds = .032;
    input.camera.yawDegrees = 12;
    s = tracker.process (input, .032);
    CHECK (s.sequence == 3 && !(s.flags & Snapshot::invalid) && s.pose.yawDegrees == 12);
    watching = false;
}

RobustPoseInput sample (int i, int mode)
{
    RobustPoseInput input;
    double t = i / 375.;
    input.cameraSeconds =
        std::floor (((i % 1500 >= 1100 && i % 1500 <= 1212 ? (i - i % 1500 + 1099) / 375. : t) - .02) * 60) /
        60;
    input.imuSeconds = std::floor ((t - .002) * 250) / 250;
    input.imuEnabled = mode == 2 ? (i / 1500) % 2 != 0 : mode == 0;
    input.saturated = i % 701 == 0;
    double angle = 3 * input.cameraSeconds;
    input.camera = {3 * std::sin (angle + 4),  3 * std::sin (angle + 5),  3 * std::sin (angle + 6),
                    30 * std::sin (angle + 1), 30 * std::sin (angle + 2), 30 * std::sin (angle + 3)};
    for (int j = 0; j < 3; ++j)
    {
        input.degreesPerSecond[j] = 90 * std::cos (input.imuSeconds * 3 + j + 1);
        input.millimetresPerSecondSquared[j] = 90 * std::cos (input.imuSeconds * 3 + j + 4);
    }
    if (input.saturated)
        input.millimetresPerSecondSquared[0] = 39240;
    return input;
}
constexpr int count = 200000;
void concurrency()
{
    RobustPoseTracker tracker;
    std::thread reader ([&] {
        Snapshot s;
        RobustPoseTracker reference;
        int last = 0;
        while (last < count)
        {
            if (!tracker.poll (s))
                continue;
            CHECK (s.sequence > static_cast<unsigned> (last) && s.sequence <= count);
            Snapshot expected;
            while (last < s.sequence)
            {
                expected = reference.process (sample (last, 2), (last + 1) / 375.);
                ++last;
            }
            CHECK (s.timeSeconds == expected.timeSeconds && s.flags == expected.flags &&
                   s.pose.yawDegrees == expected.pose.yawDegrees &&
                   s.pose.pitchDegrees == expected.pose.pitchDegrees &&
                   s.pose.rollDegrees == expected.pose.rollDegrees &&
                   s.pose.xCentimetres == expected.pose.xCentimetres &&
                   s.pose.yCentimetres == expected.pose.yCentimetres &&
                   s.leadYawDegrees == expected.leadYawDegrees &&
                   s.pose.zCentimetres == expected.pose.zCentimetres &&
                   s.sigmaPositionMillimetres == expected.sigmaPositionMillimetres &&
                   s.sigmaRotationDegrees == expected.sigmaRotationDegrees);
        }
    });
    for (int i = 0; i < count; ++i)
        (void)tracker.process (sample (i, 2), (i + 1) / 375.);
    reader.join();
}
void benchmark (int mode)
{
    using Clock = std::chrono::steady_clock;
    RobustPoseTracker tracker;
    Clock::duration total{};
    const char* names[] = {"IMU-Robust", "CamHybrid", "alternating"};
    for (int i = 0; i < count; ++i)
    {
        auto in = sample (i, mode);
        watching = true;
        auto start = Clock::now();
        auto result = tracker.process (in, (i + 1) / 375.);
        auto end = Clock::now();
        Snapshot s;
        CHECK (tracker.poll (s) && s.sequence == result.sequence && isFinite (s.pose));
        CHECK (std::isfinite (s.sigmaPositionMillimetres + s.sigmaRotationDegrees) &&
               !(s.flags & Snapshot::invalid));
        watching = false;
        total += end - start;
    }
    double us = std::chrono::duration<double, std::micro> (total).count() / count;
    std::printf ("%s mean %.4f us\n", names[mode], us);
#ifndef _DEBUG
    CHECK (us < 1);
#endif
}
} // namespace
int main()
{
#ifdef _DEBUG
    _CrtSetAllocHook (hook);
    std::puts ("Optimized debug CRT");
#else
    std::puts ("Release");
#endif
    // Verify allocation hooks before measuring the real-time path.
    watching = true;
    void* probe = ::operator new (32);
    ::operator delete (probe);
    watching = false;
    CHECK (allocations == 1);
#ifdef _DEBUG
    CHECK (crt >= 1);
#endif
    allocations = crt = 0;
    scenarios();
    concurrency();
    for (int mode = 0; mode < 3; ++mode)
        benchmark (mode);
    std::printf ("new=%u", allocations);
#ifdef _DEBUG
    std::printf (" CRT=%u", crt);
#endif
    std::puts ("");
    CHECK (allocations == 0 && crt == 0);
}
