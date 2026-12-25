// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Brir/BrirConditioning.h"
#include "Brir/PersonalHrirProfile.h"
#include "Brir/BrirInterpolation.h"
#include "Brir/HeadTrackedBrirBundle.h"
#include "Brir/BrirSanityCheck.h"
#include "Capture/BrirMeasurementProcessor.h"
#include "Capture/MicCalibrationData.h"
#include "MeasurementAudioEngine.h"
#include "BinauralClockRecovery.h"
#include "MeasurementComponent.h"

#include "Measurements/MeasurementSweepPolicy.h"
#include "Measurements/RoomCorrectionSystemDesign.h"
#include "Measurements/MeasurementSetExporter.h"
#include "Common/MeasurementCaptureQuality.h"
#include <complex>
#include <limits>
#include <algorithm>
#include <array>
#include <memory>
#include <random>

using namespace sparc::test;

namespace
{
using namespace xtc;
namespace bmp = BrirMeasurementProcessor;
using Signal = std::vector<float>;
using Pair = std::array<Signal, 2>;
using Paths = std::array<Signal, 4>;

const bmp::PreparedSweep& sweep()
{
    static const auto s = bmp::prepareSweep ({ 48000, 1, 10, 21600, 0.01, 256, 16800 });
    return s;
}

Pair recording (int delay, int direct, float gain = 0.0625f, float noise = 0,
                float cross = 0.6f, float echo = 0)
{
    const auto& signal = sweep().playbackSignal;
    Pair inputs;
    std::mt19937 random (733u + (unsigned) delay);
    std::normal_distribution<float> normal;
    for (int ear = 0; ear < 2; ++ear)
    {
        auto& samples = inputs[(size_t) ear];
        samples.resize (signal.size());
        for (auto& sample : samples) sample = normal (random) * noise;
        const auto at = delay + (ear == direct ? 0 : 13);
        const auto level = gain * (ear == direct ? 1.0f : cross);
        for (auto i = at; i < (int) samples.size(); ++i)
        {
            samples[(size_t) i] += level * signal[(size_t) (i - at)];
            if (i >= at + 960)
                samples[(size_t) i] += level * echo * signal[(size_t) (i - at - 960)];
        }
    }
    return inputs;
}

bmp::MeasurementPassResult process (const Pair& inputs, int direct = 0)
{
    bmp::ProcessingOptions options;
    options.excitationGainLinear = 0.125;
    auto pass = bmp::processCapturedPass (inputs, 48000, direct, sweep(), options);
    pass.measurementRun = 17;
    return pass;
}

void brirExport()
{
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto file = folder.path.getChildFile ("response.wav");
    Paths paths;
    for (size_t c = 0; c < paths.size(); ++c)
    {
        paths[c].resize (8193);
        paths[c][256 + c] = (c % 2 == 0 ? 2.0f : -1.25f) + 0.01f * (float) c;
        paths[c].back() = 1.e-9f;
    }
    juce::String error;
    const auto data = BrirData::createFromChannels ("test", 48000, paths);
    check (data->saveToWavFile (file, formats, error), error.toStdString());
    const auto loaded = BrirData::loadFromFile (file, formats);
    check (loaded.data != nullptr, loaded.error.toStdString());
    for (size_t c = 0; c < paths.size(); ++c)
    {
        const auto& samples = loaded.data->getChannel ((ResponseChannel) c);
        checkNear (samples.at (256 + c), paths[c][256 + c], 0, "BRIR peak");
        check (samples == paths[c], "BRIR tail or channel order changed");
    }
}

void captureLevel()
{
    const auto left = process (recording (700, 0, 0.25f));
    const auto right = process (recording (700, 1, 0.25f), 1);
    const auto result = bmp::assembleMeasurement (&left, &right);
    check (result.ready && left.rawDiagnostics[0].peakAbs < 0.26f, "capture fixture");
    const auto report = analyseBrirSanity (result.finalChannels, 48000);
    check (report.isReliable(), report.oneLineSummary().toStdString());
}

void correctionExport()
{
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto file = folder.path.getChildFile ("mic.wav");
    Pair channels { Signal (8192), Signal (8192) };
    channels[0][256] = 2;
    channels[1][261] = -1;
    auto calibration = MicCalibrationData::createFromChannels ("test", 48000, channels);
    juce::String error;
    check (calibration->saveToWavFile (file, formats, error), error.toStdString());
    auto loaded = MicCalibrationData::loadFromFile (file, formats);
    check (loaded.data != nullptr, loaded.error.toStdString());
    const auto correction = deriveMicCalibrationCompensation (*loaded.data);
    checkNear (correction.gainLinear[0], std::sqrt (0.5), 1.e-6, "mic L");
    checkNear (correction.gainLinear[1], std::sqrt (2.0), 1.e-6, "mic R");
}

void speakerTime()
{
    const auto pair = bmp::rebuildBinauralPair (process (recording (700, 0)),
                                                process (recording (705, 1), 1), {});
    const auto& left = pair[0];
    const auto& right = pair[1];
    const auto result = bmp::assembleMeasurement (&left, &right);
    check (result.ready, "missing pair");
    checkNear (findPeakIndex (result.finalChannels[3]) - findPeakIndex (result.finalChannels[0]),
               5, 0, "speaker arrival difference");
}

Signal anechoic()
{
    auto file = juce::File (juce::String::fromUTF8 (__FILE__)).getParentDirectory()
        .getChildFile ("../../../assets/ResponseDefaults/Anechoic/default_anechoic.wav");
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (file.createInputStream().release(), true));
    check (reader != nullptr && reader->lengthInSamples == 8192, "anechoic fixture");
    juce::AudioBuffer<float> buffer (2, 8192);
    check (reader->read (&buffer, 0, 8192, 0, true, true), "anechoic samples");
    return Signal (buffer.getReadPointer (0), buffer.getReadPointer (0) + 8192);
}

