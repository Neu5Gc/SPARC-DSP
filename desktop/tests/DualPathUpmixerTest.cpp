#include "DualPathUpmixer.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#ifdef _DEBUG
#include <crtdbg.h>
#endif

using namespace xtc::spatial;
namespace
{
bool watching = false;
int news = 0, crt = 0;
#ifdef _DEBUG
int __cdecl hook (int op, void*, size_t, int, long, const unsigned char*, int)
{
    if (watching && (op == _HOOK_ALLOC || op == _HOOK_REALLOC))
        ++crt;
    return 1;
}
#endif
void require (bool ok)
{
    if (!ok)
    {
        std::fprintf (stderr, "DualPath check failed\n");
        std::exit (1);
    }
}
} // namespace
void* operator new (size_t size)
{
    if (watching)
        ++news;
    if (auto p = std::malloc (size ? size : 1))
        return p;
    throw std::bad_alloc ();
}
void* operator new[] (size_t n)
{
    return ::operator new (n);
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

namespace
{
constexpr int rate = 48000, hop = 128, length = 8 * rate;
constexpr double omega = 6.283185307179586 / rate;
using Audio = std::vector<std::vector<float>>;
Audio input (2, std::vector<float> (length + hop));
std::vector<float> output (24 * (length + hop));
DualPathUpmixer dsp;

SpatialLayout layoutFor (int count, bool home)
{
    SpatialLayout layout;
    auto ring = [&] (std::initializer_list<int> angles, double elevation = 0) {
        for (auto a : angles)
            layout.channels.push_back ({"", "", double (a), elevation});
    };
    if (home)
        ring ({23, -37, 3, 105, -121});
    else if (count == 22)
    {
        ring ({0, 30, -30, 60, -60, 90, -90, 135, -135, 180});
        ring ({0, 45, -45, 90, -90, 135, -135, 180}, 40);
        ring ({0}, 90);
        ring ({0, 45, -45}, -30);
        layout.channels.push_back ({"LFE1", "", 0, 0, 1, true});
        layout.channels.push_back ({"LFE2", "", 0, 0, 1, true});
    }
    else
    {
        ring ({30, -30, 0});
        if (count == 5)
            ring ({100, -100});
        if (count >= 11)
            ring ({90, -90, 150, -150});
        if (count == 11)
            ring ({36, -36, 144, -144}, 40);
        if (count == 15)
        {
            ring ({60, -60});
            ring ({36, -36, 84, -84, 144, -144}, 40);
        }
    }
    return layout;
}

double dot (const float* a, const float* b, int size)
{
    double sum = 0;
    for (int i = 0; i < size; ++i)
        sum += double (a[i]) * b[i];
    return sum;
}

// Cycle 8 negativeN: 20 ms pairs above -30 dB locally and -60 dB globally.
double negative (const float* const* x, int channels)
{
    constexpr int window = 960;
    double energy[length / window][24]{}, peak = 0;
    for (int w = 0; w < length / window; ++w)
        for (int j = 0; j < channels; ++j)
        {
            auto p = x[j] + window * w;
            energy[w][j] = dot (p, p, window);
            peak = std::max (peak, energy[w][j]);
        }
    int pairs = 0, bad = 0;
    for (int w = 0; w < length / window; ++w)
    {
        auto e = energy[w];
        double floor = std::max (peak * 1e-6, *std::max_element (e, e + channels) * .001);
        for (int i = 0; i < channels; ++i)
            for (int j = 0; j < i; ++j)
                if (e[i] > floor && e[j] > floor)
                {
                    ++pairs;
                    if (dot (x[i] + window * w, x[j] + window * w, window) < -.3 * std::sqrt (e[i] * e[j]))
                        ++bad;
                }
    }
    require (pairs > 0);
    return 100. * bad / pairs;
}

void checkConfiguration ()
{
    SpatialLayout layout;
    float left[hop]{}, right[hop]{}, buffer[24 * hop]{};
    left[0] = right[0] = .5f;
    require (!dsp.process (left, right, buffer));
    for (int n = 1; n <= 25; ++n)
    {
        layout.channels.push_back ({"", "", std::remainder (137.5 * n, 360.), double (n % 5 * 10)});
        watching = true;
        bool accepted = dsp.setConfig (layout);
        require (accepted == (n >= 3 && n <= 24));
        if (accepted)
        {
            require (!dsp.prepare (44100, layout));
            require (!dsp.process (left, right, buffer, hop - 1));
            require (dsp.process (left, right, buffer));
            require (dsp.process (left, right, buffer));
            for (int i = 0; i < n * hop; ++i)
                require (std::isfinite (buffer[i]));
            dsp.reset ();
            float zero[hop]{};
            require (dsp.process (zero, zero, buffer));
            for (int i = 0; i < n * hop; ++i)
                require (buffer[i] == 0.f);
        }
        watching = false;
    }
}

// Mono drive isolates the corrected front vector from the residual path.
void checkHomeMoment (const SpatialLayout& layout)
{
    double worst = 0;
    for (int f : {200, 1000, 3600, 8000})
    {
        float mono[hop], out[5 * hop];
        double energy[3]{};
        watching = true;
        dsp.reset ();
        for (int b = 0; b < 77; ++b)
        {
            for (int i = 0; i < hop; ++i)
                mono[i] = float (.1 * sin (omega * f * (b * hop + i)));
            require (dsp.process (mono, mono, out));
            if (b < 2)
                continue;
            for (int j = 0; j < 3; ++j)
                energy[j] += dot (out + j * hop, out + j * hop, hop);
            require (dot (out + 3 * hop, out + 3 * hop, 2 * hop) == 0);
        }
        watching = false;
        double lateral = 0, forward = 0;
        for (int j = 0; j < 3; ++j)
        {
            double angle = layout.channels[j].azimuthDegrees * 3.141592653589793 / 180;
            lateral += energy[j] * sin (angle);
            forward += energy[j] * cos (angle);
        }
        require (forward > 0);
        worst = std::max (worst, std::abs (atan2 (lateral, forward) * 180 / 3.141592653589793));
    }
    std::printf ("Home mono maximum |rE azimuth| %.5f degrees\n", worst);
    require (worst < .05);
}

void check (int count, const char* name, bool home = false)
{
    auto layout = layoutFor (count, home);
    const int channels = int (layout.channels.size ());
    const float weights[] = {.76f, 1.08f, .92f, .87f, 1.12f};
    watching = true;
    require (dsp.prepare (rate, layout, home ? weights : nullptr));
    require (dsp.setConfig (layout, home ? weights : nullptr));
    watching = false;
    if (home)
        checkHomeMoment (layout);
    double worst = 0, sidebands = -300, delta = 0, elapsed = 0;
    std::mt19937 generator (2517);
    std::uniform_real_distribution<float> noise (-.1f, .1f);
    for (int f : {0, -1, 440, 890, 997, 1140, 3900})
    {
        int size = f == -1 ? length : 2 * rate;
        for (int i = 0; i < size; ++i)
        {
            double t = omega * i;
            if (f == 0)
            {
                input[0][i] = noise (generator);
                input[1][i] = noise (generator);
            }
            else if (f == -1)
            {
                input[0][i] =
                    float (.04 * (sin (440 * t) + sin (550 * t + 1) + sin (660 * t + 2) + sin (880 * t + 3)));
                input[1][i] = float (.03 * (cos (550 * t) + cos (880 * t) + cos (990 * t)));
            }
            else
            {
                input[0][i] = float (.1 * sin (f * t));
                input[1][i] = float (.01 * sin (f * t));
            }
        }
        for (auto& x : input)
            std::fill_n (x.data () + size, hop, 0.f);
        const int stride = size + hop;
        std::fill_n (output.data (), stride * channels, NAN);
        watching = true;
        dsp.reset ();
        auto start = std::chrono::steady_clock::now ();
        for (int i = 0; i <= size; i += hop)
            require (dsp.process (input[0].data () + i, input[1].data () + i, output.data () + i, stride));
        auto stop = std::chrono::steady_clock::now ();
        watching = false;
        elapsed = std::max (elapsed, std::chrono::duration<double, std::micro> (stop - start).count () /
                                         (size / hop + 1));
        const float* y[24]{};
        double total = 0;
        for (int j = 0; j < channels; ++j)
        {
            y[j] = output.data () + j * stride + hop;
            double power = dot (y[j], y[j], size);
            require (std::isfinite (power) && (j < count ? power > 0 : power == 0));
            total += power;
        }
        double reference = 0;
        for (auto& x : input)
            reference += dot (x.data (), x.data (), size);
        worst = std::max (worst, std::abs (10 * log10 (total / reference)));
        if (f == -1)
        {
            const float* x[] = {input[0].data (), input[1].data ()};
            delta = negative (y, count) - negative (x, 2);
        }
        if (f > 0)
        {
            // Coherent one-second projection. All non-carrier energy bounds any sideband.
            double sine[24]{}, cosine[24]{};
            for (int i = 0; i < rate; ++i)
            {
                double s = sin (omega * f * i), c = cos (omega * f * i);
                for (int j = 0; j < count; ++j)
                {
                    sine[j] += s * y[j][i + rate / 2];
                    cosine[j] += c * y[j][i + rate / 2];
                }
            }
            for (int j = 0; j < count; ++j)
            {
                double carrier = 2 * (sine[j] * sine[j] + cosine[j] * cosine[j]) / rate;
                auto p = y[j] + rate / 2;
                require (carrier > 0);
                sidebands =
                    std::max (sidebands, 10 * log10 (std::max (1e-15, dot (p, p, rate) / carrier - 1)));
            }
        }
    }
    std::printf ("%s worst %.6f dB, %.2f dBc, delta %.4f pp, slowest mean %.3f us\n", name, worst, sidebands,
                 delta, elapsed);
    require (worst < .05 && sidebands <= -60 && delta <= 0);
#ifndef _DEBUG
    require (elapsed < 25);
#endif
}
} // namespace

int main ()
{
    static_assert (sizeof (void*) == 8);
#ifdef _DEBUG
    _CrtSetAllocHook (hook);
#endif
    watching = true;
    void* volatile probe = ::operator new (37);
    ::operator delete (probe);
    watching = false;
    require (news > 0);
#ifdef _DEBUG
    require (crt > 0);
#endif
    news = crt = 0;
    checkConfiguration ();
    check (3, "3.0");
    check (5, "5.0");
    check (11, "7.0.4");
    check (15, "9.0.6");
    check (22, "22.2");
    check (5, "Home", true);
#ifdef _DEBUG
    _CrtSetAllocHook (nullptr);
    std::printf ("Optimized CRT audit new=%d CRT=%d\n", news, crt);
#else
    std::printf ("Release new=%d\n", news);
#endif
    require (!news && !crt);
}
