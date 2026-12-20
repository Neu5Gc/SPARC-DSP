#include "GeneratorRenderer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace xtc::generation
{
namespace
{
void checkCancelled (const std::function<bool()>& cancelled)
{
    if (cancelled && cancelled())
        throw std::runtime_error ("XTC design cancelled.");
}

bool isPoint (const DesignGroup& g)
{
    return g.centre && g.positions.size() == 1 && g.positions.front() == g.centre
        && g.weights.size() == 1 && std::isfinite (g.weights.front()) && g.weights.front() > 0
        && g.coordinates.size() == 1 && std::isfinite (g.coordinates.front())
        && g.sharedGuardSamples < 0 && g.unconditionedPositions.empty()
        && g.centre->settings.generator.positionRange == PositionRange::point;
}

struct BankDomain
{
    int fftSize = 16384;
    double scale = std::numeric_limits<double>::infinity();
};

BankDomain domainFor (const std::vector<DesignGroup>& groups, const Settings& settings)
{
    if (! publicStereoSupported (settings))
        throw std::invalid_argument ("Select point RACE (basic/manual) or constant regularization.");

    BankDomain domain;
    for (const auto& g : groups)
    {
        if (! isPoint (g) || ! g.centre->isValid() || ! g.centre->designMeasurement
            || g.centre->settings.generator != settings)
            throw std::invalid_argument ("Each tracking point needs one consistent XTC design.");
        const auto& d = *g.centre;
        const auto& brir = *d.designMeasurement;
        if (d.settings.filterLength != math::finalTaps
            || ! (std::abs (brir.getSampleRate() - math::sampleRate) <= 1.0e-6)
            || ! (std::abs (d.context->getSampleRate() - math::sampleRate) <= 1.0e-6))
            throw std::invalid_argument ("Point XTC needs a 48000 Hz BRIR and a 4096-tap design.");

        // No truncation or wrap when evaluating the rendered FIR through this measurement.
        const auto samples = brir.getNumSamples();
        if (samples <= 0 || samples > (1 << 20) - math::finalTaps + 1)
            throw std::invalid_argument ("BRIR length outside the supported XTC FFT range.");
        while (domain.fftSize < samples + math::finalTaps - 1)
            domain.fftSize *= 2;
        const auto gain = d.context->getMeasurementNormalisationGain();
        if (! std::isfinite (gain) || gain <= 0)
            throw std::invalid_argument ("Invalid physical BRIR normalization.");
        domain.scale = std::min (domain.scale, gain);
    }
    return domain;
}

math::Spectrum physicalPlant (const BrirData& brir, const BankDomain& domain)
{
    // The WAV order is speaker-major, while matrix rows correspond to ears.
    constexpr ResponseChannel order[] { ResponseChannel::leftSpeakerToLeftEar,
                                       ResponseChannel::rightSpeakerToLeftEar,
                                       ResponseChannel::leftSpeakerToRightEar,
                                       ResponseChannel::rightSpeakerToRightEar };
    math::Impulses ir;
    for (int p = 0; p < 4; ++p)
    {
        const auto& channel = brir.getChannel (order[p]);
        if (channel.size() != static_cast<std::size_t> (brir.getNumSamples()))
            throw std::invalid_argument ("Unequal BRIR path lengths.");
        ir[p].reserve (channel.size());
        for (const auto x : channel)
            ir[p].push_back (domain.scale * x);
    }
    return math::spectrumFromImpulses (ir, domain.fftSize);
}

double db (double x)
{
    return 20 * std::log10 (std::max (x, 1.0e-20));
}

// Largest singular value of a 2 x 2 filter, measured after float conversion.
double peakGain (const math::Matrix& h)
{
    const auto l = std::norm (h[0]) + std::norm (h[2]);
    const auto r = std::norm (h[1]) + std::norm (h[3]);
    const auto correlation = std::conj (h[0]) * h[1] + std::conj (h[2]) * h[3];
    return std::sqrt (0.5 * (l + r + std::hypot (l - r, 2 * std::abs (correlation))));
}

struct Metrics
{
    double xtcDb = 0;
    double toneRmsDb = 0;
    double targetRelativeError = 0;
    double bandPeakDb = -400;
    double fullPeakDb = -400;

    bool acceptsShorterDelay (const Metrics& candidate) const
    {
        return candidate.xtcDb >= xtcDb - 0.25 && candidate.toneRmsDb <= toneRmsDb + 0.1
            && candidate.bandPeakDb <= bandPeakDb + 0.1 && candidate.fullPeakDb <= fullPeakDb + 0.1;
    }

    juce::var json() const
    {
        juce::var value (new juce::DynamicObject());
        auto& obj = *value.getDynamicObject();
        obj.setProperty ("xtcDb", xtcDb);
        obj.setProperty ("toneRmsDb", toneRmsDb);
        obj.setProperty ("targetRelativeError", targetRelativeError);
        obj.setProperty ("bandPeakDb", bandPeakDb);
        obj.setProperty ("fullPeakDb", fullPeakDb);
        return value;
    }
};

Metrics measure (DesignedFilterSet& f, const math::Spectrum& plant,
                 const math::Spectrum& response, const std::vector<math::Complex>& lp)
{
    Metrics m;
    f.frequenciesHz.resize (response.size());
    f.publicStaticRenderedSpectralNormPerBin.resize (response.size());
    const double binHz = f.sampleRate / f.fftSize;
    const double phase = -2.0 * juce::MathConstants<double>::pi * f.designDelaySamples / f.fftSize;
    double error = 0, target = 0, sum = 0;
    // Direct ear powers are also used to measure spectral coloration.
    struct Power { double actual[2], desired[2]; };
    std::vector<Power> power (response.size());
    for (std::size_t k = 0; k < response.size(); ++k)
    {
        const auto& a = plant[k];
        const auto& h = response[k];
        const auto peak = peakGain (h);
        if (! std::isfinite (peak))
            throw std::runtime_error ("Nonfinite XTC spectral norm.");
        f.publicStaticRenderedSpectralNormPerBin[k] = peak;
        const double hz = binHz * k;
        f.frequenciesHz[k] = hz;
        m.fullPeakDb = std::max (m.fullPeakDb, db (peak));
        if (hz < 20 || hz > 20000)
            continue;
        m.bandPeakDb = std::max (m.bandPeakDb, db (peak));
        const auto factor = lp[k] * std::polar (1.0, phase * k);
        const auto weight = 1.0 / k;
        for (int ch = 0; ch < 2; ++ch)
        {
            const int row = ch * 2, opposite = 2 - row;
            const auto direct = a[row] * h[ch] + a[row + 1] * h[ch + 2];
            const auto leak = a[opposite] * h[ch] + a[opposite + 1] * h[ch + 2];
            const auto desired = factor * a[ch * 3];
            power[k].actual[ch] = std::norm (direct);
            power[k].desired[ch] = std::norm (desired);
            target += weight * std::norm (desired);
            error += weight * (std::norm (leak) + std::norm (direct - desired));
            m.xtcDb += weight * db (std::abs (direct) / std::max (1.0e-20, std::abs (leak)));
            sum += weight;
        }
    }
    // 1/6-octave power smoothing, removing a single broadband level for both ears.
    std::vector<double> levels;
    double average = 0;
    const double halfBand = std::exp2 (1.0 / 12);
    for (double hz = 20; hz <= 20000; hz *= std::exp2 (1.0 / 24))
    {
        const int lo = static_cast<int> (std::ceil (std::max (20.0, hz / halfBand) / binHz));
        const int hi = static_cast<int> (std::floor (std::min (20000.0, hz * halfBand) / binHz));
        Power band {};
        for (int k = lo; k <= hi; ++k)
            for (int ch = 0; ch < 2; ++ch)
            {
                band.actual[ch] += power[k].actual[ch];
                band.desired[ch] += power[k].desired[ch];
            }
        if (band.desired[0] <= 1.0e-30 || band.desired[1] <= 1.0e-30)
            continue;
        for (int ch = 0; ch < 2; ++ch)
        {
            const auto ratio = std::max (1.0e-30, band.actual[ch]) / band.desired[ch];
            levels.push_back (10 * std::log10 (ratio));
            average += levels.back();
        }
    }
    if (levels.empty() || !(target > 0))
        throw std::runtime_error ("XTC requires two non-silent direct paths.");
    average /= levels.size();
    for (const double level : levels)
        m.toneRmsDb += (level - average) * (level - average);
    m.toneRmsDb = std::sqrt (m.toneRmsDb / levels.size());
    m.xtcDb /= sum;
    m.targetRelativeError = std::sqrt (error / target);
    if (! std::isfinite (m.xtcDb) || ! std::isfinite (m.toneRmsDb) || ! std::isfinite (m.targetRelativeError))
        throw std::runtime_error ("Nonfinite XTC diagnostic.");
    return m;
}

struct Rendered
{
    DesignedFilterSet filter;
    Metrics metrics;
};

Rendered render (const Settings& settings, const BankDomain& domain, int delay,
                 const math::PointSolution& solution, const math::Spectrum& plant,
                 const std::vector<math::Complex>& lp)
{
    auto ir = math::renderPoint (solution, delay);
    Rendered output;
    auto& f = output.filter;
    f.staticVariant = StaticFilterVariant::publicStatic;
    f.fftSize = domain.fftSize;
    f.sampleRate = math::sampleRate;
    f.filterLength = math::finalTaps;
    f.matrixFilterLength = math::matrixTaps;
    f.designDelaySamples = f.matrixLatencySamples = delay;
    f.generatorSettings = settings;
    f.effectiveGenerator = settings.kind;
    f.publicStaticPhysicalPlant = true;
    f.publicStaticPhysicalPlantScale = domain.scale;
    f.publicStaticLowPassPassbandHz = 20000;
    f.publicStaticLowPassStopbandHz = 22000;
    if (settings.kind == GeneratorKind::regularized)
        f.generatorRegularizationPerBin.assign (plant.size(), solution.lambda);

    double rowSum[2] {};
    for (int p = 0; p < 4; ++p)
    {
        auto& path = f.impulseResponses[p];
        path.reserve (math::finalTaps);
        for (auto& sample : ir[p])
        {
            if (! std::isfinite (sample) || std::abs (sample) > std::numeric_limits<float>::max())
                throw std::runtime_error ("XTC coefficient outside the float range.");
            path.push_back (static_cast<float> (sample));
            sample = path.back(); // The metrics and the runtime must see the same coefficients.
            rowSum[p / 2] += std::abs (sample);
        }
    }
    if (! f.isValid() || rowSum[0] <= 0 || rowSum[1] <= 0)
        throw std::runtime_error ("Invalid or silent XTC FIR.");
    f.analysisImpulseResponses = f.rawSolverImpulseResponses = f.impulseResponses;
    f.outputTrimLinear = 1.0;
    f.hasRecommendedXtcInputGain = true;
    f.recommendedXtcInputGainDb = db (std::min (1.0, 0.98 / std::max (rowSum[0], rowSum[1])));
    output.metrics = measure (f, plant, math::spectrumFromImpulses (ir, domain.fftSize), lp);
    return output;
}

void describe (Rendered& output, const math::PointSolution& solution, double coordinate,
               const RenderDelayPolicy& policy, const Metrics& reference)
{
    auto& f = output.filter;
    juce::var diagnostics (new juce::DynamicObject());
    auto& d = *diagnostics.getDynamicObject();
    d.setProperty ("requestedGenerator", name (f.generatorSettings.kind));
    d.setProperty ("effectiveGenerator", name (f.effectiveGenerator));
    d.setProperty ("designPositions", 1);
    juce::Array<juce::var> positions;
    positions.add (coordinate);
    d.setProperty ("designCoordinates", positions);
    d.setProperty ("commonPhysicalScale", f.publicStaticPhysicalPlantScale);
    d.setProperty ("delaySamples", f.designDelaySamples);
    d.setProperty ("automaticDelay", policy.automatic);
    d.setProperty ("referenceDelaySamples", policy.maximumSamples);
    d.setProperty ("metrics", output.metrics.json());
    d.setProperty ("referenceMetrics", reference.json());
    d.setProperty ("float32Validated", true);
    d.setProperty ("continuousGammaCertified", false);
    d.setProperty ("spectralChecksDiagnosticOnly", true);

    juce::var kernel (new juce::DynamicObject());
    auto& k = *kernel.getDynamicObject();
    if (f.effectiveGenerator == GeneratorKind::race)
    {
        k.setProperty ("method", "RACE");
        k.setProperty ("model", static_cast<int> (f.generatorSettings.raceModel));
        juce::Array<juce::var> gains, delays;
        for (const auto& path : solution.paths)
        {
            gains.add (path.gain);
            delays.add (path.delayUs);
        }
        k.setProperty ("gain_01_10", gains);
        k.setProperty ("delay_us_01_10", delays);
    }
    else
    {
        k.setProperty ("method", "frequency-domain ridge, finite FIR window");
        k.setProperty ("global_lambda_calibration", solution.lambda);
        k.setProperty ("relative_regularization", f.generatorSettings.relativeRegularization);
    }
    d.setProperty ("kernel", kernel);
    f.generatorDiagnosticsJson = juce::JSON::toString (diagnostics, true);
    f.summary = juce::String (name (f.effectiveGenerator)) + " | 48000 Hz / 4096 taps; delay "
                + juce::String (f.designDelaySamples) + " samples\n" + f.generatorDiagnosticsJson;
}
} // namespace

DesignGroup singlePosition (std::shared_ptr<adaptive::Design> design)
{
    DesignGroup group;
    group.centre = design;
    group.positions.push_back (std::move (design));
    group.weights.push_back (1.0);
    group.coordinates.push_back (0.0);
    return group;
}

bool alignSharedNeighbourhoodOrigins (std::vector<DesignGroup>& groups, juce::String& error)
{
    // Shared point measurements already have a common origin from the tracking bank.
    if (groups.empty() || ! std::all_of (groups.begin(), groups.end(), isPoint))
    {
        error = "Shared tracking requires one measured point per filter.";
        return false;
    }
    error.clear();
    return true;
}

bool addSharedNeighbourhood (DesignGroup& group, const shared_dummy_head::Settings&,
                             const shared_dummy_head::TrackingSettings&, double coordinate, juce::String& error)
{
    if (! isPoint (group) || ! std::isfinite (coordinate))
    {
        error = "Only point XTC is available for shared tracking.";
        return false;
    }
    group.coordinates.front() = coordinate;
    error.clear();
    return true;
}

BankResult renderBank (const std::vector<DesignGroup>& groups, const std::function<bool()>& cancelled,
                       const RenderDelayPolicy& policy)
{
    try
    {
        checkCancelled (cancelled);
        if (groups.empty() || ! groups.front().centre)
            return { {}, "Missing XTC design." };
        if (policy.minimumSamples < 0 || policy.maximumSamples < policy.minimumSamples
            || policy.maximumSamples >= math::matrixTaps)
            return { {}, "XTC delay must be within 0..3839 samples." };
        const auto settings = groups.front().centre->settings.generator;
        const auto domain = domainFor (groups, settings);
        std::vector<math::PointSolution> solutions;
        std::vector<Metrics> baseline;
        BankResult result;
        solutions.reserve (groups.size());
        baseline.reserve (groups.size());
        result.filters.reserve (groups.size());

        const auto lp = math::lowPassSpectrum (domain.fftSize);
        int proposed = policy.minimumSamples;
        for (const auto& group : groups)
        {
            checkCancelled (cancelled);
            const auto plant = physicalPlant (*group.centre->designMeasurement, domain);
            solutions.push_back (math::solvePoint (plant, settings, cancelled));
            const auto& solution = solutions.back();
            if (policy.automatic)
                proposed = math::suggestedDelay (solution, proposed, policy.maximumSamples);

            checkCancelled (cancelled);
            auto reference = render (settings, domain, policy.maximumSamples, solution, plant, lp);
            baseline.push_back (reference.metrics);
            describe (reference, solution, group.coordinates.front(), policy, reference.metrics);
            result.filters.push_back (std::move (reference.filter));
        }

        // Try a bounded set of short delays plus the estimate from the energy
        // of the negative-time taps. A single failing point rejects a delay
        // for the entire bank. Do not assume quality is monotone in delay.
        if (policy.automatic && policy.minimumSamples < policy.maximumSamples)
        {
            std::array<int, 5> trials { policy.minimumSamples, policy.minimumSamples + 32,
                                        policy.minimumSamples + 128, policy.minimumSamples + 512, proposed };
            std::sort (trials.begin(), trials.end());
            const auto end = std::unique (trials.begin(), trials.end());
            for (auto trial = trials.begin(); trial != end && *trial < policy.maximumSamples; ++trial)
            {
                std::vector<DesignedFilterSet> candidates;
                for (std::size_t i = 0; i < groups.size(); ++i)
                {
                    checkCancelled (cancelled);
                    const auto plant = physicalPlant (*groups[i].centre->designMeasurement, domain);
                    checkCancelled (cancelled);
                    auto candidate = render (settings, domain, *trial, solutions[i], plant, lp);
                    if (! baseline[i].acceptsShorterDelay (candidate.metrics))
                        break;
                    describe (candidate, solutions[i], groups[i].coordinates.front(), policy, baseline[i]);
                    candidates.push_back (std::move (candidate.filter));
                }
                if (candidates.size() == groups.size())
                {
                    result.filters = std::move (candidates);
                    break;
                }
            }
        }
        checkCancelled (cancelled);
        return result;
    }
    catch (const std::exception& e)
    {
        return { {}, juce::String (e.what()) };
    }
}
} // namespace xtc::generation
