// Standalone: compile this file and BeatBacchXtcRenderer.cpp with /std:c++17 /O2 /EHsc.
// Optional parity mode: test.exe input.bin output.bin leftPeak rightPeak actual.bin rt.csv
// The first two files are the unmodified R2 BENCH input and reference output.
// For R3, replace leftPeak with R3 and zero-pad the compact bank to packedTaps.
// No calibration data or research source is required for the default test.
#include "../src/core/AdaptiveXtc/BeatBacchXtcRenderer.h"

#include "RealtimeTestSupport.h"

namespace
{
using DSP = xtc::adaptive::BeatBacchXtcRenderer;
using Bank = DSP::Bank;
using Matrix = std::array<float, DSP::taps * 4>;
constexpr int blocks = 12000, B = DSP::block, D = DSP::delay;
constexpr int packedTaps = DSP::taps + DSP::maxAlignment;
using Audio = float[blocks][2][B];
Audio input, reference, actual;
float packed[packedTaps][2][2];
double elapsed[blocks];
unsigned news[blocks];

Bank diagonal(float gain, int left = 0, int right = 0)
{
    Matrix h {};
    h[4 * D] = h[4 * D + 3] = gain;
    return Bank::certify(h.data(), h.size(), left, right);
}

void checkCertification()
{
    Matrix h {};
    CHECK(!Bank::certify(nullptr, h.size()));
    CHECK(!Bank::certify(h.data(), h.size()));
    CHECK(!diagonal(1, -1, 0) && !diagonal(1, 0, DSP::maxAlignment + 1));
    CHECK(diagonal(1.96f) && !diagonal(1.98f));
    h[4 * D] = 1;
    CHECK(!Bank::certify(h.data(), h.size() - 1));
    for (int j : {4 * D - 1, 4 * (D + DSP::activeTaps)})
    {
        h[j] = 1e-25f;
        CHECK(!Bank::certify(h.data(), h.size()));
        h[j] = 0;
    }
    h[4 * D + 1] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!Bank::certify(h.data(), h.size()));
    // Both row norms are below 1.97, but the matrix singular value is 2.
    std::fill_n(h.data() + 4 * D, 4, 1.f);
    CHECK(!Bank::certify(h.data(), h.size()));
    h = {};
    h[4 * D] = 1.1f;
    h[4 * (D + 1)] = -1.1f; // DC is zero, Nyquist is unsafe.
    CHECK(!Bank::certify(h.data(), h.size()));
}

void checkInputBoundaries()
{
    DSP dsp;
    for (double rate : {0., 1., 8000., 768000., 1.e7, std::numeric_limits<double>::infinity(),
                        std::numeric_limits<double>::quiet_NaN()})
        CHECK(!dsp.prepare(rate, 4096));
    const auto one = diagonal(1), half = diagonal(.5f);
    int invalid = 0;
    watching = true;
    CHECK(dsp.prepare(48000, 4096));
    for (int n : {1, 16, 32, 64, 128, 512, 4096})
        for (int pass = 0; pass < 16; ++pass)
        {
            float l[4096] {}, r[4096] {};
            l[0] = pass % 2 ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::denorm_min();
            r[n-1] = pass % 2 ? -std::numeric_limits<float>::infinity() : .125f;
            CHECK(dsp.setConfig(pass % 2 ? one : half));
            CHECK(dsp.process(l, r, l, r, n));
            for (int i = 0; i < n; ++i)
                invalid += !std::isfinite(l[i]) || !std::isfinite(r[i]);
        }
    watching = false;
    std::printf("boundary nonfinite frames=%d new=%u\n", invalid, allocations.load());
    CHECK(!invalid && !allocations.load());
}