void cleanArrival()
{
    auto path = anechoic();
    const auto& signal = sweep().playbackSignal;
    Signal response (signal.size());
    for (int i = 0; i < (int) path.size(); ++i)
        juce::FloatVectorOperations::addWithMultiply (response.data() + 700 + i, signal.data(),
                                                     0.125f * path[(size_t) i], (int) signal.size() - 700 - i);
    const auto pass = process ({ response, response });
    check (pass.available && pass.warnings.isEmpty(), pass.warnings.joinIntoString (" / ").toStdString());
}

void latency()
{
    for (const auto delay : { 1440, 5760 })
    {
        const auto pass = process (recording (delay, 0));
        check (pass.available && pass.warnings.isEmpty(), pass.warnings.joinIntoString (" / ").toStdString());
    }
}

void inputTrim()
{
    MeasurementAudioEngine engine (MeasurementAudioEngine::ExternalProcessingTag {});
    check (engine.setMeasurementChannelTrimDb (1, 12), "set output 2 trim");
    for (int c : { 0, 1 })
        checkNear (-18 + engine.measurementTrimDbForRoute (MeasurementSignalRoute::processorInput, c),
                   -18, 0, "processor input dBFS");
    for (const auto route : { MeasurementSignalRoute::deviceOutput, MeasurementSignalRoute::processorOutput,
                               MeasurementSignalRoute::processorCorrectedOutput })
        checkNear (engine.measurementTrimDbForRoute (route, 1), 12, 0, "physical trim");
    check (engine.setMeasurementChannelTrimDb (0, -36), "negative trim");
    checkNear (engine.measurementTrimDbForRoute (MeasurementSignalRoute::processorInput, 0), 0, 0, "input trim");
}

void noArrival()
{
    const auto pass = process (recording (450, 0, 0));
    check (! pass.available && pass.error.isNotEmpty(), "silent pass accepted");
}

void noiseOnly()
{
    const auto pass = process (recording (740, 0, 0, 1.e-4f));
    check (! pass.available && pass.error.isNotEmpty(), "noise accepted as direct sound");
}

void earTime()
{
    const auto path = anechoic();
    Paths paths;
    for (int c : { 0, 1, 2, 3 })
    {
        auto& samples = paths[(size_t) c];
        samples.resize (c == 0 || c == 3 ? 200 : 213);
        samples.insert (samples.end(), path.begin(), path.end());
        samples.resize (9000);
    }
    const auto info = analyseBrirItd (paths, 48000);
    check (info.valid, "ITD unavailable");
    checkNear (info.leftItdUs, 13.e6 / 48000, 1.e6 / 48000, "left ITD us");
    checkNear (info.rightItdUs, 13.e6 / 48000, 1.e6 / 48000, "right ITD us");
}

void exportControls()
{
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto file = folder.path.getChildFile ("prior.wav");
    Pair channels { Signal (512), Signal (512) };
    channels[0][180] = 0.3125f;
    channels[1][192] = -0.4375f;
    juce::String error;
    const auto save = [&] (double rate)
    {
        return MicCalibrationData::createFromChannels ("control", rate, channels)
            ->saveToWavFile (file, formats, error);
    };
    check (save (44100), "initial correction");
    check (! save (44100.5) && error.isNotEmpty(), "unrepresentable sample rate");
    const auto loaded = MicCalibrationData::loadFromFile (file, formats);
    check (loaded.data && loaded.data->getSampleRate() == 44100
           && loaded.data->getChannel (0) == channels[0] && loaded.data->getChannel (1) == channels[1],
           "failed save lost old correction");
    channels[0][180] = 1.75f;
    check (save (96000) && error.isEmpty(), "valid replacement");
    const auto replaced = MicCalibrationData::loadFromFile (file, formats);
    check (replaced.data && replaced.data->getChannel (0) == channels[0], "replacement lost gain");

    const auto old = folder.path.getChildFile ("old.wav");
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream (old.createOutputStream());
    auto writer = format.createWriterFor (stream, juce::AudioFormatWriterOptions{}
        .withSampleRate (48000).withNumChannels (4).withBitsPerSample (24));
    juce::AudioBuffer<float> samples (4, 1024);
    samples.clear();
    for (int c = 0; c < 4; ++c)
        samples.setSample (c, 123 + c, 0.125f * (float) (c + 1));
    check (writer && writer->writeFromAudioSampleBuffer (samples, 0, 1024), "legacy fixture");
    writer.reset();
    const auto legacy = BrirData::loadFromFile (old, formats);
    check (legacy.data != nullptr, legacy.error.toStdString());
    checkNear (legacy.data->getChannel (ResponseChannel::rightSpeakerToRightEar)[126], 0.5, 1.e-6,
               "legacy PCM24");
}

void arrivalControls()
{
    for (const auto& inputs : { recording (640, 0, 2.e-7f, 1.e-10f),
                                recording (350, 0, 0.012f, 0.008f),
                                recording (2700, 0, 0.03f, 1.e-5f, 0.002f),
                                recording (12000, 0, 0.015f, 0.0005f) })
    {
        const auto pass = process (inputs);
        check (pass.available, pass.error.toStdString());
        checkNear (findPeakIndex (pass.finalResponses[1]) - findPeakIndex (pass.finalResponses[0]),
                   13, 0, "quiet/noisy/far/late ear timing");
    }
    for (auto noise : { 0.f, 0.002f })
    {
        auto inputs = recording (810, 1);
        inputs[0] = recording (555, 0, 0, noise)[0];
        check (! process (inputs, 1).available, "missing far ear accepted");
    }
    const auto echo = process (recording (640, 0, 0.05f, 0, 0.6f, 3.16228f));
    check (echo.available && ! echo.warnings.isEmpty(), "strong echo warning lost");
    const auto weakEcho = process (recording (640, 0, 0.05f, 0, 0.6f, 0.5f));
    check (weakEcho.available && weakEcho.warnings.isEmpty(), "weak echo blocked handoff");
    const auto bad = process (recording (850, 0, 1.1f));
    check (! bad.warnings.isEmpty() || ! bad.available, "raw overload not flagged");
}

