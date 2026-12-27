// From desktop/tests, use an x64 developer prompt (direct build outputs to scratch).
// clang-format off
// cl /std:c++17 /O2 /EHsc DynamicVirtualRoomProcessorTest.cpp ../src/core/Spatialization/DynamicVirtualRoomProcessor.cpp
// No arguments runs a deterministic synthetic regression without external data.
// For independent verification, supply a packed Fine32 bank, fixture.bin,
// output.f32 and timing.csv. Do not distribute the filters or fixtures.
//
// Reproduce the 32 s fixture from the v2 reference runner (Python -B, working
// directory containing room.py, argv[1] an existing scratch directory).
/*
import sys
from pathlib import Path
out=Path(sys.argv[1]).resolve()
import soundfile as sf
from room import *
n=12000
rng=np.random.default_rng(451)
t=np.arange(4*n+1)/1500
yaw=np.cumsum(np.r_[0.,np.repeat([90.,180.,270.,360.],n)/1500])
p=np.c_[yaw,23*np.sin(3.7*t)]
gyro=np.diff(p,axis=0,prepend=p[:1])*1500+rng.normal(0,1.3,p.shape)+[.8,-.7]
obs=p+rng.uniform(-.5,.5,p.shape)
obs[:,0]=(obs[:,0]+180)%360-180
valid=np.arange(t.size)%6==0
gap=((np.arange(t.size)%3000)>=1200)&((np.arange(t.size)%3000)<1650)
valid[gap]=False
gyro[gap & (t>16)]=np.nan
sensors=np.c_[obs,gyro,valid]
d=.3+1.35*(1-np.cos(2*np.pi*np.arange(n)/1500))
x=np.asarray(.002*s.lfilter([1],[1,-.83],rng.standard_normal((11,n*128))),'f')
grid=np.load("sphere.npy")
y,log,_,st=run(x,mode=-2,sensor=sensors,distance=d,eq=grid,late=.36,scatter=True)
assert st[3]==0
with open(out/'fixture.bin','wb') as f:
    for a in (lut,grid,sensors,d,x.reshape(11,n,128).transpose(1,0,2),y.astype('f')):a.tofile(f)
sf.write(out/'reference.wav',y,F,subtype='FLOAT')
*/
// clang-format on

#include "../src/core/Spatialization/DynamicVirtualRoomProcessor.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <new>
#include <random>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <immintrin.h>
#endif

namespace
{
using Room = xtc::spatial::DynamicVirtualRoomProcessor;
using Bank = xtc::spatial::VirtualRoomBank;
constexpr int blocks = 12000, B = 128, C = 11, frames = blocks * B;
constexpr double budget = 1.e6 / 375;
bool watching = false;
int allocations = 0;
void require(bool ok, const char* description)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL %s\n", description);
        std::exit(1);
    }
}
} // namespace