void checkSwitch()
{
    const auto one = diagonal(1), half = diagonal(.5f), quarter = diagonal(.25f);
    const auto shifted = diagonal(1, 0, DSP::maxAlignment);
    DSP dsp;
    constexpr int N = 4 * DSP::interval;
    float l[N] {}, r[N] {};
    watching = true;
    CHECK(!dsp.setConfig(one));
    CHECK(!dsp.prepare(44100, B) && !dsp.prepare(48000, 0));
    CHECK(dsp.prepare(48000, N));
    CHECK(!dsp.process(l, r, l, r));
    CHECK(dsp.setConfig(shifted));
    CHECK(!dsp.process(l, r, l, l) && !dsp.process(l, r, l, r, N + 1));
    l[0] = r[0] = 1;
    CHECK(dsp.process(l, r, l, r, N));
    for (int j = 0; j < N; ++j)
    {
        CHECK(l[j] == float(j == D + DSP::maxAlignment));
        CHECK(r[j] == float(j == D));
    }
    CHECK(dsp.setConfig(one));
    dsp.reset();
    std::fill_n(l, N, 1.f);
    std::fill_n(r, N, -1.f);
    CHECK(dsp.process(l, r, l, r, 37));
    CHECK(dsp.setConfig(quarter) && dsp.setConfig(half) && !dsp.setConfig({}));
    CHECK(dsp.process(l + 37, r + 37, l + 37, r + 37, N - 37));
    for (int j = 0; j < N; ++j)
    {
        const double u = std::clamp(double(j - DSP::interval) / (DSP::interval - 1), 0., 1.);
        const double expected = j < D ? 0 : .75 + .25 * std::cos(3.141592653589793 * u);
        CHECK(std::abs(l[j] - expected) < 1e-6 && r[j] == -l[j]);
    }
    CHECK(dsp.setConfig(one) && dsp.process(l, r, l, r));
    dsp.reset(); // During the fade, retain the destination and flush history.
    std::fill_n(l, N, 1.f);
    CHECK(dsp.process(l, r, l, r, N));
    for (int j = 0; j < N; ++j) CHECK(l[j] == float(j >= D));
    CHECK(!dsp.prepare(96000, N) && !dsp.process(l, r, l, r));
    watching = false;
}

// Exercise both sides of the identity fast path with the last possible
// cross tap. Neither a short prefix scan nor a tolerance is sufficient.
void checkIdentityTail()
{
    for (bool causal : {false, true})
    {
        Matrix h {};
        const int base = causal ? 0 : D;
        h[4 * base] = h[4 * base + 3] = 1;
        const auto certify = [&] {
            return causal ? Bank::certifyR3(h.data(), 4 * DSP::activeTaps)
                          : Bank::certify(h.data(), h.size());
        };
        const auto unit = certify();
        constexpr float tiny = 0x1p-25f;
        h[4 * (base + DSP::activeTaps - 1) + 1] = tiny;
        const auto almost = certify();
        DSP dsp;
        constexpr int N = D + DSP::activeTaps;
        CHECK(dsp.prepare(48000, N));
        for (bool tail : {false, true})
        {
            float l[N] {}, r[N] {};
            r[0] = 1;
            watching = true;
            CHECK(dsp.setConfig(tail ? almost : unit));
            dsp.reset();
            CHECK(dsp.process(l, r, l, r, N));
            watching = false;
            CHECK(r[base] == 1 && l[base + DSP::activeTaps - 1] == (tail ? tiny : 0));
        }
    }
}

void checkConcurrent()
{
    const auto one = diagonal(1), half = diagonal(.5f);
    DSP dsp;
    CHECK(dsp.prepare(48000, B) && dsp.setConfig(one));
    std::atomic<bool> running {true};
    std::atomic<unsigned> published {0};
    std::thread producer([&] {
        watching = true;
        while (running.load())
        {
            CHECK(dsp.setConfig(published.load() % 2 ? half : one));
            ++published;
        }
        watching = false;
    });
    float x[B], l[B], r[B];
    std::fill_n(x, B, 1.f);
    while (!published.load()) std::this_thread::yield();
    watching = true;
    float previous = 0;
    for (int b = 0; b < 1500; ++b)
    {
        CHECK(dsp.process(x, x, l, r));
        for (int i = 0; i < B; ++i)
        {
            const int j = b * B + i;
            CHECK(l[i] == r[i]);
            if (j < D) CHECK(l[i] == 0);
            else CHECK(l[i] >= .5f && l[i] <= 1.f);
            if (j > D) CHECK(std::abs(l[i] - previous) < .0021f);
            previous = l[i];
        }
    }
    watching = false;
    running = false;
    producer.join();
    CHECK(published.load() > 1);
}

