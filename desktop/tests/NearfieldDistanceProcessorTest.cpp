#include "../src/core/Spatialization/NearfieldDistanceProcessor.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#ifdef _MSC_VER
#include <malloc.h>
#endif

namespace
{
volatile unsigned allocations = 0;
}

void* operator new (std::size_t n)
{
    ++allocations;
    if (auto* p = std::malloc (n ? n : 1))
        return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n) { return ::operator new (n); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

void* operator new (std::size_t n, std::align_val_t alignment)
{
    ++allocations;
    const auto a = std::size_t (alignment);
#ifdef _MSC_VER
    auto* p = _aligned_malloc (n ? n : 1, a);
#else
    auto* p = std::aligned_alloc (a, ((n ? n : 1) + a - 1) / a * a);
#endif
    if (p)
        return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n, std::align_val_t a) { return ::operator new (n, a); }
void operator delete (void* p, std::align_val_t) noexcept
{
#ifdef _MSC_VER
    _aligned_free (p);
#else
    std::free (p);
#endif
}
void operator delete[] (void* p, std::align_val_t a) noexcept { ::operator delete (p, a); }
void operator delete (void* p, std::size_t, std::align_val_t a) noexcept { ::operator delete (p, a); }
void operator delete[] (void* p, std::size_t, std::align_val_t a) noexcept { ::operator delete (p, a); }

namespace
{
using Processor = xtc::spatial::NearfieldDistanceProcessor;
constexpr int B = Processor::blockSize, rate = Processor::sampleRateHz, sources = 16;
constexpr double pi = 3.141592653589793;
using Block = float[2 * B];
Processor processor;
Block audio[sources]{}, output{}, direct{}, early{};
const float* inputs[sources]{};

void require (bool ok, int line)
{
    if (!ok)
    {
        std::fprintf (stderr, "NearfieldDistanceProcessorTest failed at line %d\n", line);
        std::exit (1);
    }
}
#define CHECK(expr) require ((expr), __LINE__)

void lifecycle()
{
    const unsigned before = allocations;
    CHECK (!processor.process (inputs, output));
    CHECK (!processor.setConfig (0, {}));
    CHECK (processor.prepare (rate, B, 1));
    inputs[0] = audio[0];
    CHECK (!processor.process (inputs, output));
    CHECK (processor.setConfig (0, { 2, 0 }));
    CHECK (!processor.prepare (44100, B, 1));
    CHECK (!processor.prepare (rate, B / 2, 1));
    CHECK (!processor.prepare (rate, B, 0));
    CHECK (!processor.prepare (rate, B, sources + 1));
    CHECK (!processor.setConfig (-1, {}));
    CHECK (!processor.setConfig (1, {}));
    CHECK (!processor.setConfig (0, { 0.299, 0 }));
    CHECK (!processor.setConfig (0, { 3.01, 0 }));
    CHECK (!processor.setConfig (0, { 1, -1.01 }));
    CHECK (!processor.setConfig (0, { std::numeric_limits<double>::quiet_NaN(), 0 }));
    CHECK (!processor.setConfig (0, { 1, std::numeric_limits<double>::infinity() }));
    CHECK (!processor.process (nullptr, output));
    CHECK (!processor.process (inputs, nullptr));

    audio[0][0] = audio[0][1] = 1;
    CHECK (processor.process (inputs, output, direct, early));
    // At the reference radius the DVF is unity. Only 1/r and the air FIR remain.
    CHECK (std::abs (direct[8] - 0.013f) < 1e-6f);
    CHECK (std::abs (direct[10] - 0.474f) < 1e-6f);
    CHECK (std::abs (direct[12] - 0.013f) < 1e-6f);
    Block first{};
    std::memcpy (first, output, sizeof first);
    inputs[0] = nullptr;
    double earlyEnergy = 0, lateEnergy = 0;
    for (int i = 1; i < 24; ++i)
    {
        CHECK (processor.process (inputs, output, direct, early));
        for (int k = 0; k < 2 * B; ++k)
        {
            earlyEnergy += early[k] * early[k];
            if (i >= 9)
                lateEnergy += output[k] * output[k];
        }
    }
    CHECK (earlyEnergy > 0 && lateEnergy > 0);
    processor.reset();
    inputs[0] = audio[0];
    CHECK (processor.process (inputs, output));
    CHECK (std::memcmp (first, output, sizeof first) == 0);
    CHECK (allocations == before);
}

// One stereo checkpoint per block from the float64 oracle (direct + early + FDN).
// The coprime stride visits every position in a block, including both endpoints.
double checkReference()
{
    constexpr double expected[2 * B] = {
        0, 0, 0.0433751084, -0.03266964957, 0.01096975902, 0.02468345764, 0.02032672205, 0.00481952758,
        0.02514902164, -0.02412819553, 0.001438251397, 0.01916305928, -0.007105557796, -0.005727967124, 0.006942321546, 0.0110990162,
        -0.002740768797, 0.0431579154, -0.007623375312, -0.05437810128, 0.01452859353, 0.007531210545, 0.02277758494, -0.01792275519,
        -0.0201058869, 0.0008067335802, -0.01022933122, 0.01838921841, -0.04132126775, 0.01544559226, -0.01521016636, -0.008100488642,
        0.03051249155, -0.02762043594, 0.005337244695, 0.01518386818, -0.01818577654, 0.01295238413, 0.02505198567, -0.01548802415,
        -0.04358536026, 0.02942438428, 0.01104785444, 0.02629156544, -0.01241175346, -0.007029247306, 0.01095555789, -0.01662146892,
        -0.02139921418, -0.03979847654, 0.006747162411, -0.03361936212, -0.003283608057, -0.02285665393, -0.009798559006, -0.00275883881,
        -0.02204073804, -0.006145953772, -0.01803038906, 0.05185945894, 0.006814643727, 6.663805484e-05, -0.005947497998, -0.01883610234,
        0.01897426819, -0.00172282115, 0.006196392748, -0.03964845838, 0.004050392848, 0.0002130253203, -0.009256373036, 0.02817542122,
        -0.0158524381, 0.004969282843, 0.006889840777, -0.01542541649, 0.02734080424, 0.009092244223, -0.006671150009, 0.002451063594,
        -0.01494247822, 0.03425696148, -0.005136830814, -0.02926977125, 0.004592478051, 0.01352683373, -0.03787128052, -0.009792403457,
        -0.009926806044, -0.03678952368, 0.0004703351926, 0.05602255225, -0.008951401966, -0.02236808372, 0.0283930507, 0.01650994636,
        0.01764094303, 0.0007080122759, -0.01168786706, -0.03974054327, -0.009327507195, 0.02014945206, -0.0258938043, -0.04653245427,
        -0.003150209479, 0.005278575098, 0.01676735396, 0.03484997433, -0.0003644739779, 0.02128392478, 0.01458101308, 0.01551163457,
        0.01894169576, -0.03674430541, 0.0199546509, 0.01723362098, 0.02793744972, 0.01804695328, 0.01140630066, -0.01394539903,
        0.0428205519, 0.0394291964, 0.00589016525, -0.05288704262, 0.03384045803, -0.005570429388, 0.004641370471, 0.001562925464,
        -0.002499639453, 0.05412504529, -0.02313250761, 0.00181084392, -0.02657916591, -0.01331066788, -0.008379715064, -0.0447979074,
        -0.0479759121, -0.01995437861, -0.01314319871, 0.02580141665, 0.02217857996, -0.04522362261, 0.003055695634, -0.01637740994,
        -0.02113872567, 0.04223483374, 0.03433561486, 0.03117145357, -0.01703165986, 0.04982519294, 0.00976397879, -0.01522184203,
        0.009139279293, 0.03803262354, 0.02131253415, 0.003093387179, 0.00995044488, 0.02233542487, -0.0167973829, -0.02184570408,
        -0.0144069078, -0.006170459092, 0.0178248029, 0.02280063883, -0.04334758126, 0.01075891537, 0.01969850127, -0.02078093915,
        -0.009959647926, 0.01030368274, -0.02362022903, 0.03272524501, 0.01081035951, 0.03911337945, -0.01848493075, -0.02162695359,
        -0.003263240196, -0.008950655314, -0.06258412999, 0.004559577378, -0.007944569025, -0.002180830319, 0.04130577885, -0.01774736539,
        0.02551998846, -0.02426828335, -0.01691124404, -0.05569198057, -0.008796536326, 0.002160628412, -0.02181881385, 0.02259813099,
        -0.01021988462, 0.006747581279, -0.008815832688, -0.008951653204, 0.05842138442, -0.01545020671, -0.02080135585, -0.003559639875,
        -0.02422802883, -0.03396046075, 0.02991332242, -0.00356923671, -0.005205457234, -0.03016636665, 0.04026770006, -0.02627143632,
        -0.01356482247, 0.01819494218, -0.02880399965, 0.03415004272, -0.001187897236, 0.001219488161, -0.006126557342, 0.04208594454,
        -0.01306514532, -0.01236802163, 0.03570658877, 0.02506298242, 0.01685494123, -0.02737741617, 6.766207628e-05, 0.008697030925,
        -0.02225976299, -0.007346503821, 0.01660759321, 0.02237432392, -0.05848464507, -0.01289619813, -0.02113623327, -0.01541366621,
        0.01339313618, -0.01360690539, 0.02227858374, -0.02581521703, 0.005994558047, -0.01058776302, -0.01948854564, 0.03003881802,
        0.02329284333, 0.01258269212, -0.02785121676, 0.003884289139, -0.004396988401, -0.0412790584, 0.005745922622, -0.03252793226,
        0.003844644759, 0.009549208157, 0.02443124283, -0.009936256518, 0.0195515976, -0.02577257816, -0.03815455028, 0.03062875029,
    };
    const unsigned before = allocations;
    CHECK (processor.prepare (rate, B, sources));
    double signal = 0, error = 0;
    for (int block = 0; block < B; ++block)
    {
        for (int s = 0; s < sources; ++s)
        {
            const double d = 1.65 + 1.35 * std::cos ((block + 8 * s) * pi / 64);
            CHECK (processor.setConfig (s, { std::clamp (d, 0.3, 3.0), s / 7.5 - 1 }));
            inputs[s] = audio[s];
            for (int k = 0; k < 2 * B; ++k)
            {
                std::uint32_t a = (block * 2 * B + k + s * 23219) * 2654435761u;
                a = (a ^ (a >> 16)) * 2246822519u;
                audio[s][k] = float (int (a >> 16) - 32768) / 4194304.0f;
            }
        }
        CHECK (processor.process (inputs, output));
        for (int ear = 0; ear < 2; ++ear)
        {
            const double ref = expected[2 * block + ear];
            const double delta = output[2 * ((block * 73) % B) + ear] - ref;
            signal += ref * ref;
            error += delta * delta;
        }
    }
    CHECK (allocations == before);
    CHECK (signal > 0 && error <= signal * 1e-12);
    return 10 * std::log10 (signal / std::max (error, 1e-30));
}

void checkDistanceCues()
{
    // Axial 0.3 m is the worst 1 kHz case on the held-out grid. These
    // reference values are from the order-30 rigid sphere, relative to 2 m.
    constexpr double hz[] = { 40, 1000 }, sphereDb[] = { 6.62961301, 5.69039192 };
    double previousDrr = 100, previousArrival = 1000, previousTail = 0;
    Block impulse{};
    impulse[0] = impulse[1] = 1;
    for (double d : { 0.3, 1.0, 2.0, 3.0 })
    {
        CHECK (processor.prepare (rate, B, 1));
        CHECK (processor.setConfig (0, { d, 1 }));
        double dry = 0, reflections = 0, moment = 0, room = 0, tail = 0;
        std::complex<double> response[2][2]{};
        for (int i = 0; i < 225; ++i)
        {
            const float* slots[] = { i == 0 ? impulse : nullptr };
            CHECK (processor.process (slots, output, direct, early));
            for (int k = 0; k < 2 * B; ++k)
            {
                const int sample = i * B + k / 2;
                const double x = direct[k], er = early[k], wet = output[k] - x;
                dry += x * x;
                reflections += er * er;
                moment += er * er * sample;
                room += wet * wet;
                tail += (wet - er) * (wet - er);
                if (d == 0.3 && sample < 2048)
                    for (int f = 0; f < 2; ++f)
                        response[f][k % 2] += x * std::polar (1.0, -2 * pi * hz[f] * sample / rate);
            }
        }
        const double drr = 10 * std::log10 (dry / room);
        const double arrival = moment / reflections;
        CHECK (drr < previousDrr && arrival < previousArrival && tail > 0);
        if (d == 0.3)
        {
            CHECK (drr > 12);
            for (int f = 0; f < 2; ++f)
            {
                const double ild = 20 * std::log10 (std::abs (response[f][0] / response[f][1]));
                CHECK (std::abs (ild - sphereDb[f]) <= 0.16);
            }
        }
        else
            CHECK (std::abs (10 * std::log10 (tail / previousTail)) < 0.001);
        previousDrr = drr;
        previousArrival = arrival;
        previousTail = tail;
    }
    CHECK (previousDrr < 0);
}

struct Motion
{
    int clicks = 0, doppler = 0;
    double maxResidual = 0, maxCents = 0;

    void inspect (const float* x, int frames, int hz)
    {
        const double omega = 2 * pi * hz / rate;
        const double predict = 2 * std::cos (omega);
        for (int n = rate / 2; n < frames - rate / 2; ++n)
        {
            const double residual = std::abs (x[n - 1] + double (x[n + 1]) - predict * x[n]);
            CHECK (std::isfinite (residual));
            maxResidual = std::max (maxResidual, residual);
            clicks += residual > 0.001;
        }
        // 40 ms Hann demodulation, 10 ms hop. Keep absolute oscillator
        // phase across windows (250 Hz advances by 2.5 cycles per hop).
        using Complex = std::complex<double>;
        constexpr int window = 1920, hop = 480;
        Complex kernel[window];
        for (int k = 0; k < window; ++k)
            kernel[k] = std::polar (0.5 - 0.5 * std::cos (2 * pi * k / (window - 1)), -omega * k);
        Complex last{};
        for (int start = 55 * hop; start + window <= frames - 55 * hop; start += hop)
        {
            Complex z{};
            for (int k = 0; k < window; ++k)
                z += double (x[start + k]) * kernel[k];
            z *= std::polar (1.0, -omega * start);
            CHECK (std::abs (z) > 1e-5);
            if (start > 55 * hop)
            {
                const double df = std::abs (std::arg (z * std::conj (last))) * rate / (2 * pi * hop);
                const double cents = 1200 * std::log2 (1 + df / hz);
                maxCents = std::max (maxCents, cents);
                doppler += cents > 1;
            }
            last = z;
        }
    }
};

Motion checkMotion()
{
    constexpr int blocks = 3000, frames = blocks * B;
    static float tracks[4][frames];
    Motion result;
    for (int hz : { 250, 1000, 4000, 8000 })
        for (int reverse : { 0, 1 })
        {
            const unsigned before = allocations;
            CHECK (processor.prepare (rate, B, sources));
            for (int i = 0; i < blocks; ++i)
            {
                const double time = (reverse ? blocks - 1 - i : i) * double (B) / rate;
                const double phase = pi * std::clamp ((time - 0.75) / 6, 0.0, 1.0);
                const double d = std::clamp (1.65 - 1.35 * std::cos (phase), 0.3, 3.0);
                for (int s = 0; s < sources; ++s)
                {
                    inputs[s] = audio[s];
                    CHECK (processor.setConfig (s, { d, (reverse ? -1 : 1) * std::sin ((45 + 3 * s) * pi / 180) }));
                    for (int n = 0; n < B; ++n)
                    {
                        const double angle = 2 * pi * hz * (i * B + n) / rate + (s - 7.5) * 0.025;
                        audio[s][2 * n] = audio[s][2 * n + 1] = float (0.1 / sources * std::sin (angle));
                    }
                }
                CHECK (processor.process (inputs, output, direct));
                for (int n = 0; n < B; ++n)
                    for (int ear = 0; ear < 2; ++ear)
                    {
                        tracks[ear][i * B + n] = direct[2 * n + ear];
                        tracks[2 + ear][i * B + n] = output[2 * n + ear];
                    }
            }
            CHECK (allocations == before);
            for (const auto& track : tracks)
                result.inspect (track, frames, hz);
        }
    std::fprintf (stderr, "clicks=%d max_residual=%.9f doppler=%d max_cents=%.6f\n",
                  result.clicks, result.maxResidual, result.doppler, result.maxCents);
    CHECK (result.clicks == 0 && result.doppler == 0);
    return result;
}

void benchmark (double snr, const Motion& motion)
{
    using Clock = std::chrono::steady_clock;
    constexpr int blocks = 16000;
    constexpr double budget = 1e6 * B / rate;
    static double us[blocks];
    double sum = 0, energy = 0;
    int late = 0;
    const unsigned before = allocations;
    CHECK (processor.prepare (rate, B, sources));
    processor.reset();
    for (int s = 0; s < sources; ++s)
    {
        inputs[s] = audio[s];
        for (int k = 0; k < 2 * B; ++k)
            audio[s][k] = float (0.01 * std::sin ((s + 1) * pi * k / B));
    }
    for (int i = -512; i < blocks; ++i)
    {
        Processor::Config targets[sources];
        for (int s = 0; s < sources; ++s)
        {
            const double phase = (i + s * 128) * pi / 1024;
            targets[s] = { std::clamp (1.65 + 1.35 * std::cos (phase), 0.3, 3.0), std::sin (phase) };
        }
        const auto start = Clock::now();
        for (int s = 0; s < sources; ++s)
            CHECK (processor.setConfig (s, targets[s]));
        CHECK (processor.process (inputs, output));
        const auto end = Clock::now();
        if (i >= 0)
        {
            us[i] = std::chrono::duration<double, std::micro> (end - start).count();
            sum += us[i];
            late += us[i] > budget;
        }
        for (auto x : output)
            energy += x * x;
    }
    const unsigned observed = allocations - before;
    CHECK (energy > 0 && std::isfinite (energy));
    std::sort (us, us + blocks);
    std::printf (R"({"sources":%d,"blocks":%d,"budget_us":%.6f,"mean_us":%.3f,"p99_us":%.3f,)"
                 R"("p999_us":%.3f,"max_us":%.3f,"late":%d,"new":%u,"state_bytes":%zu,)"
                 R"("snr_db":%.5f,"clicks":%d,"doppler":%d})" "\n",
                 sources, blocks, budget, sum / blocks, us[15839], us[15983], us[blocks - 1],
                 late, observed, sizeof processor, snr, motion.clicks, motion.doppler);
    CHECK (observed == 0 && us[15983] < budget && late == 0);
}

// Optional binary replay for independent full-stream comparisons. Each job
// contains [blocks, slots, flags=0], then pairs of doubles and stereo blocks
// in block-major, slot-minor order. Return direct, early and mix per block.
void replay (const char* inputPath, const char* outputPath)
{
    auto* in = std::fopen (inputPath, "rb");
    CHECK (in);
    auto* out = std::fopen (outputPath, "wbx");
    CHECK (out);
    auto read = [in] (auto& value) { CHECK (std::fread (&value, sizeof value, 1, in) == 1); };
    int jobs;
    read (jobs);
    CHECK (jobs > 0);
    while (jobs-- > 0)
    {
        int blocks, count, flags;
        read (blocks);
        read (count);
        read (flags);
        CHECK (flags == 0 && blocks > 0 && processor.prepare (rate, B, count));
        for (int i = 0; i < blocks; ++i)
        {
            for (int s = 0; s < count; ++s)
            {
                Processor::Config cfg;
                read (cfg.distanceMetres);
                read (cfg.leftCosine);
                read (audio[s]);
                inputs[s] = audio[s];
                CHECK (processor.setConfig (s, cfg));
            }
            CHECK (processor.process (inputs, output, direct, early));
            for (const float* data : { direct, early, output })
                CHECK (std::fwrite (data, sizeof (Block), 1, out) == 1);
        }
    }
    CHECK (std::fgetc (in) == EOF && std::fclose (in) == 0 && std::fclose (out) == 0);
}
} // namespace

int main (int argc, char** argv)
{
    static_assert (sizeof (void*) == 8);
    if (argc == 4 && std::strcmp (argv[1], "--replay") == 0)
    {
        replay (argv[2], argv[3]);
        return 0;
    }
    CHECK (argc == 1);
    const auto before = allocations;
    ::operator delete (::operator new (16));
    ::operator delete (::operator new (32, std::align_val_t (32)), std::align_val_t (32));
    CHECK (allocations == before + 2);
    lifecycle();
    const double snr = checkReference();
    checkDistanceCues();
    const auto motion = checkMotion();
    benchmark (snr, motion);
}