void* operator new(std::size_t n)
{
    if (watching)
        ++allocations;
    if (void* p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n)
{
    return ::operator new(n);
}
void operator delete(void* p) noexcept
{
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept
{
    std::free(p);
}
void operator delete[](void* p) noexcept
{
    std::free(p);
}
void operator delete[](void* p, std::size_t) noexcept
{
    std::free(p);
}
void* operator new(std::size_t n, std::align_val_t alignment)
{
    if (watching)
        ++allocations;
    const auto a = std::size_t(alignment);
#ifdef _WIN32
    void* p = _aligned_malloc(n ? n : 1, a);
#else
    void* p = std::aligned_alloc(a, n ? ((n + a - 1) / a) * a : a);
#endif
    if (!p)
        throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n, std::align_val_t a)
{
    return ::operator new(n, a);
}
void operator delete(void* p, std::align_val_t) noexcept
{
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p, std::align_val_t a) noexcept
{
    ::operator delete(p, a);
}
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept
{
    ::operator delete(p, a);
}
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept
{
    ::operator delete(p, a);
}

namespace
{
template <class T> void read(std::ifstream& f, T* target, std::size_t count = 1)
{
    require(bool(f.read(reinterpret_cast<char*>(target), sizeof(T) * count)), "incomplete fixture");
}

struct Data
{
    Bank bank;
    Bank::DistanceTable distance{};
    Bank::BalanceTable balance{};
    std::vector<Bank::Cell> cells;
    std::vector<Bank::Stencil> map;
    std::vector<float> input = std::vector<float>(frames * C);
    std::vector<float> reference;
    double sensors[blocks * 4 + 1][5]{}, depth[blocks]{};
    int sizes[241]{};
    float up[65]{};

    void load(const char* packed, const char* fixture)
    {
        static_assert(sizeof(Bank::Cell) == 1544 && sizeof(Bank::Stencil) == 24);
        std::ifstream f(packed, std::ios::binary);
        int rows, spacing, count, nodes = 0;
        read(f, &rows);
        read(f, &spacing);
        require(rows >= 2 && rows <= 241, "rows");
        read(f, sizes, rows);
        for (int j = 0; j < rows; ++j)
        {
            require(sizes[j] > 0 && sizes[j] <= 65536, "ring");
            nodes += sizes[j];
        }
        read(f, &up);
        read(f, &count);
        require(count > 0 && count <= 65536, "cells");
        cells.resize(count);
        map.resize(nodes);
        read(f, cells.data(), cells.size());
        read(f, map.data(), map.size());
        require(f.peek() == EOF, "bank size");
        std::ifstream stream(fixture, std::ios::binary);
        read(stream, &distance);
        read(stream, &balance);
        read(stream, &sensors);
        read(stream, &depth);
        read(stream, input.data(), input.size());
        reference.resize(2 * frames);
        read(stream, reference.data(), reference.size());
        require(stream.peek() == EOF, "fixture size");
        require(bank.initialise(sizes, rows, cells.data(), cells.size(), map.data(), map.size(), up, distance,
                                &balance),
                "bank");
    }

    void synthetic()
    {
        // Four lateral responses and two elevation rings with unequal delays.
        sizes[0] = sizes[1] = 4;
        up[32] = 1;
        up[31] = up[33] = .5f;
        cells.resize(8);
        map.resize(8);
        for (int i = 0; i < 8; ++i)
        {
            map[i].id[0] = std::uint16_t(i);
            map[i].weight[0] = 1;
            for (int e = 0; e < 2; ++e)
            {
                cells[i].h[e][383] = 0x3c00;
                cells[i].h[e][370] = i >= 4 ? 0x3000 : 0xb000;
                cells[i].delay[e] = float(48 + (e ? -1 : 1) * 4 * std::sin(i * 1.57079632679));
            }
        }
        for (auto& plane : distance)
            for (auto& row : plane)
                row[0] = 1;
        for (auto& pitch : balance)
            for (auto& yaw : pitch)
                for (auto& plane : yaw)
                    for (auto& src : plane)
                        src[191] = src[383] = src[384] = 1;
        map[0].id[0] = 8;
        require(!bank.initialise(sizes, 2, cells.data(), 8, map.data(), 8, up, distance), "bad stencil");
        map[0].id[0] = 0;
        require(bank.initialise(sizes, 2, cells.data(), 8, map.data(), 8, up, distance, &balance),
                "synthetic bank");
        std::mt19937 rng(451);
        std::normal_distribution<double> noise;
        std::uniform_real_distribution<double> jitter(-.5, .5);
        double yaw = 0, last = 0, low[C]{};
        for (int i = 0; i <= blocks * 4; ++i)
        {
            const double speed = 90 * (1 + std::max(0, i - 1) / blocks);
            if (i)
                yaw += speed / 1500;
            double pitch = 23 * std::sin(3.7 * i / 1500);
            bool gap = i % 3000 >= 1200 && i % 3000 < 1650;
            auto& s = sensors[i];
            s[0] = std::remainder(yaw + jitter(rng), 360.);
            s[1] = pitch + jitter(rng);
            s[2] = speed + 1.3 * noise(rng) + .8;
            s[3] = (pitch - last) * 1500 + 1.3 * noise(rng) - .7;
            s[4] = i % 6 == 0 && !gap;
            if (gap && i > 24000)
                s[2] = s[3] = std::numeric_limits<double>::quiet_NaN();
            last = pitch;
        }
        for (int k = 0; k < blocks; ++k)
        {
            depth[k] = .3 + 1.35 * (1 - std::cos(6.283185307179586 * k / 1500));
            for (int j = 0; j < C; ++j)
                for (int i = 0; i < B; ++i)
                {
                    low[j] = .83 * low[j] + .002 * noise(rng);
                    input[(k * C + j) * B + i] = float(low[j]);
                }
        }
    }

    Room::Config config(int k) const
    {
        Room::Config cfg;
        cfg.distanceMetres = depth[k];
        for (int i = 0; i <= 4; ++i)
        {
            auto& s = sensors[4 * k + i];
            cfg.sensors[i] = {s[0], s[1], s[2], s[3], s[4] != 0};
        }
        return cfg;
    }
};

// Same 32-sample boundary score and 8x local-RMS threshold as the research trial.
int clicks(const std::vector<float>& y)
{
    auto delta = [&](int i, int e) { return double(y[2 * i + e]) - y[2 * (i - 1) + e]; };
    double energy = 0;
    for (int i = 1; i < frames; ++i)
        for (int e = 0; e < 2; ++e)
        {
            const double d = delta(i, e);
            energy += d * d;
        }
    const double floor = .01 * std::sqrt(energy / (2 * (frames - 1)));
    int total = 0;
    for (int i = 32; i + 31 < frames; i += 32)
        for (int e = 0; e < 2; ++e)
        {
            double local = 0;
            for (int j = 2; j <= 30; ++j)
            {
                const double l = delta(i - 32 + j, e), r = delta(i + j, e);
                local += l * l + r * r;
            }
            if (std::abs(delta(i, e)) > 8 * std::max(floor, std::sqrt(local / 58)))
                ++total;
        }
    return total;
}

void contracts(Room& room, const Bank& bank)
{
    float impulse[B] = {1}, output[B * 2]{};
    const float* inputs[1] = {impulse};
    require(!room.setConfig({}) && !room.process(inputs, output), "unprepared");
    require(!room.prepare(44100, B, 1) && !room.prepare(48000, 64, 1) && !room.prepare(48000, B, 0) &&
                !room.prepare(48000, B, C + 1),
            "bounds");
    require(room.prepare(48000, B, 1) && !room.setBank({}) && room.setBank(bank), "mono");
    require(room.setConfig({}) && !room.setConfig({}) && !room.process(nullptr, output) &&
                !room.process(inputs, nullptr) && room.process(inputs, output),
            "arguments");
    inputs[0] = nullptr;
    double tail = 0;
    for (int k = 0; k < 80; ++k)
    {
        require(room.setConfig({}) && room.process(inputs, output), "tail");
        if (k >= 40)
            for (float v : output)
                tail += v * v;
    }
    require(tail > 0, "room tail");
    room.reset();
    require(!room.process(inputs, output) && room.setConfig({}) && room.process(inputs, output), "reset");
    for (float v : output)
        require(v == 0, "stale history");
}
} // namespace

int main(int argc, char** argv)
{
    require(argc == 1 || argc == 5, "usage: test [bank fixture output.f32 timing.csv]");
    static Data data;
    static Room room;
    if (argc == 5)
        data.load(argv[1], argv[2]);
    else
        data.synthetic();
    std::vector<float> output(2 * frames);
    std::vector<double> us(blocks);
    using Clock = std::chrono::steady_clock;
#ifdef _WIN32
    // Let Windows schedule the callback on an available core under desktop load.
    // Keep wall-clock deadlines and count every preemption against the budget.
    const int oldPriority = GetThreadPriority(GetCurrentThread());
    const bool raised = oldPriority != THREAD_PRIORITY_ERROR_RETURN && oldPriority < THREAD_PRIORITY_HIGHEST &&
                        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040);
#endif
    watching = true;
    void* probe = ::operator new(1);
    ::operator delete(probe);
    require(allocations == 1, "allocation counter");
    allocations = 0;
    contracts(room, data.bank);
    require(room.prepare(48000, B, C) && room.setBank(data.bank), "prepare");
    room.reset();
    int late = 0;
    for (int k = 0; k < blocks; ++k)
    {
        const float* in[C];
        for (int j = 0; j < C; ++j)
            in[j] = data.input.data() + (k * C + j) * B;
        const auto cfg = data.config(k);
        const auto begin = Clock::now();
        bool ok = room.setConfig(cfg) && room.process(in, output.data() + 2 * k * B);
        const auto end = Clock::now();
        require(ok, "callback");
        us[k] = std::chrono::duration<double, std::micro>(end - begin).count();
        if (us[k] > budget)
            ++late;
    }
    room.reset();
    for (int k = 0; k < 96; ++k)
    {
        const float* in[C];
        float replay[2 * B];
        for (int j = 0; j < C; ++j)
            in[j] = data.input.data() + (k * C + j) * B;
        require(room.setConfig(data.config(k)) && room.process(in, replay) &&
                    std::equal(replay, replay + 2 * B, output.data() + 2 * k * B),
                "deterministic replay");
    }
    watching = false;
#ifdef _WIN32
    _mm_setcsr(csr);
    if (raised)
        SetThreadPriority(GetCurrentThread(), oldPriority);
#endif
    std::sort(us.begin(), us.end());
    auto percentile = [&](double p)
    {
        const double index = (blocks - 1) * p;
        const auto i = std::size_t(index);
        return us[i] + (index - i) * (us[i + 1] - us[i]);
    };
    double peak = 0, signal = 0, error = 0;
    for (std::size_t i = 0; i < output.size(); ++i)
    {
        require(std::isfinite(output[i]), "non-finite output");
        peak = std::max(peak, std::abs(double(output[i])));
        if (argc == 5)
        {
            const double ref = data.reference[i], diff = output[i] - ref;
            signal += ref * ref;
            error += diff * diff;
        }
    }
    const int detected = clicks(output);
    if (argc == 5)
    {
        std::ofstream raw(argv[3], std::ios::binary);
        raw.write(reinterpret_cast<const char*>(output.data()), output.size() * sizeof(float));
        std::ofstream log(argv[4]);
        log << "blocks,budget_us,p99_us,p999,maximum,new,late,click\n"
            << blocks << ',' << budget << ',' << percentile(.99) << ',' << percentile(.999) << ','
            << us.back() << ',' << allocations << ',' << late << ',' << detected << '\n';
        require(bool(raw.flush()) && bool(log.flush()), "writing observations");
        const double snr =
            error == 0 ? std::numeric_limits<double>::infinity() : 10 * std::log10(signal / error);
        std::printf("research SNR %.3f dB\n", snr);
        require(std::isfinite(signal) && signal > 0 && snr >= 110, "research parity");
    }
    for (int i = 2000; i < 11000; i += 1000)
        output[2 * i * B] += .6f;
    const int injected = clicks(output);
    std::printf("%s blocks=%d bytes=%zu new=%d peak=%.6f clicks=%d injected=%d p50=%.2f p99=%.2f p99.9=%.2f "
                "max=%.2f us late=%d\n",
                argc == 5 ? "research" : "synthetic", blocks, sizeof(room), allocations, peak, detected,
                injected, percentile(.5), percentile(.99), percentile(.999), us.back(), late);
    require(peak > 0 && peak < 1 && detected == 0 && injected == 9, "audio");
    require(!allocations && !late, "realtime");
    if (percentile(.999) > 350)
        std::puts("p99.9 above 350 us target");
    return 0;
}