void earControls()
{
    for (int offset : { -5, 0, 23, 41 })
    {
        Paths paths;
        for (int c = 0; c < 4; ++c)
        {
            auto& samples = paths[(size_t) c];
            samples.resize (1024);
            const auto at = 256 + (c == 0 || c == 3 ? 0 : offset);
            samples[(size_t) at] = -0.7f;
            samples[(size_t) at - 3] = 0.17f;
            samples[800] = 0.9f;
        }
        const auto itd = analyseBrirItd (paths, 44100, { 256, 48 });
        check (itd.valid && itd.leftCrossPeakWindowed && itd.rightCrossPeakWindowed, "ITD outside window");
        checkNear (itd.leftItdSamples, offset, 0, "signed ITD");
        checkNear (itd.rightItdSamples, offset, 0, "signed ITD right");
    }
}

void timingControls()
{
    auto left = process (recording (730, 0));
    auto right = process (recording (1075, 1), 1);
    check (left.available && right.available, "raw timing controls");
    auto pair = bmp::rebuildBinauralPair (left, right, {});
    auto result = bmp::assembleMeasurement (&pair[0], &pair[1]);
    check (result.ready && result.speakerArrivalDifferenceMeasured, "one run");
    check (pair[0].cropStartSample == pair[1].cropStartSample, "common crop");
    checkNear (result.directPeakSamples[1] - result.directPeakSamples[0], 345, 0, "anchors");
    for (const auto& pass : pair)
        for (size_t ear = 0; ear < 2; ++ear)
        {
            const auto& out = pass.finalResponses[ear];
            check (out.size() == 8192 && std::equal (out.begin(), out.end(),
                    pass.deconvolvedResponses[ear].begin() + pass.cropStartSample), "crop including prefix and tail");
            check (pass.finalWindowCenterSamples[ear] == findPeakIndex (out), "wrong window centre");
        }
    BrirSanityOptions sanity;
    sanity.expectedDirectPeakSample = 256;
    sanity.speakerDirectSamples = result.directPeakSamples;
    const auto report = analyseBrirSanity (result.finalChannels, 48000, sanity);
    check (report.isReliable() && report.itd.rightDirectPeakWindowed, report.oneLineSummary().toStdString());
    checkNear (report.itd.rightItdSamples, 13, 0, "late speaker ITD");
    bmp::ProcessingOptions window;
    window.fdwEnabled = true;
    window.preRollSamples = 128;
    const auto rebuilt = bmp::rebuildPassFinalStage (pair[1], window);
    checkNear (rebuilt.directPeakSample - rebuilt.cropStartSample, 128 + 345, 0, "rebuilt direct");
    checkNear (findPeakIndex (rebuilt.finalResponses[1]), rebuilt.finalWindowCenterSamples[1], 1, "FDW peak");
    window.fdwEnabled = false;
    window.outputLength = 400;
    const auto shortPair = bmp::rebuildBinauralPair (left, right, window);
    check (! bmp::assembleMeasurement (&shortPair[0], &shortPair[1]).ready, "direct outside support");

    // Replacing one side in a new run must undo a previous shared crop.
    left.measurementRun = 18;
    const auto different = bmp::rebuildBinauralPair (left, pair[1], {});
    result = bmp::assembleMeasurement (&different[0], &different[1]);
    check (result.ready && ! result.speakerArrivalDifferenceMeasured
           && different[1].finalResponses == right.finalResponses, "different runs");
    left.measurementRun.reset();
    right.measurementRun.reset();
    left.sweepOriginSample = right.sweepOriginSample = -1;
    const auto legacy = bmp::rebuildBinauralPair (left, right, {});
    check (legacy[0].finalResponses == left.finalResponses && legacy[1].finalResponses == right.finalResponses,
           "legacy rebuild changed samples");
    bmp::ProcessingOptions independent;
    independent.excitationGainLinear = 0.125;
    independent.directPeakHintSample = right.globalDirectPeakSample;
    auto recovered = bmp::processCapturedPass (right.rawInputs, 48000, 1, sweep(), independent);
    recovered.measurementRun = 17;
    const auto mixed = bmp::rebuildBinauralPair (pair[0], recovered, {});
    result = bmp::assembleMeasurement (&mixed[0], &mixed[1]);
    check (result.ready && ! result.speakerArrivalDifferenceMeasured
           && mixed[1].finalResponses == recovered.finalResponses, "independent clock was aligned");

    // A longer inverse filter moves every coordinate but changes no physical delay.
    constexpr int shift = 320;
    right = pair[1];
    right.sweepOriginSample += shift;
    right.directPeakSample += shift;
    for (auto& channel : right.deconvolvedResponses)
        channel.insert (channel.begin(), shift, 0.0f);
    const auto longer = bmp::rebuildBinauralPair (pair[0], right, {});
    check (longer[1].finalResponses == pair[1].finalResponses, "inverse filter delay counted twice");
}

