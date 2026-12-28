#include "AdaptiveXtc/R14BoundedXtcRenderer.h"
#ifdef R14_REFERENCE_BANK
#include "R14Bank.h"
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <malloc.h>
#include <memory>
#include <new>
#include <thread>
#include <vector>

using DSP = xtc::adaptive::R14BoundedXtcRenderer;
using Config = DSP::Config;
using Bank = DSP::Bank;
using Clock = std::chrono::steady_clock;

static thread_local bool watched = false;
static std::atomic<unsigned> news{0};
static void countNew()
{
    if (watched) ++news;
}
void *operator new(std::size_t n)
{
    countNew();
    if (void *p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void *operator new[](std::size_t n) { return ::operator new(n); }
void *operator new(std::size_t n, std::align_val_t a)
{
    countNew();
    if (void *p = _aligned_malloc(n ? n : 1, std::size_t(a))) return p;
    throw std::bad_alloc();
}
void *operator new[](std::size_t n, std::align_val_t a) { return ::operator new(n, a); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }
void operator delete(void *p, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete[](void *p, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete(void *p, std::size_t, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete[](void *p, std::size_t, std::align_val_t) noexcept { _aligned_free(p); }

namespace
{
#define CHECK(expr)                                                                                          \
    do                                                                                                       \
    {                                                                                                        \
        if (!(expr))                                                                                         \
        {                                                                                                    \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                                          \
            std::exit(1);                                                                                    \
        }                                                                                                    \
    } while (false)

struct Audio
{
    float left[DSP::block]{}, right[DSP::block]{}, y[DSP::maxOutputs][DSP::block]{};
    const float *in[2]{left, right};
    float *out[DSP::maxOutputs]{};
    Audio()
    {
        for (int s = 0; s < DSP::maxOutputs; ++s)
            out[s] = y[s];
    }
};

struct Error
{
    double signal = 0, noise = 0;
    void add(float expected, float actual)
    {
        const double delta = double(expected) - actual;
        signal += double(expected) * expected;
        noise += delta * delta;
    }
    void check(const char *label) const
    {
        CHECK(signal > 0 && noise <= signal * 1.e-12);
        std::printf("%s SNR=%.2f dB\n", label,
                    noise == 0 ? std::numeric_limits<double>::infinity() : 10 * std::log10(signal / noise));
    }
};

void admission()
{
    float keys[40]{};
    std::vector<float> filters(4 * 6 * DSP::taps);
    const auto certify = [&] { return Bank::certify(keys, 40, filters.data(), filters.size(), 3); };
    CHECK(!Bank::certify(nullptr, 40, filters.data(), filters.size(), 3));
    CHECK(!Bank::certify(keys, 40, nullptr, filters.size(), 3));
    CHECK(!Bank::certify(keys, 30, filters.data(), filters.size(), 3));
    CHECK(!Bank::certify(keys, 40, filters.data(), filters.size() - 1, 3));
    CHECK(!Bank::certify(keys, 40, filters.data(), filters.size(), 4));
    keys[39] = std::numeric_limits<float>::infinity();
    CHECK(!certify());
    keys[39] = 0;
    filters.back() = std::numeric_limits<float>::quiet_NaN();
    CHECK(!certify());
    filters.back() = 0;
    // Both single-column norms are below 1.97, but coherent inputs overload C.
    filters[2 * DSP::taps + 200] = filters[3 * DSP::taps + 200] = 1.25f;
    CHECK(!certify());
    std::fill(filters.begin(), filters.end(), 0.f);
    filters[18 * DSP::taps + 200] = 1.f; // excess only after adding delayed dry in last cell
    CHECK(!certify());
    filters[18 * DSP::taps + 200] = .965f; // sampled peak passes, interpolation allowance fails
    CHECK(!certify());
    filters[18 * DSP::taps + 200] = .95f;
    CHECK(certify());
}

void lifecycle(DSP &dsp, Bank bank)
{
    Audio a;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    watched = true;
    dsp.reset();
    CHECK(!dsp.prepare({}) && !dsp.setConfig({}) && !dsp.process(a.in, a.out));
    CHECK(!dsp.prepare(bank, 44100) && !dsp.prepare(bank, nan) && !dsp.prepare(bank, 48000, 129));
    CHECK(dsp.prepare(bank) && dsp.latencySamples() == 200);
    CHECK(!dsp.process(nullptr, a.out) && !dsp.process(a.in, nullptr));
    CHECK(!dsp.process(a.in, a.out, 127) && !dsp.process(a.in, a.out, 129));
    a.out[2] = nullptr;
    CHECK(!dsp.process(a.in, a.out));
    a.out[2] = a.y[2];
    a.in[0] = nullptr;
    CHECK(!dsp.process(a.in, a.out));
    a.in[0] = a.left;
    float row[10]{1, 2, 3, 4, 5, 6, 7, 8, 12, 9};
    auto mapped = Config::sensor(row);
    CHECK(mapped.enabled && mapped.key[0] == 18 && mapped.key[7] == 16 && mapped.key[8] == 5 &&
          mapped.key[9] == 5);
    row[8] = nan;
    CHECK(!Config::sensor(row).enabled && !Config::sensor(nullptr).enabled);
    Config c{};
    c.key[1] = 16;
    CHECK(dsp.setConfig(c));
    c.key[1] = 16.01f;
    CHECK(!dsp.setConfig(c));
    c.key[1] = nan;
    CHECK(!dsp.setConfig(c));
    for (int i = 0; i < 20; ++i)
        CHECK(dsp.setConfig({}));
    CHECK(dsp.setConfig({{}, false}));
    a.left[0] = .25f;
    a.right[0] = -.125f;
    for (int b = 0; b < 3; ++b)
    {
        CHECK(dsp.process(a.in, a.out));
        for (int i = 0; i < 128; ++i)
        {
            bool hit = b * 128 + i == 200;
            CHECK(a.y[0][i] == (hit ? .25f : 0.f) && a.y[1][i] == 0 && a.y[2][i] == (hit ? -.125f : 0.f));
        }
        a.left[0] = a.right[0] = 0;
    }
    CHECK(dsp.setConfig({}));
    CHECK(dsp.process(a.in, a.out));
    CHECK(dsp.setConfig({}));
    dsp.reset();
    a.left[0] = .5f;
    for (int i = 0; i < 9; ++i)
    {
        CHECK(dsp.process(a.in, a.out));
        for (int j = 0; j < 128; ++j)
            CHECK(a.y[0][j] == (128 * i + j == 200 ? .5f : 0.f) && a.y[1][j] == 0 && a.y[2][j] == 0);
        a.left[0] = 0;
    }
    CHECK(!dsp.prepare(bank, 0) && !dsp.process(a.in, a.out) && !dsp.setConfig({}));
    watched = false;
}

// Independently predict a two-tap response, including a tail crossing seven
// blocks, equidistant cells, fade endpoints and fallback after three misses.
void analytic(DSP &dsp, int outputs)
{
    float keys[40]{};
    const int stride = outputs * 2 * DSP::taps;
    std::vector<float> h(4 * stride);
    for (int j = 0; j < 4; ++j)
    {
        keys[10 * j] = float(2 * j);
        h[j * stride + 2 * DSP::taps] = .0625f * (j + 1);
        h[(j + 1) * stride - 1] = -.125f;
    }
    auto bank = Bank::certify(keys, 40, h.data(), h.size(), outputs);
    CHECK(bank && bank.outputCount() == outputs && bank.driveBound() <= 1.97);
    if (outputs == 3) lifecycle(dsp, bank);
    Audio a;
    std::fill_n(a.left, 128, .25f);
    std::fill_n(a.right, 128, -.125f);
    Error error;
    watched = true;
    CHECK(dsp.prepare(bank));
    Config c{};
    c.key[0] = 3;
    CHECK(dsp.setConfig(c));
    // A rejected block must not consume the pending pose or advance the fade.
    a.out[outputs - 1] = a.y[0];
    a.y[0][0] = 42;
    CHECK(!dsp.process(a.in, a.out) && a.y[0][0] == 42);
    a.out[outputs - 1] = a.y[outputs - 1];
    for (int b = 0; b < 15; ++b)
    {
        CHECK(dsp.process(a.in, a.out));
        for (int i = 0; i < 128; ++i)
        {
            const int n = b * 128 + i;
            const double fade = .5 - .5 * std::cos(3.141592653589793 * (n % 384) / 383);
            const double w = n < 384 ? fade : n < 1152 ? 1 : n < 1536 ? 1 - fade : 0;
            for (int s = 0; s < outputs; ++s)
            {
                double y = n >= 200 ? (s == 0 ? .25 : s == 2 ? -.125 : 0) : 0;
                if (s == 1) y += w * .25 * .0625 * 2.5;
                if (s == outputs - 1 && n >= 959) y += w * .125 * .125;
                error.add(float(y), a.y[s][i]);
            }
        }
    }
    watched = false;
    error.check("synthetic");
}

void concurrent(DSP &dsp)
{
    float keys[40]{};
    std::vector<float> h(4 * 6 * DSP::taps);
    for (int j = 0; j < 4; ++j)
    {
        keys[10 * j] = float(j);
        for (int k = 0; k < 960; ++k)
        {
            const float v = (j % 2 ? 1.f : -1.f) * .00025f;
            h[j * 6 * 960 + k] = v;
            h[j * 6 * 960 + 4 * 960 + k] = -v;
        }
    }
    auto bank = Bank::certify(keys, 40, h.data(), h.size(), 3);
    CHECK(dsp.prepare(bank));
    Audio a;
    std::fill_n(a.left, 128, .5f);
    std::atomic<unsigned> updates{0};
    std::atomic<bool> stop{false};
    std::thread producer(
        [&]
        {
            watched = true;
            Config c{};
            while (!stop.load())
            {
                c.key[0] = float(updates.load() % 4);
                CHECK(dsp.setConfig(c));
                ++updates;
            }
            watched = false;
        });
    while (!updates.load())
        std::this_thread::yield();
    watched = true;
    bool wet = false;
    for (int b = 0; b < 600; ++b)
    {
        CHECK(dsp.process(a.in, a.out));
        for (int i = 0; i < 128; ++i)
        {
            wet |= std::abs(a.y[2][i]) > .001f;
            CHECK(std::abs(a.y[0][i] + a.y[2][i] - (128 * b + i >= 200 ? .5f : 0.f)) < 1.e-6f);
        }
    }
    watched = false;
    stop = true;
    producer.join();
    CHECK(wet && updates.load() > 1);
}

#ifdef R14_REFERENCE_BANK
void parity(DSP &dsp, Bank bank, const float *keys, const float *filters, bool dump)
{
    sparc::r14::Renderer<3> ref;
    CHECK(ref.prepare({keys, filters, 750}) && dsp.prepare(bank));
    Audio a, r;
    Error error[3];
    std::ofstream candidate, reference;
    if (dump)
    {
        candidate.open("candidate.f32", std::ios::binary);
        reference.open("reference.f32", std::ios::binary);
    }
    unsigned seed = 17;
    auto random = [&]
    {
        seed = 1664525u * seed + 1013904223u;
        return (float(seed >> 8) / 16777216.f - .5f) * .2f;
    };
    for (int step = 0; step < 750; ++step)
    {
        Config c{};
        std::copy_n(keys + 10 * step, 10, c.key);
        if (step % 2) c.key[0] += .75f;
        sparc::r14::Config q;
        std::copy_n(c.key, 10, q.key);
        CHECK(ref.setConfig(q));
        watched = true;
        CHECK(dsp.setConfig(c));
        watched = false;
        for (int b = 0; b < 3; ++b)
        {
            for (int i = 0; i < 128; ++i)
            {
                a.left[i] = random();
                a.right[i] = random();
            }
            CHECK(ref.process(a.in, r.out));
            watched = true;
            CHECK(dsp.process(a.in, a.out));
            watched = false;
            for (int i = 0; i < 128; ++i)
                for (int s = 0; s < 3; ++s)
                {
                    error[s].add(r.y[s][i], a.y[s][i]);
                    if (dump)
                    {
                        candidate.write(reinterpret_cast<const char *>(&a.y[s][i]), sizeof(float));
                        reference.write(reinterpret_cast<const char *>(&r.y[s][i]), sizeof(float));
                    }
                }
        }
    }
    if (dump) CHECK(candidate.good() && reference.good());
    for (const auto &e : error)
        e.check("R14Bank");
}
#endif

void benchmark(DSP &dsp, Bank bank, const float *keys, bool dump, bool paced)
{
    constexpr int steps = 4000;
    std::vector<double> control(steps), audio(3 * steps);
    Audio a;
    for (int i = 0; i < 128; ++i)
    {
        a.left[i] = float(.2 * std::sin(i * .4));
        a.right[i] = float(.15 * std::cos(i * .3));
    }
    watched = true;
    CHECK(dsp.prepare(bank));
    watched = false;
    auto publish = [&](int t)
    {
        Config c{};
        std::copy_n(keys + 10 * ((t + 100) % 750), 10, c.key);
        watched = true;
        const auto start = Clock::now();
        CHECK(dsp.setConfig(c));
        const auto end = Clock::now();
        watched = false;
        if (t >= 0) control[t] = std::chrono::duration<double, std::micro>(end - start).count();
    };
    // Optional wall-clock run mirrors the reference's 1.5 ms control lead.
    // Only the harness waits. The measured intervals contain the DSP calls.
    const auto epoch = Clock::now() + std::chrono::milliseconds(10);
    auto waitForBlock = [&](int b, long long offset)
    {
        const auto due = epoch + std::chrono::nanoseconds(offset + 8000000LL * (b + 300) / 3);
        while (Clock::now() < due)
            std::this_thread::yield();
    };
    std::thread producer;
    if (paced)
        producer = std::thread(
            [&]
            {
                for (int t = -100; t < steps; ++t)
                {
                    waitForBlock(3 * t, 0);
                    publish(t);
                }
            });
    for (int b = -300; b < 3 * steps; ++b)
    {
        if (paced)
            waitForBlock(b, 1500000);
        else if (b % 3 == 0)
            publish(b / 3);
        watched = true;
        const auto begin = Clock::now();
        CHECK(dsp.process(a.in, a.out));
        const auto done = Clock::now();
        watched = false;
        if (b >= 0) audio[b] = std::chrono::duration<double, std::micro>(done - begin).count();
    }
    if (paced) producer.join();
    std::ofstream csv;
    if (dump)
    {
        csv.open("timings.csv");
        csv << "stage,new,p99_us,p999_us,budget_us\n";
    }
    auto report = [&](const char *label, std::vector<double> &v, double budget)
    {
        std::sort(v.begin(), v.end());
        const double p99 = v[v.size() * 99 / 100 - 1], p999 = v[v.size() * 999 / 1000 - 1];
        std::printf("%s n=%zu p99=%.2f us p99.9=%.2f us max=%.2f us over_budget=%zu\n", label, v.size(), p99,
                    p999, v.back(), size_t(v.end() - std::upper_bound(v.begin(), v.end(), budget)));
        if (dump) csv << label << "," << news.load() << "," << p99 << "," << p999 << "," << budget << "\n";
    };
    report("setConfig", control, 8000.);
    report("process", audio, 1.e6 * 128 / 48000);
    CHECK(!dump || csv.good());
}
} // namespace

int main(int argc, char **argv)
{
    bool dump = false, paced = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--dump") == 0)
            dump = true;
        else if (std::strcmp(argv[i], "--paced") == 0)
            paced = true;
        else
            return 2;
    }
    watched = true;
    ::operator delete(::operator new(17));
    ::operator delete[](::operator new[](64, std::align_val_t{64}), std::align_val_t{64});
    watched = false;
    CHECK(news.load() == 2);
    news = 0;

    auto dsp = std::make_unique<DSP>();
    admission();
    for (int outputs : {3, 5, 7})
        analytic(*dsp, outputs);
    concurrent(*dsp);

    constexpr int cells = 750, keyCount = cells * 10, filterCount = cells * 6 * DSP::taps;
    std::vector<float> data(keyCount + filterCount);
    float *filters = data.data() + keyCount;
#ifdef R14_REFERENCE_BANK
    std::ifstream file(R14_REFERENCE_BANK, std::ios::binary);
    CHECK(file.read(reinterpret_cast<char *>(data.data()), data.size() * sizeof(float)));
    CHECK(file.peek() == std::char_traits<char>::eof());
#else
    for (int j = 0; j < cells; ++j)
    {
        data[j * 10] = float(j);
        for (int i = 0; i < 6 * DSP::taps; ++i)
            filters[j * 6 * DSP::taps + i] = float((i + j) % 17 - 8) * .00002f;
    }
#endif
    auto bank = Bank::certify(data.data(), keyCount, filters, filterCount, 3);
    CHECK(bank && bank.driveBound() <= DSP::driveLimit);
    std::printf("48k/128 LCR cells=750 upper=%.9f\n", bank.driveBound());
#ifdef R14_REFERENCE_BANK
    CHECK(std::abs(bank.driveBound() - 1.967991) < .000002);
    parity(*dsp, bank, data.data(), filters, dump);
#endif
    benchmark(*dsp, bank, data.data(), dump, paced);
    std::printf("RT new=%u\n", news.load());
    CHECK(news.load() == 0);
    return 0;
}