void generate()
{
    std::mt19937 rng(2719);
    std::uniform_real_distribution<float> uniform(-1, 1);
    for (auto& pair : input)
        for (auto& channel : pair)
            for (float& x : channel) x = uniform(rng) * .32f;
    for (int s = 0; s < 2; ++s)
    {
        const int start = D + (s ? 448 : 0);
        for (int k = 0; k < DSP::activeTaps; ++k)
            for (int i = 0; i < 2; ++i)
                packed[start + k][s][i] = uniform(rng) * .003f;
        packed[start][s][s] = 1;
        for (int j = start; j < blocks * B; ++j)
        {
            double y = 0;
            for (int k = 0; k < DSP::activeTaps && start + k <= j; ++k)
            {
                const int t = j - start - k;
                for (int i = 0; i < 2; ++i)
                    y += double(packed[start + k][s][i]) * input[t / B][i][t % B];
            }
            reference[j / B][s][j % B] = float(y);
        }
    }
}

Bank unpack(int left, int right)
{
    Matrix matrix {};
    CHECK(left >= 0 && right >= 0 && std::abs(left - right) <= DSP::maxAlignment);
    for (int s = 0; s < 2; ++s)
    {
        const int shift = (std::max)(left, right) - (s ? right : left);
        for (int k = 0; k < packedTaps; ++k)
            for (int i = 0; i < 2; ++i)
            {
                if (k < shift || k >= shift + DSP::taps) CHECK(packed[k][s][i] == 0);
                else matrix[4 * (k - shift) + 2 * s + i] = packed[k][s][i];
            }
    }
    return Bank::certify(matrix.data(), matrix.size(), left, right);
}

void checkImpulse(const Bank& bank)
{
    DSP dsp;
    watching = true;
    CHECK(dsp.prepare(48000, packedTaps) && dsp.setConfig(bank));
    for (int i = 0; i < 2; ++i)
    {
        dsp.reset();
        float x[2][packedTaps] {};
        x[i][0] = 1;
        CHECK(dsp.process(x[0], x[1], x[0], x[1], packedTaps));
        for (int s = 0; s < 2; ++s)
            for (int k = 0; k < packedTaps; ++k)
            {
                CHECK(x[s][k] == packed[k][s][i]);
                if (k < (s ? bank.rightLatency() : bank.leftLatency())) CHECK(x[s][k] == 0);
            }
    }
    watching = false;
}

void checkFragmented(const Bank& bank)
{
    DSP dsp;
    watching = true;
    CHECK(dsp.prepare(48000, 257) && dsp.setConfig(bank));
    constexpr int n = 24 * B;
    float l[n], r[n];
    for (int j = 0; j < n; ++j)
    {
        l[j] = input[j / B][0][j % B];
        r[j] = input[j / B][1][j % B];
    }
    for (int j = 0; j < n;)
    {
        const int chunk = (std::min)(n - j, 1 + (j * 17 + 11) % 257);
        CHECK(dsp.process(l + j, r + j, l + j, r + j, chunk));
        j += chunk;
    }
    for (int j = 0; j < n; ++j)
    {
        CHECK(l[j] == actual[j / B][0][j % B]);
        CHECK(r[j] == actual[j / B][1][j % B]);
    }
    watching = false;
}

void benchmark(const Bank& bank, bool switching)
{
    using Clock = std::chrono::steady_clock;
    float bypass[4 * DSP::activeTaps] {};
    bypass[0] = bypass[3] = 1;
    const auto dry = !bank.leftLatency() ? Bank::certifyR3(bypass, std::size(bypass))
                                         : diagonal(1, bank.rightLatency(), bank.leftLatency());
    DSP dsp;
    watching = true;
    CHECK(dsp.prepare(48000, B) && dsp.setConfig(bank));
    dsp.reset();
    for (int b = 0; b < blocks; ++b)
    {
        const auto count = allocations.load();
        // The R3 parity stream contains four independent eight-second clips.
        if (!bank.leftLatency() && b % 3000 == 0) dsp.reset();
        const auto begin = Clock::now();
        if (switching && b && b % 3 == 0) CHECK(dsp.setConfig(b % 6 ? dry : bank));
        CHECK(dsp.process(input[b][0], input[b][1], actual[b][0], actual[b][1]));
        const auto end = Clock::now();
        news[b] = allocations.load() - count;
        elapsed[b] = std::chrono::duration<double, std::micro>(end - begin).count();
    }
    watching = false;
    double sorted[blocks];
    std::copy_n(elapsed, blocks, sorted);
    std::sort(sorted, sorted + blocks);
    std::printf("%s 48000 Hz x %d x %d: new=%u p99=%.3f p99.9=%.3f max=%.3f us\n",
                switching ? "switch" : "fixed", B, blocks, allocations.load(),
                sorted[11879], sorted[11987], sorted[blocks - 1]);
    CHECK(!allocations.load() && sorted[blocks - 1] <= B * 1e6 / 48000);
#if defined(NDEBUG) && ((defined(_MSC_VER) && defined(_M_X64)) || (defined(__AVX2__) && defined(__FMA__)))
    CHECK(sorted[11987] <= 30.);
#endif
}
} // namespace