void commitControls()
{
    auto left = process (recording (454, 0));
    auto right = process (recording (480, 1), 1);
    const auto oldLeft = left.finalResponses;
    const auto oldRight = right.finalResponses;
    measurements::BinauralPassTransaction staged;
    staged.begin (true, true);
    check (staged.stage (0, process (recording (230, 0, 0.3f))), "valid first side");
    const auto silent = process (recording (480, 1, 0), 1);
    check (silent.missingDirectArrival && ! staged.stage (1, silent), "silent position staged");
    check (! staged.commitInto (left, right) && left.finalResponses == oldLeft && right.finalResponses == oldRight,
           "failed retake replaced the prior pair");
    check (measurementHandoffIssue ({}, {}, {}).isEmpty(), "clean result blocked");
    const juce::StringArray warnings { juce::String::fromUTF8 ("반사음을 확인하세요.") };
    check (measurementHandoffIssue ({}, {}, warnings).contains (warnings[0]), "hidden warning");
    Signal floor (4096, 0.001f);
    floor[3500] = 0.009f;
    check (! bmp::hasUsableDirectArrival (floor, 48000, 3000, 3500), "below noise margin");
    floor[3500] = 0.011f;
    check (bmp::hasUsableDirectArrival (floor, 48000, 3000, 3500), "above noise margin");
}

void bundleTiming()
{
    HeadTrackedBrirBundle bundle;
    bundle.sampleRate = 48000;
    bundle.numSamples = 8192;
    bundle.rawLateralSpan = 10;
    bundle.leftRawLateralDelta = -10;
    bundle.leftDirectionSign = -1;
    bundle.observedRightRawLateralDelta = 10;
    const auto left = process (recording (800, 0));
    for (int i = 0; i < 9; ++i)
    {
        const auto right = process (recording (800 + (4 - i) * 3, 1), 1);
        const auto pair = bmp::rebuildBinauralPair (left, right, {});
        const auto result = bmp::assembleMeasurement (&pair[0], &pair[1]);
        check (result.ready && result.speakerArrivalDifferenceMeasured, "anchor timing");
        HeadTrackedBrirAnchor anchor;
        anchor.id = "p" + juce::String (i);
        anchor.role = i % 2 ? HeadTrackedBrirAnchorRole::validation : HeadTrackedBrirAnchorRole::production;
        anchor.canonicalLateralPosition = 0.25 * (i - 4);
        anchor.rawLateralCoordinate = anchor.canonicalLateralPosition * 10;
        anchor.trackingSource = "fixture";
        anchor.poseSequence = (std::uint64_t) i + 1;
        anchor.capturedAtSeconds = (double) i;
        anchor.brir = BrirData::createFromChannels ("position", 48000, result.finalChannels);
        bundle.anchors.push_back (anchor);
    }
    ScopedFolder folder;
    const auto file = folder.path.getChildFile ("nine.sparcbrir");
    juce::String error;
    const auto saved = HeadTrackedBrirBundleSerializer::save (file, bundle, error);
    check (saved, error.toStdString());
    const auto loaded = HeadTrackedBrirBundleSerializer::load (file);
    check (loaded.bundle && loaded.bundle->anchors.size() == 9, loaded.error.toStdString());
    for (int i = 0; i < 9; ++i)
    {
        const auto& brir = *loaded.bundle->anchors[(size_t) i].brir;
        checkNear (findPeakIndex (brir.getChannel (ResponseChannel::rightSpeakerToRightEar))
                   - findPeakIndex (brir.getChannel (ResponseChannel::leftSpeakerToLeftEar)),
                   (4 - i) * 3, 0, "bundle offset");
    }
}

double magnitudeDb (const Signal& samples, double hz)
{
    std::complex<double> value {};
    const auto step = std::polar (1.0, -juce::MathConstants<double>::twoPi * hz / 48000);
    std::complex<double> phase { 1, 0 };
    for (float sample : samples)
    {
        value += (double) sample * phase;
        phase *= step;
    }
    return 20 * std::log10 (std::abs (value));
}

template <int low, int high>
void unityLoopback()
{
    const auto resolved = measurements::resolveMeasurementSweep (
        measurements::MeasurementDomain::binaural, { low, high }, 48000, 1.0, 256, 16800);
    const auto prepared = bmp::prepareSweep (resolved.definition);
    const auto& x = prepared.playbackSignal;
    const auto mono = bmp::processCapturedMonoPass (x, 48000, prepared,
        measurements::makeOmnidirectionalProcessingOptions (48000, low));
    const auto stereo = bmp::processCapturedPass ({ x, x }, 48000, 0, prepared, {});
    const double hz = high == 20000 ? 1000 : 80;
    check (mono.available, mono.error.toStdString());
    checkNear (magnitudeDb (mono.finalResponses[0], hz), 0, 0.2, "mono in-band dB");
    check (stereo.available, stereo.error.toStdString());
    checkNear (magnitudeDb (stereo.finalResponses[1], hz), 0, 0.2, "binaural in-band dB");
    check (stereo.sweepRangeHz && mono.sweepRangeHz == stereo.sweepRangeHz
           && stereo.sweepRangeHz->at (0) == resolved.definition.startHz
           && stereo.sweepRangeHz->at (1) == resolved.definition.endHz, "lost excitation band");
    std::cout << low << "-" << high << " Hz mono " << magnitudeDb (mono.finalResponses[0], hz)
              << " dB binaural " << magnitudeDb (stereo.finalResponses[1], hz) << " dB\n";
}

void wavelet()
{
    const auto pass = process (recording (853, 0));
    checkNear (pass.directPeakSample, pass.globalDirectPeakSample, 0, "first lobe used as direct peak");
}

