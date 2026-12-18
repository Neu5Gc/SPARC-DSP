#include "TrOutputProcessing.h"

#include <cmath>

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