int main(int argc, char** argv)
{
    CHECK(argc == 1 || argc == 7);
    checkCertification();
    float compact[4 * DSP::activeTaps] {};
    compact[0] = compact[3] = 1;
    compact[5] = .125f;
    const auto r3 = Bank::certifyR3(compact, std::size(compact));
    CHECK(r3 && !r3.leftLatency() && !r3.rightLatency());
    CHECK(!Bank::certifyR3(compact, std::size(compact)-1));
    DSP zero;
    float left[129]{}, right[129]{};
    right[0] = 1;
    CHECK(zero.prepare(48000, 129) && zero.setConfig(r3));
    CHECK(zero.process(left, right, left, right, 129));
    CHECK(right[0] == 1 && left[0] == 0 && left[1] == .125f);
    compact[0] = 1.33f;
    CHECK(!Bank::certifyR3(compact, std::size(compact)));
    compact[0] = 1;
    compact[4] = 1.1f;
    CHECK(!Bank::certifyR3(compact, std::size(compact)));
    compact[4] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!Bank::certifyR3(compact, std::size(compact)));
    checkInputBoundaries();
    checkSwitch();
    checkIdentityTail();
    checkConcurrent();
    if (argc == 1) generate();
    else
    {
        std::ifstream in(argv[1], std::ios::binary), ref(argv[2], std::ios::binary);
        CHECK(in.read(reinterpret_cast<char*>(input), sizeof input));
        CHECK(in.read(reinterpret_cast<char*>(packed), sizeof packed));
        CHECK(ref.read(reinterpret_cast<char*>(reference), sizeof reference));
        CHECK(in.peek() == EOF && ref.peek() == EOF);
    }
    const bool causal = argc == 7 && std::string(argv[3]) == "R3";
    if (causal) std::memcpy(compact, packed, sizeof compact);
    const auto bank = causal ? Bank::certifyR3(compact, std::size(compact)) : argc == 1 ? unpack(448, 0) : unpack(std::stoi(argv[3]), std::stoi(argv[4]));
    CHECK(bank && bank.driveBound() <= DSP::driveLimit);
    checkImpulse(bank);
    std::printf("onsets=%d,%d pre=0 drive_bound=%.8f\n",
                bank.leftLatency(), bank.rightLatency(), bank.driveBound());
    benchmark(bank, false);
    checkFragmented(bank);
    double signal = 0, noise = 0;
    for (int b = 0; b < blocks; ++b)
        for (int s = 0; s < 2; ++s)
            for (int j = 0; j < B; ++j)
            {
                const double y = reference[b][s][j], e = actual[b][s][j] - y;
                signal += y * y;
                noise += e * e;
            }
    CHECK(signal > 0 && std::isfinite(signal) && std::isfinite(noise));
    const double snr = noise == 0 ? std::numeric_limits<double>::infinity() : 10 * std::log10(signal / noise);
    std::printf("%s SNR=%.3f dB\n", argc == 1 ? "synthetic double" : causal ? "R3-C" : "R2", snr);
    CHECK(snr >= 120);
    if (argc == 7)
    {
        std::ofstream out(argv[5], std::ios::binary), log(argv[6]);
        CHECK(out.write(reinterpret_cast<const char*>(actual), sizeof actual));
        log << "p99_us,budget_us,new\n";
        for (int b = 0; b < blocks; ++b) log << elapsed[b] << ",2666.666667," << news[b] << '\n';
        CHECK(out.flush() && log.flush());
    }
    benchmark(bank, true);
    return 0;
}