void independentCapture()
{
    const auto excitation = measurements::prepareIndependentBinauralSweep (sweep());
    check ((bool) excitation, excitation.error.toStdString());
    Pair native;
    for (size_t c = 0; c < 2; ++c)
    {
        native[c].resize (excitation.playback.size());
        const size_t delay = 1500 + c * 13;
        for (size_t i = delay; i < native[c].size(); ++i)
            native[c][i] = 0.125f * excitation.playback[i - delay];
    }
    const auto recovered = measurements::recoverIndependentBinauralSweep (native, 0, sweep(), excitation.timing);
    check ((bool) recovered, recovered.error.toStdString());
    bmp::ProcessingOptions options;
    options.directPeakHintSample = recovered.timing.targetDirectPeakSample;
    options.excitationGainLinear = 0.125;
    auto pass = bmp::processCapturedPass (recovered.targets, 48000, 0, sweep(), options);
    check (pass.available && pass.sweepOriginSample < 0, pass.error.toStdString());
    checkNear (pass.finalWindowCenterSamples[1] - pass.finalWindowCenterSamples[0], 13, 0, "clock recovery ITD");
    measurement_ui::addClockRecoveryDiagnostics (pass, recovered.timing);
    check (! pass.notes.isEmpty() && pass.warnings.isEmpty(), pass.warnings.joinIntoString (" / ").toStdString());
}

void clockNote()
{
    bmp::MeasurementPassResult pass;
    measurements::AcousticTimingResult timing;
    timing.clockDriftPpm = 11;
    timing.warning = "Recovered clock (11 ppm)";
    measurement_ui::addClockRecoveryDiagnostics (pass, timing);
    check (pass.notes.size() == 1 && pass.notes[0] == timing.warning, "lost recovery information");
    check (measurementHandoffIssue ({}, pass.warnings, {}).isEmpty(), "clock information blocked handoff");
    timing.clockDriftPpm = -251;
    measurement_ui::addClockRecoveryDiagnostics (pass, timing);
    check (measurementHandoffIssue ({}, pass.warnings, {}).isNotEmpty(), "lost actual clock warning");
    pass.warnings.clear();
    timing.clockDriftPpm = 0;
    timing.target.ambiguousPeak = true;
    measurement_ui::addClockRecoveryDiagnostics (pass, timing);
    check (! pass.warnings.isEmpty(), "ambiguous arrival lost");
}

void windowStart()
{
    const auto path = anechoic();
    const auto start = measurements::findRewStyleIrStart (path, 34);
    checkNear (start.sample, 28, 0, "first 10% crossing");
    check (start.reliable, start.warning.toStdString());
}

void deadCorrection()
{
    Pair channels { Signal (8192), Signal (8192) };
    channels[0][257] = 0.5f;
    std::mt19937 rng (884);
    std::normal_distribution<float> noise (0, 1.e-4f);
    for (auto& sample : channels[1]) sample = noise (rng);
    const auto correction = deriveMicCalibrationCompensation (
        *MicCalibrationData::createFromChannels ("test", 48000, channels));
    check (! correction.valid && correction.error.isNotEmpty(), "preamp noise accepted as right calibration");
}

void unsuitableCorrection()
{
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto file = folder.path.getChildFile ("music.wav");
    Pair channels { Signal (480000, 0.25f), Signal (480000, 0.25f) };
    juce::String error;
    check (MicCalibrationData::createFromChannels ("test", 48000, channels)->saveToWavFile (file, formats, error),
           "long WAV fixture");
    const auto loaded = MicCalibrationData::loadFromFile (file, formats);
    check (! loaded && loaded.error.isNotEmpty(), "ten-second recording accepted as correction");
}

void calibrationControls()
{
    Pair channels { Signal (8192), Signal (8192) };
    channels[0][256] = 0.2f;
    auto derive = [&] (int offset, float right)
    {
        std::fill (channels[1].begin(), channels[1].end(), 0.0f);
        channels[1][(size_t) (256 + offset)] = right;
        return deriveMicCalibrationCompensation (*MicCalibrationData::createFromChannels ("pair", 48000, channels));
    };
    const auto good = derive (2, 0.2f * juce::Decibels::decibelsToGain (-3.f));
    check (good.valid && good.sampleShift[0] == 1 && good.sampleShift[1] == -1, "adjacent capsules");
    checkNear (juce::Decibels::gainToDecibels (good.gainLinear[1]), 1.5, 0.01, "right compensation");
    check (derive (-48, 0.2f).valid, "one millisecond spacing");
    for (const auto& bad : { derive (0, 0.002f), derive (100, 0.2f), derive (0, 0.0f) })
        check (! bad.valid && bad.error.isNotEmpty(), "bad calibration or missing reason");
    channels[0][256] = 4.9f;
    const auto hot = derive (0, 3.5f);
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto file = folder.path.getChildFile ("pair.wav");
    juce::String error;
    const auto save = [&] { return MicCalibrationData::createFromChannels ("pair", 48000, channels)
        ->saveToWavFile (file, formats, error); };
    check (hot.valid && save(), "hot capture");
    const auto loaded = MicCalibrationData::loadFromFile (file, formats);
    check (loaded.data != nullptr, loaded.error.toStdString());
    check (deriveMicCalibrationCompensation (*loaded.data).gainLinear == hot.gainLinear, "level changed");
    std::fill (channels[1].begin(), channels[1].end(), 1.e-4f);
    check (save(), "dead recording fixture");
    const auto dead = MicCalibrationData::loadFromFile (file, formats);
    check (! dead && dead.error.isNotEmpty(), "dead microphone file loaded");
}

void windowControls()
{
    using namespace measurements;
    Signal samples (12001);
    samples[10000] = 1;
    samples[400] = -0.11f;
    check (! findRewStyleIrStart (samples, 10000).reliable, "early click accepted");
    samples[400] = 0.09f;
    samples[9904] = -0.1f;
    samples[11000] = 3;
    const auto start = findRewStyleIrStart (samples, 10000);
    check (start.reliable && start.sample == 9904, "two millisecond boundary");
    check (! findRewStyleIrStart (samples, 10000, 44100).reliable, "rate-dependent guard");
    samples[9990] = std::numeric_limits<float>::quiet_NaN();
    check (! findRewStyleIrStart (samples, 10000).reliable, "invalid prefix");
    check (! findRewStyleIrStart ({ 1.f }, 0).reliable, "no pre-roll");
}

