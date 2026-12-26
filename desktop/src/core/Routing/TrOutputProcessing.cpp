#include "TrOutputProcessing.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace xtc
{
namespace
{
constexpr double epsilon = 1.0e-12;
constexpr double minimumFrequencyHz = 10.0;
constexpr double defaultSampleRate = 48000.0;

double dbToGain (double db) noexcept
{
    return std::pow (10.0, db / 20.0);
}
}

TrSlopeShapingConfig sanitiseTrSlopeShapingConfig (TrSlopeShapingConfig config) noexcept
{
    config.pivotFrequencyHz = juce::jlimit (10.0, 20000.0, config.pivotFrequencyHz);
    config.slopeDbPerOct = juce::jlimit (-120.0, 12.0, config.slopeDbPerOct);
    config.maxBoostDb = juce::jlimit (0.0, 12.0, config.maxBoostDb);
    config.minCutDb = juce::jlimit (-160.0, 0.0, config.minCutDb);
    return config;
}





bool isTrSlopeShapingActive (const TrSlopeShapingConfig& rawConfig) noexcept
{
    const auto config = sanitiseTrSlopeShapingConfig (rawConfig);
    return config.enabled && std::abs (config.slopeDbPerOct) > 1.0e-9;
}



double evaluateTrSlopeGainDbAtFrequency (const TrSlopeShapingConfig& rawConfig,
                                         double frequencyHz,
                                         double sampleRate) noexcept
{
    const auto config = sanitiseTrSlopeShapingConfig (rawConfig);
    if (! isTrSlopeShapingActive (config))
        return 0.0;

    const auto usableSampleRate = std::isfinite (sampleRate) && sampleRate > 0.0 ? sampleRate : defaultSampleRate;
    const auto nyquistLimitedHz = juce::jlimit (minimumFrequencyHz,
                                                usableSampleRate * 0.45,
                                                frequencyHz);
    const auto octavesFromPivot = std::log2 (nyquistLimitedHz / config.pivotFrequencyHz);
    return juce::jlimit (config.minCutDb,
                         config.maxBoostDb,
                         config.slopeDbPerOct * octavesFromPivot);
}


double TrSlopeResponse::gainDbAtFrequency(double hz) const noexcept
{
    if (sections.empty()) return 0.0;
    const auto z = std::polar(1.0, -juce::MathConstants<double>::twoPi * hz / sampleRate);
    double power = gain * gain;
    for (const auto& s : sections)
        power *= std::norm(s.b0 + z * (s.b1 + z * s.b2)) / std::norm(1.0 + z * (s.a1 + z * s.a2));
    return 10.0 * std::log10(power);
}

TrSlopeResponse makeTrSlopeResponse(const TrSlopeShapingConfig& raw, double sampleRate)
{
    TrSlopeResponse response;
    const auto c = sanitiseTrSlopeShapingConfig(raw);
    if (!isTrSlopeShapingActive(c) || !std::isfinite(c.pivotFrequencyHz)
        || !std::isfinite(c.maxBoostDb) || !std::isfinite(c.minCutDb)) return response;
    const double rate = std::isfinite(sampleRate) && sampleRate >= 8000 ? sampleRate : defaultSampleRate;
    response.sampleRate = rate;
    const double pivot = std::min(c.pivotFrequencyHz, rate * .45);
    const double slope = c.slopeDbPerOct;
    const auto target = [&](double hz) { return evaluateTrSlopeGainDbAtFrequency(c, hz, rate); };
    const double low = target(minimumFrequencyHz), high = target(rate * .45);
    if (low == high) return response;

    // Tile the uncapped interval on the bilinear transform's log-frequency axis.
    // A ratio of two order-N Butterworth denominators has unit DC gain and
    // a high-end step of 20 N log10(pole frequency / zero frequency) dB.
    constexpr double pi = juce::MathConstants<double>::pi;
    const auto warp = [rate](double hz) { return std::log2(std::tan(pi * hz / rate)); };
    const auto unwarp = [rate](double x) { return rate / pi * std::atan(std::exp2(x)); };
    const double start = warp(c.pivotFrequencyHz * std::exp2(low / slope));
    const double stop = warp(c.pivotFrequencyHz * std::exp2(high / slope));
    if (!(stop > start)) return response;
    const int order = std::abs(slope) <= 6 ? 2 : 2 * (int)std::ceil(std::sqrt(std::abs(slope) / 3));
    const double spacing = std::min(1.0, 2.5 / order);
    const int bands = std::max(1, (int)std::ceil((stop - start) / spacing));
    const double width = (stop - start) / bands;
    const double dbPerOctave = 20 * order * std::log10(2.0);
    response.gain = dbToGain(low);
    for (int i = 0; i < bands; ++i)
    {
        const double a = start + i * width, b = a + width;
        const double step = target(unwarp(b)) - target(unwarp(a));
        const int layers = std::max(1, (int)std::ceil(std::abs(step) / (dbPerOctave * width)));
        const double span = step / (layers * dbPerOctave);
        const double zero = std::exp2((a + b - span) * .5);
        const double pole = std::exp2((a + b + span) * .5);
        for (int layer = 0; layer < layers; ++layer)
            for (int j = 0; j < order / 2; ++j)
            {
                const double invQ = order == 2 ? 1.0 / .75 : 2 * std::cos(pi * (2*j+1) / (2*order));
                const double p = 1 / pole, z = 1 / zero;
                const double norm = 1 / (1 + invQ*p + p*p);
                response.sections.push_back({(1+invQ*z+z*z)*norm, 2*(1-z*z)*norm, (1-invQ*z+z*z)*norm,
                                              2*(1-p*p)*norm, (1-invQ*p+p*p)*norm});
            }
    }

    // Correct only the pivot. A broadband trim would shift both caps.
    const double rootGain = std::pow(10.0,-response.gainDbAtFrequency(pivot) / 40);
    const double omega = 2*pi*pivot/rate;
    const double alpha = std::sin(omega) / (8*order);
    const double norm = 1 / (1 + alpha/rootGain);
    const double middle = -2*std::cos(omega)*norm;
    response.sections.push_back({(1+alpha*rootGain)*norm,middle,(1-alpha*rootGain)*norm,
                                 middle,(1-alpha/rootGain)*norm});
    return response;
}

TrCompressorConfig sanitiseTrCompressorConfig(TrCompressorConfig c) noexcept
{
    const auto bounded=[](double v,double lo,double hi,double fallback){return std::isfinite(v)?std::clamp(v,lo,hi):fallback;};
    c.thresholdDb=bounded(c.thresholdDb,-80,0,-18); c.ratio=bounded(c.ratio,1,20,4);
    c.kneeDb=bounded(c.kneeDb,0,24,6); c.makeupDb=bounded(c.makeupDb,-24,24,0);
    c.attackMs=bounded(c.attackMs,.1,200,10); c.releaseMs=bounded(c.releaseMs,1,2000,100);
    return c;
}
double trCompressorReductionDb(double inputDb,const TrCompressorConfig& c) noexcept
{
    if(!c.enabled||!std::isfinite(inputDb))return 0;
    const double x=inputDb-c.thresholdDb, slope=1.0/c.ratio-1.0;
    if(c.kneeDb<=0)return slope*std::max(0.0,x);
    if(x<=-c.kneeDb*.5)return 0;
    if(x>=c.kneeDb*.5)return slope*x;
    return slope*(x+c.kneeDb*.5)*(x+c.kneeDb*.5)/(2*c.kneeDb);
}
} // namespace xtc
