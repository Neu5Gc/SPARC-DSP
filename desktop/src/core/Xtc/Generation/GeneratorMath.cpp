#include "GeneratorMath.h"
#include "GeneratorSettings.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace xtc::generation::math
{
namespace
{
constexpr double pi = 3.1415926535897932384626433832795;
bool powerOfTwo (std::size_t n) { return n >= 2 && (n & (n - 1)) == 0; }
void require (bool ok, const char* why) { if (!ok) throw std::invalid_argument(why); }
void fft (std::vector<Complex>& a, bool inverse)
{
    const auto n = a.size();
    for (std::size_t i=1,j=0;i<n;++i)
    {
        auto bit=n>>1; for (;j&bit;bit>>=1) j^=bit; j^=bit;
        if (i<j) std::swap(a[i],a[j]);
    }
    for (std::size_t length=2;length<=n;length<<=1)
    {
        const auto step=std::polar(1.0,(inverse?2.0:-2.0)*pi/(double)length);
        for (std::size_t start=0;start<n;start+=length)
        {
            Complex w=1.0;
            for (std::size_t j=0;j<length/2;++j)
            {
                const auto u=a[start+j],v=a[start+j+length/2]*w;
                a[start+j]=u+v; a[start+j+length/2]=u-v; w*=step;
            }
        }
    }
    if (inverse) for (auto& v:a) v/=(double)n;
}
}
Spectrum spectrumFromImpulses (const Impulses& impulses,std::size_t n)
{
    require(powerOfTwo(n) && n>=4,"FFT size must be a power of two >= 4.");Spectrum out(n/2+1);
    for(int c=0;c<4;++c)
    {
        require(impulses[c].size()<=n,"Impulse exceeds FFT size; truncation is forbidden.");std::vector<Complex> data(n);
        for(std::size_t i=0;i<impulses[c].size();++i){require(std::isfinite(impulses[c][i]),"Nonfinite impulse.");data[i]=impulses[c][i];}
        fft(data,false);for(std::size_t f=0;f<out.size();++f)out[f][c]=data[f];
        out.front()[c]={out.front()[c].real(),0};out.back()[c]={out.back()[c].real(),0};
    }
    return out;
}

namespace
{
constexpr int lowPassTaps = finalTaps - matrixTaps + 1;
constexpr int origin = matrixTaps - 1;

void checkCancel (const std::function<bool()>& cancelled)
{
    if (cancelled && cancelled())
        throw std::runtime_error ("XTC design cancelled.");
}

// Minimum-phase reconstruction of a 21 kHz windowed sinc. Both ears and all
// tracking positions use the identical low-pass, with no extra output trim.
const std::vector<double>& lowPass()
{
    static const auto taps = []
    {
        constexpr std::size_t n = 65536;
        constexpr double cutoff = 21000.0 / sampleRate;
        std::vector<Complex> data (n);
        for (int i = 0; i < lowPassTaps; ++i)
        {
            const auto a = 2 * pi * i / (lowPassTaps - 1);
            const auto w = 0.35875 - 0.48829 * std::cos (a) + 0.14128 * std::cos (2 * a)
                           - 0.01168 * std::cos (3 * a);
            const int t = i - lowPassTaps / 2;
            data[i] = w * (t == 0 ? 2 * cutoff : std::sin (2 * pi * cutoff * t) / (pi * t));
        }
        fft (data, false);
        for (auto& x : data)
            x = std::log (std::max (1.0e-9, std::abs (x)));
        fft (data, true);
        // Fold negative quefrencies onto positive ones, leaving DC and Nyquist.
        for (std::size_t i = 1; i < n / 2; ++i)
        {
            data[i] = data[i].real() + data[n - i].real();
            data[n - i] = 0;
        }
        fft (data, false);
        for (auto& x : data)
            x = std::exp (x);
        fft (data, true);
        std::vector<double> result (lowPassTaps);
        for (int i = 0; i < lowPassTaps; ++i)
            result[i] = data[i].real();
        return result;
    }();
    return taps;
}

// At each trial delay, project the cross path onto the delayed direct
// response. No division by individual direct bins, which can contain nulls.
RacePath fitPath (const Spectrum& plant, int ear, const std::function<bool()>& cancelled)
{
    const auto step = sampleRate / (2.0 * (plant.size() - 1));
    const auto first = static_cast<std::size_t> (std::ceil (200 / step));
    const auto last = static_cast<std::size_t> (std::floor (3000 / step));
    const int direct = 3 * ear;
    double peak = 0;
    for (auto k = first; k <= last; ++k)
        peak = std::max (peak, std::norm (plant[k][direct]));
    require (peak > 0, "RACE needs two audible direct paths in the fit band.");

    struct Sample { double radiansPerUs; Complex projection; };
    std::vector<Sample> samples;
    double weight = 0;
    for (auto k = first; k <= last; ++k)
    {
        const auto d = plant[k][direct];
        if (std::norm (d) < peak * 0.001)
            continue;
        const double w = 1.0 / k;
        weight += w * std::norm (d);
        samples.push_back ({ 2 * pi * step * k * 1.0e-6, w * std::conj (d) * plant[k][ear + 1] });
    }
    require (samples.size() >= 8 && weight > 0, "RACE needs eight usable bins per ear.");

    RacePath best;
    double bestProjection = 0;
    auto trial = [&] (double us)
    {
        checkCancel (cancelled);
        double sum = 0;
        for (const auto& s : samples)
            sum += (s.projection * std::polar (1.0, s.radiansPerUs * us)).real();
        if (sum > bestProjection)
        {
            bestProjection = sum;
            best = { std::min (0.95, sum / weight), us };
        }
    };
    for (int us = 0; us <= 900; us += 10)
        trial (us);
    for (const auto stepUs : { 1.0, 0.1, 0.01, 0.001, 0.0001 })
    {
        const auto centre = best.delayUs;
        for (int i = -9; i <= 9; ++i)
            trial (std::clamp (centre + i * stepUs, 0.0, 900.0));
    }
    return best;
}

// Ridge regression with the physical ipsilateral responses as targets.
// Expand adj(A* A + lambda I) A* using det(A), avoiding subtraction of
// nearly equal Gram products for almost coincident speaker responses.
Matrix ridge (const Matrix& a, double lambda)
{
    const auto det = a[0] * a[3] - a[1] * a[2];
    const double trace = std::norm (a[0]) + std::norm (a[1]) + std::norm (a[2]) + std::norm (a[3]);
    const double den = std::norm (det) + lambda * (trace + lambda);
    require (std::isfinite (den) && den > 0, "Degenerate regularized inverse.");
    const auto c = std::conj (det);
    return { (c * a[3] + lambda * std::conj (a[0])) * a[0] / den,
             (-c * a[1] + lambda * std::conj (a[2])) * a[3] / den,
             (-c * a[2] + lambda * std::conj (a[1])) * a[0] / den,
             (c * a[0] + lambda * std::conj (a[3])) * a[3] / den };
}

Matrix race (const std::array<RacePath, 2>& paths, double radiansPerUs)
{
    const auto l = std::polar (paths[0].gain, -radiansPerUs * paths[0].delayUs);
    const auto r = std::polar (paths[1].gain, -radiansPerUs * paths[1].delayUs);
    const auto diagonal = 1.0 / (1.0 - l * r);
    return { diagonal, -l * diagonal, -r * diagonal, diagonal };
}
} // namespace

std::vector<Complex> lowPassSpectrum (std::size_t n)
{
    require (powerOfTwo (n) && n >= lowPassTaps, "Invalid low-pass FFT size.");
    std::vector<Complex> data (n);
    const auto& taps = lowPass();
    std::copy (taps.begin(), taps.end(), data.begin());
    fft (data, false);
    data.resize (n / 2 + 1);
    return data;
}

PointSolution solvePoint (const Spectrum& plant, const Settings& settings,
                          const std::function<bool()>& cancelled)
{
    checkCancel (cancelled);
    require (publicStereoSupported (settings), "Unsupported stereo XTC settings.");
    const auto n = 2 * (plant.size() - 1);
    require (powerOfTwo (n) && n >= 2 * matrixTaps, "Invalid plant FFT support.");
    double energy = 0;
    for (const auto& m : plant)
        for (auto z : m)
            energy += std::norm (z);
    require (std::isfinite (energy) && energy > 0, "Silent or nonfinite XTC plant.");

    PointSolution result;
    const bool isRace = settings.kind == GeneratorKind::race;
    if (isRace)
    {
        for (int i = 0; i < 2; ++i)
        {
            result.paths[i] = settings.raceModel == RaceModel::manual
                ? RacePath { std::pow (10.0, settings.raceAttenuationDb[i] / 20), settings.raceDelayUs[i] }
                : fitPath (plant, i, cancelled);
            require (result.paths[i].gain <= 0.95000000001, "RACE feedback exceeds the stability limit.");
        }
    }
    else
    {
        result.lambda = settings.relativeRegularization * (energy / (2 * plant.size()));
        require (result.lambda > 0, "Regularization is below numerical precision.");
    }
    Spectrum response (plant.size());
    for (std::size_t k = 0; k < response.size(); ++k)
    {
        if (k % 4096 == 0)
            checkCancel (cancelled);
        response[k] = isRace ? race (result.paths, 2 * pi * sampleRate * 1.0e-6 * k / n)
                             : ridge (plant[k], result.lambda);
    }
    std::vector<Complex> data (n);
    for (int p = 0; p < 4; ++p)
    {
        checkCancel (cancelled);
        data.front() = response.front()[p].real();
        data[n / 2] = response.back()[p].real();
        for (std::size_t k = 1; k < n / 2; ++k)
        {
            data[k] = response[k][p];
            data[n - k] = std::conj (data[k]);
        }
        fft (data, true);
        auto& taps = result.support[p];
        taps.reserve (2 * origin + 1);
        for (int t = -origin; t <= origin; ++t)
        {
            const auto index = t < 0 ? n - static_cast<std::size_t> (-t) : static_cast<std::size_t> (t);
            const auto x = data[index].real();
            require (std::isfinite (x), "Nonfinite XTC solution.");
            taps.push_back (x);
        }
    }
    return result;
}

int suggestedDelay (const PointSolution& solution, int minimum, int maximum)
{
    require (minimum >= 0 && minimum <= maximum && maximum <= origin, "Invalid delay bounds.");
    int delay = minimum;
    for (const auto& h : solution.support)
    {
        require (h.size() == 2 * origin + 1, "Invalid XTC support.");
        double energy = 0;
        for (const auto x : h)
            energy += x * x;
        double lost = 0;
        for (int d = maximum; d > delay; --d)
        {
            const auto x = h[origin - d];
            lost += x * x;
            if (lost > 1.0e-8 * energy)
            {
                delay = d;
                break;
            }
        }
    }
    return delay;
}

Impulses renderPoint (const PointSolution& solution, int delay)
{
    require (delay >= 0 && delay <= origin, "Invalid XTC design delay.");
    const auto& lp = lowPass();
    Impulses out;
    for (int p = 0; p < 4; ++p)
    {
        require (solution.support[p].size() == 2 * origin + 1, "Invalid XTC support.");
        out[p].resize (finalTaps);
        for (int t = 0; t < matrixTaps; ++t)
        {
            const auto x = solution.support[p][origin - delay + t];
            for (int j = 0; j < lowPassTaps; ++j)
                out[p][t + j] += x * lp[j];
        }
    }
    return out;
}
} // namespace xtc::generation::math