void levelProvenance()
{
    measurements::MeasurementPath wide, sub;
    wide.sampleRate = sub.sampleRate = 48000;
    check (! bmp::haveComparableSweepLevels (wide, sub), "unknown pair assumed comparable");
    wide.sweepRangeHz = std::array { 5., 21600. };
    check (! bmp::haveComparableSweepLevels (wide, sub), "legacy mixed with calibrated");
    sub.sweepRangeHz = std::array { 5., 400. };
    check (! bmp::haveComparableSweepLevels (wide, sub), "whole bands differ");
    check (bmp::haveComparableSweepLevels (wide, sub, 60), "normalised common band");
    check (! bmp::haveComparableSweepLevels (wide, sub, 900), "unexcited band");
    sub.sweepRangeHz = wide.sweepRangeHz;
    check (bmp::haveComparableSweepLevels (wide, sub), "equal sweeps");
    sub.sweepRangeHz = std::array { 5., 25000. };
    check (! bmp::haveComparableSweepLevels (wide, sub, 60), "invalid band");
}

void mixedVersions()
{
    using namespace measurements;
    const auto review = [] (const std::vector<std::optional<std::array<double, 2>>>& ranges, bool expected, const char* says, const char* what)
    {
        std::vector<MeasurementPath> paths (ranges.size());
        std::vector<const MeasurementPath*> used;
        for (size_t i = 0; i < ranges.size(); ++i)
        {
            paths[i].sampleRate = 48000;
            paths[i].sweepRangeHz = ranges[i];
            used.push_back (&paths[i]);
        }
        bool mismatch = ! expected;
        const auto text = roomCorrectionSweepReview (used, &mismatch);
        check (mismatch == expected, std::string (what) + ": comparable " + std::to_string (! mismatch));
        check (*says == 0 ? text.isEmpty() : text.contains (juce::String::fromUTF8 (says)), std::string (what) + ": " + text.toStdString());
    };
    const std::optional<std::array<double, 2>> old, wide { { 5., 21600. } }, bass { { 5., 540. } };
    review ({ old, wide }, true, "이전 버전", "old then new");
    review ({ wide, old }, true, "이전 버전", "new then old");
    review ({ bass, bass, old, bass }, true, "이전 버전", "one old output among bass sweeps");
    review ({ old, wide, bass }, true, "모든 출력", "old and two ranges");
    review ({ old, old, old }, false, "기록이 없는", "whole old project");
    review ({ old }, false, "기록이 없는", "one old output");
    review ({ wide, wide }, false, "", "whole new project");
    review ({ wide, bass }, true, "서로 다릅니다", "two new ranges");
    review ({}, false, "", "nothing measured");
}

void koreanErrors()
{
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto file = folder.path.getChildFile ("a.wav");
    const auto korean = [] (const juce::String& text, const char* what)
    {
        check (text.isNotEmpty() && ! text.containsAnyOf ("abcdefghijklmnopqrstuvwxyz"), std::string (what) + ": " + text.toStdString());
    };
    const auto both = [&] (const char* what)
    {
        korean (BrirData::loadFromFile (file, formats).error, what);
        korean (MicCalibrationData::loadFromFile (file, formats).error, what);
    };
    both ("missing file");
    check (file.replaceWithText ("not audio"), "fixture");
    both ("no audio file");
    juce::String error;
    const Signal quiet (512);
    check (BrirData::createFromChannels ("quiet", 48000, { quiet, quiet, quiet, quiet })->saveToWavFile (file, formats, error), error.toStdString());
    korean (BrirData::loadFromFile (file, formats).error, "silent file");
    check (folder.path.getChildFile ("b.wav").createDirectory().wasOk(), "folder fixture");
    check (! BrirData::createFromChannels ("quiet", 48000, { quiet, quiet, quiet, quiet })
               ->saveToWavFile (folder.path.getChildFile ("b.wav"), formats, error), "folder overwritten");
    korean (error, "folder in the way");
    check (! measurements::MeasurementSetExporter::exportSelected ({}, file, error), "empty export");
    korean (error, "nothing selected");
    for (const auto& range : { std::array { 500., 100. }, std::array { 1., 100. } })
    {
        const auto sweepError = measurements::resolveMeasurementSweep (measurements::MeasurementDomain::binaural,
                                                                       { range[0], range[1] }, 48000, 1, 256, 256).error;
        check (sweepError.contains (juce::String::fromUTF8 ("~20000 Hz에서")), sweepError.toStdString());
    }
}

void measuredWindows()
{
    using namespace measurements;
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto file = folder.path.getChildFile ("pair.wav");
    juce::String error;
    for (const auto& fixture : { "Bass/iosr_fc_left_untrimmed.wav", "Bass/default_bass.wav",
                                 "Anechoic/default_anechoic.wav" })
    {
        const auto source = juce::File (juce::String::fromUTF8 (__FILE__)).getParentDirectory()
            .getChildFile ("../../../assets/ResponseDefaults").getChildFile (fixture);
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (source));
        check (reader && reader->sampleRate == 48000, fixture);
        juce::AudioBuffer<float> buffer ((int) reader->numChannels, (int) reader->lengthInSamples);
        check (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true), fixture);
        for (int ear = 0; ear < buffer.getNumChannels(); ++ear)
        {
            Signal path (buffer.getReadPointer (ear), buffer.getReadPointer (ear) + buffer.getNumSamples());
            const int peak = findPeakIndex (path);
            const auto start = findRewStyleIrStart (path, peak);
            const int expected = peak == 1818 ? 1810 : peak == 96 ? 88 : 28 + ear;
            check (start.reliable && start.sample == expected, std::string (fixture) + " onset");
            for (const auto delay : { 4, 8, 13, 20, 30 })
            {
                Paths shifted { path, path, path, path };
                for (int c : { 1, 2 })
                {
                    auto& samples = shifted[(size_t) c];
                    samples.insert (samples.begin(), delay, 0.f);
                    samples.resize (path.size());
                }
                const auto itd = analyseBrirItd (shifted, 48000);
                check (itd.valid && itd.leftItdSamples == delay && itd.rightItdSamples == delay, fixture);
            }

            // The two channels published for the head response exercise the entire capture chain.
            if (buffer.getNumChannels() != 2) continue;
            Signal response (sweep().playbackSignal.size());
            for (int i = 0; i < (int) path.size(); ++i)
                juce::FloatVectorOperations::addWithMultiply (response.data() + i, sweep().playbackSignal.data(),
                    0.125f * path[(size_t) i], (int) response.size() - i);
            const auto render = [&] (int offset)
            {
                Signal samples (response.size());
                std::copy_n (response.begin(), response.size() - (size_t) offset, samples.begin() + offset);
                return samples;
            };
            const auto left = process ({ render (611), render (624) });
            const auto right = process ({ render (641), render (628) }, 1);
            const auto pair = bmp::rebuildBinauralPair (left, right, {});
            const auto result = bmp::assembleMeasurement (&pair[0], &pair[1]);
            check (result.ready && result.speakerArrivalDifferenceMeasured
                   && left.warnings.isEmpty() && right.warnings.isEmpty(), "capture not clean");
            const auto original = BrirData::createFromChannels ("room", 48000, result.finalChannels);
            check (original->saveToWavFile (file, formats, error), error.toStdString());
            const auto stored = BrirData::loadFromFile (file, formats);
            check (stored.data != nullptr, stored.error.toStdString());
            for (int c = 0; c < 4; ++c)
            {
                MeasurementPath item;
                item.sampleRate = 48000;
                item.impulseSamples = stored.data->getChannel ((ResponseChannel) c);
                item.sweepRangeHz = pair[(size_t) c / 2].sweepRangeHz;
                item.validatedDirectPeakSample = pair[(size_t) c / 2].finalWindowCenterSamples[(size_t) c % 2];
                check (item.sweepRangeHz && item.sweepRangeHz->at (1) == 21600, "missing resolved range");
                const auto ir = findRewStyleIrStart (item.impulseSamples, item.validatedDirectPeakSample);
                check (ir.reliable, ir.warning.toStdString());
                const auto win = buildImpulseWindow (8192, item.sampleRate,
                    { ImpulseWindowType::tukey025, ImpulseReferenceMode::irStart, ir.sample, 125, 500 });
                const auto gated = applyImpulseWindow (item.impulseSamples, win);
                const int delays[] { 0, 13, 30, 17 };
                check (win.isEnabled() && gated != item.impulseSamples, "default window not applied");
                checkNear (findPeakIndex (gated), 256 + delays[c], 0, "windowed arrival");
                checkNear (magnitudeDb (gated, 1000), magnitudeDb (path, 1000), 0.2, "windowed level");
            }
        }
    }
}

void legacyFinalOnly()
{
    bmp::MeasurementPassResult pass;
    pass.available = true;
    pass.sampleRate = 48000;
    pass.directPeakSample = 121;
    pass.finalResponses = { Signal (1024), Signal (1024) };
    pass.finalResponses[0][121] = 1;
    pass.finalResponses[1][134] = 0.2f;
    const auto rebuilt = bmp::rebuildPassFinalStage (pass, {});
    check (rebuilt.available && rebuilt.finalResponses == pass.finalResponses, "final-only legacy capture erased");
}

void echoWindow()
{
    const auto pass = process (recording (420, 0, 0.05f, 0, 0.6f, 3.16228f));
    check (pass.available && ! pass.warnings.isEmpty(), "echo fixture");
    checkNear (pass.finalWindowCenterSamples[0], 256, 0, "near-ear centre on reflection");
    checkNear (pass.finalWindowCenterSamples[1], 269, 0, "far-ear centre on reflection");
}

void shortCorrection()
{
    Pair channels { Signal (96, 0.4f), Signal (96, 0.4f) };
    const auto correction = deriveMicCalibrationCompensation (*MicCalibrationData::createFromChannels ("dc", 48000, channels));
    check (! correction.valid && correction.error.isNotEmpty(), "short DC accepted as correction");
    channels = { Signal (96), Signal (96) };
    channels[0][44] = channels[1][45] = 0.25f;
    check (deriveMicCalibrationCompensation (*MicCalibrationData::createFromChannels ("short", 48000, channels)).valid,
           "short impulse rejected");
}

void truncatedWav()
{
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    juce::String error;
    const auto file = folder.path.getChildFile ("truncated.wav");
    Paths paths;
    for (auto& path : paths) { path.resize (8192); path[256] = 0.5f; }
    const auto source = BrirData::createFromChannels ("short", 48000, paths);
    check (source->saveToWavFile (file, formats, error), "write fixture");
    juce::MemoryBlock bytes;
    check (file.loadFileAsData (bytes), "read fixture");
    // The samples decide. Extra data after them and a wrong outer size are harmless.
    auto harmless = bytes;
    const juce::uint32 outer = juce::ByteOrder::swapIfBigEndian ((juce::uint32) bytes.getSize() + 100000);
    harmless.copyFrom (&outer, 4, 4);
    harmless.append ("LIST", 4);
    check (file.replaceWithData (harmless.getData(), harmless.getSize()) && hasCompleteMeasurementPayload (file),
           "complete samples refused");
    check (file.replaceWithData (bytes.getData(), bytes.getSize() / 2), "shorten");
    const auto loaded = BrirData::loadFromFile (file, formats);
    check (! loaded && loaded.error.isNotEmpty(), "missing WAV tail accepted");
}

void layoutOrder()
{
    ScopedFolder folder;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto file = folder.path.getChildFile ("renamed.wav");
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    auto writer = format.createWriterFor (stream, juce::AudioFormatWriterOptions{}
        .withSampleRate (48000).withNumChannels (4).withBitsPerSample (32)
        .withMetadata (juce::WavAudioFormat::riffInfoComment,
                       "SPARC DSP layout responses; channel order is in layout-response.json; no export gain or trim."));
    juce::AudioBuffer<float> samples (4, 512);
    samples.clear();
    for (int c = 0; c < 4; ++c) samples.setSample (c, 256 + c, 0.5f);
    check (writer && writer->writeFromAudioSampleBuffer (samples, 0, 512), "layout fixture");
    writer.reset();
    check (! BrirData::loadFromFile (file, formats), "marked layout guessed ear order");
}

void duplicateInputs()
{
    Paths h;
    for (int c = 0; c < 4; ++c)
    {
        h[(size_t) c].resize (8192);
        h[(size_t) c][256] = c < 2 ? 0.5f : 0.4f;
    }
    check (! shouldMirrorMeasurementToProcessorCache (analyseBrirSanity (h, 48000)),
           "identical microphone rows permitted as XTC source");
    h[1][257] = h[2][257] = 0.01f;
    check (analyseBrirSanity (h, 48000).isReliable(), "distinct zero-ITD paths rejected");
}

void legacyMidpoint()
{
    auto source = [] (int offset)
    {
        Paths h;
        for (size_t c = 0; c < 4; ++c)
        {
            h[c].resize (4096);
            h[c][(size_t) (256 + offset) + c] = 0.5f;
        }
        return BrirData::createFromChannels ("legacy", 48000, std::move (h));
    };
    const auto centre = source (0);
    for (const int delta : { 1, 2, 3, 0 })
    {
        const auto left = source (-delta);
        const auto bank = buildInterpolatedLateralBrirBank (left, centre, source (delta), 2, { 256 });
        check (bank && bank.nodes[0].brir == left && bank.nodes[2].brir == centre, "endpoint changed");
        for (int c = 0; c < 4; ++c)
        {
            const auto& mid = bank.nodes[1].brir->getChannel ((ResponseChannel) c);
            for (double f : { 1000., 16000., 18000. })
                checkNear (magnitudeDb (mid, f), 20 * std::log10 (0.5), 0.5, "midpoint dB");
        }
    }
}

void personalProfile()
{
    ScopedFolder folder;
    const auto file = folder.path.getChildFile (juce::String::fromUTF8 ("개인 귀.sofa"));
    check (juce::File (juce::String::fromUTF8 (__FILE__)).getParentDirectory()
        .getChildFile ("../../AizuEleWOF@48000.sofa").copyFileTo (file), "copy SOFA");
    const auto a = PersonalHrirProfile::loadSimpleFreeFieldSofa (file);
    check (a && a.profile->getSampleRate() == 48000 && a.profile->getDirections().size() == 72,
           a.error.toStdString());
    const auto b = PersonalHrirProfile::create ("rebuilt", 48000, a.profile->getDirections());
    check (b && b.profile->hasCircularHorizontalCoverage(), "profile round trip");
    for (double angle : { -180., -30., 22.5, 180. })
    {
        const auto x = a.profile->sampleHorizontal (angle), y = b.profile->sampleHorizontal (angle + 360);
        check (x && y && x.leftEar == y.leftEar && x.rightEar == y.rightEar, "changed HRIR samples");
    }
    check (file.replaceWithText ("broken"), "malformed SOFA");
    check (! PersonalHrirProfile::loadSimpleFreeFieldSofa (file), "broken SOFA accepted");
    {
        auto stream = file.createOutputStream();
        check (stream && stream->setPosition (0) && stream->truncate().wasOk(), "empty SOFA");
    }
    check (file.existsAsFile() && file.getSize() == 0, "SOFA fixture must exist");
    const auto empty = PersonalHrirProfile::loadSimpleFreeFieldSofa (file);
    check (! empty && empty.error.contains ("0 byte"), "empty SOFA indistinguishable from malformed");
}

const Suite suite { "measurebrir", {
    { "truncated-wav", truncatedWav }, { "layout-order", layoutOrder }, { "duplicate-inputs", duplicateInputs },
    { "legacy-midpoint", legacyMidpoint }, { "personal-profile", personalProfile },
    { "clock-capture", independentCapture },
    { "legacy-final", legacyFinalOnly }, { "echo-window", echoWindow }, { "short-correction", shortCorrection },
    { "measured-windows", measuredWindows }, { "calibration-controls", calibrationControls },
    { "window-controls", windowControls }, { "level-provenance", levelProvenance },
    { "mixed-versions", mixedVersions }, { "korean-errors", koreanErrors },
    { "unity-wide", unityLoopback<10, 20000> }, { "unity-500", unityLoopback<10, 500> },
    { "unity-200", unityLoopback<10, 200> }, { "unity-sub", unityLoopback<20, 120> },
    { "wavelet", wavelet }, { "clock-note", clockNote }, { "ir-start", windowStart },
    { "dead-correction", deadCorrection }, { "long-correction", unsuitableCorrection },
    { "timing-controls", timingControls }, { "commit-controls", commitControls },
    { "export-controls", exportControls }, { "arrival-controls", arrivalControls },
    { "ear-controls", earControls }, { "nine-positions", bundleTiming },
    { "brir-export", brirExport }, { "capture-level", captureLevel }, { "correction-export", correctionExport },
    { "speaker-time", speakerTime }, { "clean-arrival", cleanArrival }, { "latency", latency },
    { "input-trim", inputTrim }, { "silence", noArrival }, { "noise", noiseOnly }, { "ear-time", earTime }
} };
}
