// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Measurements/CorrectionFilterExporter.h"
#include "Measurements/RoomCorrectionApplyRequest.h"
#include "Measurements/RoomCorrectionStages.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Routing/CorrectionEq.h"
#include <algorithm>
#include <complex>

namespace
{
using namespace xtc;
using namespace xtc::measurements;
using namespace sparc::test;

struct Room
{
    RoutingState route;
    std::vector<MeasurementPath> paths;
    RoomCorrectionStageSettings settings;
    explicit Room (int count) : paths ((size_t) count)
    {
        route.outputChannels.resize (paths.size());
        // Routing and timing are independent of the long log-smoothing analysis grid.
        settings.useLegacyDesignConditioning = true;
        settings.crossover.firLength = settings.correction.firLength = 1024;
        settings.crossover.maximumBoostDb = 3;
        settings.alignment.searchRangeMs = 5;
        for (int i = 0; i < count; ++i)
        {
            auto& o = route.outputChannels[(size_t) i];
            auto& m = paths[(size_t) i];
            o.speakerPosition = i == 0 ? "FL" : i == 1 ? "FR" : i == 2 ? "SUB1" : "SUB2";
            o.role = m.outputRole = i < 2 ? OutputRole::speaker : OutputRole::lfe;
            o.source = i == 0 ? OutputSourceSelect::programBusLeft
                : i == 1 ? OutputSourceSelect::programBusRight : OutputSourceSelect::both;
            m.key = { { MeasurementTargetDomain::hardwareOutput, i }, MeasurementReceiverRole::omnidirectionalMicrophone };
            m.routingOutputIndex = i;
            m.sampleRate = 48000;
            m.impulseSamples.resize (2048);
            m.validatedDirectPeakSample = 256;
            m.impulseSamples[256] = 1;
            m.acousticTiming.status = AcousticTimingStatus::valid;
            m.acousticTiming.referenceOutputIndex = 0;
            m.impulseWindow.type = ImpulseWindowType::off;
        }
    }
    void arrival (size_t i, double samples)
    {
        paths[i].acousticTiming.relativeDelaySamples = samples;
        paths[i].acousticTiming.relativeDelayMs = samples / 48;
    }
    RoomCorrectionStageResult cross (const RoomCorrectionStageResult* saved = nullptr)
    {
        return designRoomCorrectionCrossover (paths, route, settings, {}, nullptr, saved);
    }
};

void freshLayout()
{
    Room room (3);
    auto& outputs = room.route.outputChannels;
    outputs[0].source = outputs[1].source = OutputSourceSelect::off;
    outputs[2].source = outputSourceForInputChannel (3);
    auto cross = room.cross();
    check (cross.valid, "Fresh FL/FR/SUB crossover: " + cross.error.toStdString());
    auto result = designRoomCorrectionFullCorrection (cross, room.route, room.settings);
    check (result.valid, result.error.toStdString());
    for (const auto& out : result.outputs)
        outputs[(size_t) out.outputIndex].dsp.delayMs = out.mixDelayMs;
    auto prediction = predictRoomCorrectionMeasurement (result, room.route);
    check (prediction.valid && prediction.channels.size() == 3, "Missing L, R or discrete LFE prediction");
    for (int i = 0; i < 2; ++i)
    {
        const auto& channel = prediction.channels[(size_t) i];
        checkNear (channel.programBusIndex, i, 0, "Front bus");
        checkNear (std::abs (channel.complexResponse.front() - prediction.outputs[(size_t) i].complexResponse.front()
            - prediction.outputs[2].complexResponse.front()), 0, 2.e-5, "Independent front plus SUB excitation");
    }
    checkNear (prediction.channels.back().programBusIndex, 3, 0, "Dedicated LFE bus");
}

void dedicatedOnly()
{
    Room room (3);
    room.route.outputChannels[2].source = outputSourceForInputChannel (3);
    const auto c = room.cross();
    check (! c.valid && c.error.contains ("SUB1") && c.error.contains (juce::String::fromUTF8 ("저역")),
           "Dedicated LFE requires a named routing remedy: " + c.error.toStdString());
}

void feedBoundaries()
{
    Room room (3);
    auto& outputs = room.route.outputChannels;
    outputs[0].source = outputs[1].source = OutputSourceSelect::off;
    outputs[2].source = outputSourceForInputChannel (3);
    auto feeds = [&] { return resolveRoomCorrectionFeeds (room.route, room.settings.feeds); };
    room.settings.feeds.redirectBass = false;
    check (feeds().error.contains ("SUB1"), "Global redirect disabled");
    room.settings.feeds.redirectBass = true;
    outputs[0].endpoint.redirectBass = outputs[1].endpoint.redirectBass = false;
    check (feeds().error.contains ("SUB1"), "No main redirects bass");
    outputs[1].endpoint.bassSupport = true;
    auto resolved = feeds();
    check (resolved.error.isEmpty() && outputSourceInputMask (resolved.outputs[2].source) == 10,
           "FR support feeds right plus dedicated LFE only");
    checkNear (resolved.outputs[2].bassGain, 1 / std::sqrt (2.), 1.e-9, "Normalized SUB share");
    outputs[2].endpoint.bassWeight = 0;
    check (feeds().error.contains ("SUB1"), "Zero-weight SUB");
    outputs[2].endpoint.bassWeight = 1;
    outputs[2].endpoint.direct = outputs[2].endpoint.early = outputs[2].endpoint.late = 0;
    check (feeds().error.contains ("SUB1"), "SUB has no active Scene component");
    outputs[2].endpoint.direct = 1;
    room.settings.feeds.mode = RoomCorrectionFeedSettings::Mode::stereo;
    checkNear (feeds().outputs[2].bassGain, .5 / std::sqrt (2.), 1.e-9, "Stereo fold-down");
    room.settings.feeds.mode = RoomCorrectionFeedSettings::Mode::bypass;
    check (feeds().error.contains ("SUB1"), "Bypass must retain dedicated LFE only");
    outputs[2].source = OutputSourceSelect::programBusLeft;
    room.settings.feeds.mode = RoomCorrectionFeedSettings::Mode::automatic;
    check (feeds().outputs[2].source == OutputSourceSelect::programBusLeft, "Explicit legacy source changed");
}

void staleSubs()
{
    Room room (4);
    room.arrival (3, 576);
    room.settings.alignment.searchRangeMs = 30;
    const auto integrated = designRoomCorrectionSubIntegration (room.paths, room.route, room.settings);
    check (integrated.valid, integrated.error.toStdString());
    room.settings.alignment.searchRangeMs = 5;
    check (! room.cross (&integrated).valid, "Reused 12 ms SUB alignment after changing range to 5 ms");
    room.settings.alignment.searchRangeMs = 30;
    room.settings.alignment.coarseStepMs = .5;
    check (! integrated.matchesIntegration (room.settings), "Search step changed");
    room.settings.alignment.coarseStepMs = .25;
    room.settings.crossover.correctionHighHz = 120;
    check (! room.cross (&integrated).valid, "Integration band changed");
    room.settings.crossover.correctionHighHz = 160;
    room.settings.targetLevelDb = -1;
    check (room.cross (&integrated).valid, "Target-only change should retain SUB integration");
}

void oneSidedSub()
{
    Room room (3);
    room.route.outputChannels[2].source = OutputSourceSelect::programBusLeft;
    room.paths[0].impulseSamples[256] = -1;
    room.paths[1].impulseSamples[256] = 1.5f;
    room.settings.crossover.maximumCutDb = room.settings.crossover.maximumBoostDb = 0;
    room.settings.alignSubwoofers = false;
    const auto unaligned = room.cross();
    check (unaligned.valid, unaligned.error.toStdString());
    std::vector<RoomCorrectionSystemResponse> inputs;
    for (const auto& o : unaligned.outputs) inputs.push_back (o.predicted);
    const auto expected = alignRoomCorrectionSystem (inputs, 80, 0, room.settings.alignment);
    check (expected.valid, expected.error.toStdString());
    room.settings.alignSubwoofers = true;
    const auto aligned = room.cross();
    check (aligned.valid, aligned.error.toStdString());
    checkNear (aligned.outputs[2].mixDelayMs - aligned.outputs[0].mixDelayMs,
               expected.relativeSubDelayMs, .0001, "L-only SUB alignment vs independent bus scoring");
    check (aligned.outputs[2].inverted == expected.invertSubwoofer, "L-only SUB polarity");
}

void fractionalDelay()
{
    Room room (2);
    room.arrival (1, 24.5);
    auto result = room.cross();
    check (result.valid, result.error.toStdString());
    const auto& response = result.outputs[0].predicted;
    const auto bin = (size_t) (std::lower_bound (response.frequenciesHz.begin(), response.frequenciesHz.end(), 18000.)
        - response.frequenciesHz.begin());
    const auto z = std::polar (1., -juce::MathConstants<double>::twoPi * response.frequenciesHz[bin] / 48000.);
    checkNear (std::abs (response.correctedComplex[bin] - std::pow (z, 24) * (.5 + .5*z)), 0, 1.e-5, "Mix linear delay at 18 kHz");
    checkNear (20*std::log10 (std::abs (result.mainAverage.back())), -4.021334, .002, "20 kHz average");
}

void edgeBoost()
{
    Room room (2);
    auto& dsp = room.route.outputChannels[0].dsp;
    dsp.peqBands.front() = { true, PeqBandType::bell, 20, 3.25, 35 };
    const auto c = room.cross();
    check (c.valid, c.error.toStdString());
    const auto atEdge = 20*std::log10 (std::abs (correctionEqResponse (dsp, 20, 48000)));
    check (c.outputs[0].maximumCombinedBoostDb >= atEdge - .001, "Missed 20 Hz gain peak");
    check (c.warning.isNotEmpty(), "No over-budget warning");
    checkNear (roomCorrectionHeadroomGainDb (c.outputs[0].composed, dsp, 3),
               3 - c.outputs[0].maximumCombinedBoostDb, .001, "Legacy and staged headroom disagree");
}

void sweepReview()
{
    Room room (2);
    const auto warning = [&] { return room.cross().warning.contains (juce::String::fromUTF8 ("스윕")); };
    check (warning(), "Unknown sweep range passed without review");
    room.paths[0].sweepRangeHz = std::array<double, 2>{10, 20000};
    room.paths[1].sweepRangeHz = std::array<double, 2>{10, 200};
    check (warning(), "Mixed sweeps passed without review");
    room.paths[1].sweepRangeHz = room.paths[0].sweepRangeHz;
    check (! warning(), "Same normalised range unnecessarily flagged");
    room.paths[1].responseCalibrationIdentity = "other";
    check (! room.cross().valid, "Different response calibration accepted");
}

void rateWindow()
{
    Room room (2);
    auto& p = room.paths.front();
    p.impulseWindow.type = ImpulseWindowType::tukey025;
    p.impulseSamples[136] = .2f;
    std::vector<float> out;
    juce::String error;
    p.sampleRate = 96000;
    check (prepareCorrectionInput (p, out, error), "96 kHz 1.25 ms onset refused");
    p.sampleRate = 44100;
    p.impulseSamples[136] = 0;
    p.impulseSamples[166] = .2f;
    check (! prepareCorrectionInput (p, out, error) && out.empty(), "44.1 kHz >2 ms onset accepted");
    p.impulseWindow.referenceMode = ImpulseReferenceMode::directPeak;
    check (prepareCorrectionInput (p, out, error), "Explicit peak refused");
}

void namedRefusal()
{
    Room room (2);
    room.paths.back().sampleRate = 44100;
    const auto error = room.cross().error;
    check (error.contains ("FR") && error.contains ("48"), "No FR sample rate remedy: " + error.toStdString());
}

void requestIndex()
{
    ScopedFolder folder;
    const auto file = pendingRoomCorrectionRequestFile (folder.path);
    RoomCorrectionApplyRequest r;
    r.sampleRate = 48000;
    r.expectedOutputChannelCount = 2;
    r.expectedOutputRoles.assign (2, OutputRole::speaker);
    r.expectedTopologyIdentifier = "a";
    r.requestId = "r";
    r.channels.push_back ({1, "test.wav", .5, {}, OutputRole::speaker, false, false, "right", "FR", 1, 1});
    juce::String error;
    check (writeRoomCorrectionApplyRequest (file, r, error), error.toStdString());
    check (readRoomCorrectionApplyRequest (file, r, error) && r.channels.front().outputChannel == 1, "Valid request failed");
    auto value = juce::JSON::parse (file);
    auto* channel = (*value["channels"].getArray())[0].getDynamicObject();
    channel->removeProperty ("outputChannel");
    check (file.replaceWithText (juce::JSON::toString (value)), "Fixture");
    check (! readRoomCorrectionApplyRequest (file, r, error), "Missing index silently mapped to FL");
    channel->setProperty ("outputChannel", 0.5);
    check (file.replaceWithText (juce::JSON::toString (value)), "Fixture");
    check (! readRoomCorrectionApplyRequest (file, r, error), "Fractional output silently mapped to FL");
    check (file.replaceWithText (R"({"schema":"sparc-room-correction-targets-v1","sampleRate":48000,"outputChannelCount":65537})"), "Target fixture");
    RoomCorrectionTargetSnapshot target;
    check (! readRoomCorrectionTargetSnapshot (file, target, error), "Unbounded legacy target");
    check (file.replaceWithText (R"({"schema":"sparc-room-correction-targets-v1","sampleRate":48000,"outputChannelCount":18})"), "Target fixture");
    check (readRoomCorrectionTargetSnapshot (file, target, error) && target.outputRoles.size() == 18, "Legacy fallback");
}

void exportedGain()
{
    ScopedFolder folder;
    const auto file = folder.path.getChildFile ("fir.wav");
    juce::String error;
    const auto text = [&] (double gain)
    {
        check (exportCorrectionFilter ({ { 1.f, .5f }, 48000, 1.5, "FR", gain }, file, error), error.toStdString());
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        check (reader != nullptr && reader->lengthInSamples == 2, "FIR length");
        juce::AudioBuffer<float> samples (1, 2);
        reader->read (&samples, 0, 2, 0, true, false);
        checkNear (samples.getSample (0, 0), 1, 0, "The gain must not be baked into the FIR");
        juce::MemoryBlock bytes;
        check (file.loadFileAsData (bytes), "Read");
        return std::string (static_cast<const char*> (bytes.getData()), bytes.getSize());
    };
    check (text (-6).find ("output gain -6.000 dB (not included") != std::string::npos, "Exported FIR does not name its output gain");
    check (text (0).find ("output gain") == std::string::npos, "Unity gain changed the comment");
}

void userGains()
{
    // FL and SUB were cut to the same number from different user gains. FR kept its trim.
    const auto outputs = [] (std::vector<std::pair<const char*, double>> rows)
    {
        RoutingState r;
        for (const auto& [name, gain] : rows)
        {
            OutputChannelConfig o;
            o.speakerPosition = name;
            o.dsp.gainDb = gain;
            r.outputChannels.push_back (o);
        }
        return r;
    };
    const auto apply = [] (RoomCorrectionWorkspace& w, const RoutingState& user, std::vector<std::pair<int, double>> installed)
    {
        RoomCorrectionWorkspace::Snapshot set;
        for (const auto& [output, gain] : installed)
        {
            RoomCorrectionDesignEntry e;
            e.key = { { MeasurementTargetDomain::hardwareOutput, output }, MeasurementReceiverRole::omnidirectionalMicrophone };
            e.preview.emplace();
            e.preview->appliedGainDb = gain;
            set.designs.push_back (e);
        }
        w.recordOutputGains (set, user);
        w.stageApply ("id", set);
        w.completeApply ("id");
    };
    const auto expect = [] (const RoomCorrectionWorkspace& w, const RoutingState& live, std::vector<double> wanted, const std::string& what)
    {
        const auto result = w.withUserGains (live);
        for (size_t i = 0; i < wanted.size(); ++i)
            checkNear (result.outputChannels[i].dsp.gainDb, wanted[i], 1.e-12, what + ", row " + std::to_string (i + 1));
    };
    RoomCorrectionWorkspace w;
    const double cut = -5.91399;
    expect (w, outputs ({ { "FL", cut } }), { cut }, "Nothing applied yet");
    apply (w, outputs ({ { "FL", 0 }, { "FR", -2 }, { "SUB1", -1 } }), { { 0, cut }, { 1, -2 }, { 2, cut } });
    expect (w, outputs ({ { "FL", cut + 1.e-9 }, { "FR", -2 }, { "SUB1", cut } }), { 0, -2, -1 }, "Installed gains");
    expect (w, outputs ({ { "FL", cut + .001 }, { "FR", -2.1 }, { "SUB1", 0 } }), { cut + .001, -2.1, 0 }, "Edited gains");
    expect (w, outputs ({ { "SUB1", cut }, { "FL", cut }, { "FR", -2 } }), { -1, 0, -2 }, "Rows in another port order");
    expect (w, outputs ({ { "SUB1", cut } }), { -1 }, "Fewer rows");
    expect (w, outputs ({ { "", cut }, { "C", cut } }), { cut, cut }, "Other speakers");
    expect (w, outputs ({ { "C", 0 }, { "FL", cut }, { "FL", cut } }), { 0, cut, cut }, "Two rows with one name");
    // A later set without FL does not forget its cut, and replaces the entry of the SUB.
    apply (w, outputs ({ { "", cut }, { "FR", -2 }, { "SUB1", -1 } }), { { 2, -3 } });
    expect (w, outputs ({ { "FL", cut }, { "FR", -2 }, { "SUB1", -3 } }), { 0, -2, -1 }, "Set for the SUB only");
    expect (w, outputs ({ { "FL", cut }, { "FR", -2 }, { "SUB1", cut } }), { 0, -2, cut }, "Replaced entry");
}

void followedGains()
{
    struct Row { const char* name; const char* filter; double gain; };
    const auto outputs = [] (std::vector<Row> rows)
    {
        RoutingState r;
        for (const auto& row : rows)
        {
            OutputChannelConfig o;
            o.speakerPosition = row.name;
            o.dsp.gainDb = row.gain;
            if (*row.filter != 0) o.convolution = { InputConvolutionMode::customFile, row.filter, -1 };
            r.outputChannels.push_back (o);
        }
        return r;
    };
    // FL was cut from -1 dB and the SUB from +6 dB. FR kept 0 dB although the user had +3 dB.
    const double cut = -5.91399;
    const std::vector<Row> start { { "FL", "a", cut }, { "FR", "b", 0 }, { "SUB1", "c", cut } };
    const auto run = [&] (std::vector<std::vector<Row>> steps, std::vector<double> wanted, const std::string& what, std::vector<bool> hidden = {})
    {
        RoomCorrectionWorkspace w;
        RoomCorrectionWorkspace::Snapshot set;
        for (int i = 0; i < 3; ++i)
        {
            RoomCorrectionDesignEntry e;
            e.key = { { MeasurementTargetDomain::hardwareOutput, i }, MeasurementReceiverRole::omnidirectionalMicrophone };
            e.preview.emplace();
            e.preview->appliedGainDb = start[(size_t) i].gain;
            set.designs.push_back (e);
        }
        w.recordOutputGains (set, outputs ({ { "FL", "", -1 }, { "FR", "", 3 }, { "SUB1", "", 6 } }));
        w.stageApply ("id", set);
        w.completeApply ("id");
        w.followOutputGains (outputs (start));
        for (size_t i = 0; i < steps.size(); ++i) w.followOutputGains (outputs (steps[i]), i + 1 < steps.size() ? hidden : std::vector<bool>());
        const auto result = w.withUserGains (outputs (steps.back()));
        for (size_t i = 0; i < wanted.size(); ++i)
            checkNear (result.outputChannels[i].dsp.gainDb, wanted[i], 1.e-12, what + ", row " + std::to_string (i + 1));
    };
    run ({ start }, { -1, 0, 6 }, "Nothing changed");
    run ({ { { "FL", "a", -3 }, start[1], start[2] }, start }, { cut, 0, 6 }, "Edited and set back");
    run ({ { start[0], start[1], { "SUB1", "", cut } }, start }, { -1, 0, cut }, "FIR removed and loaded again");
    run ({ { { "FL", "x", cut }, start[1], start[2] } , { { "FL", "x", cut }, start[1], start[2] } }, { cut, 0, 6 }, "Another FIR");
    run ({ { { "FR", "a", cut }, { "FL", "b", 0 }, start[2] } }, { -1, 0, 6 }, "Names exchanged");
    run ({ { start[2], start[0], start[1] } }, { 6, -1, 0 }, "Ports in another order");
    run ({ { { "", "c", cut }, { "", "a", cut }, start[1] } }, { 6, -1, 0 }, "Moved and unnamed");
    run ({ { { "FL", "a", cut }, { "SUB1", "", 0 }, { "None", "", 0 } } }, { -1, 0, 0 }, "SUB assigned to a reset output");
    run ({ { start[0], { "FR", "a", cut }, start[2] } }, { -1, -1, 6 }, "Linked copy");
    run ({ { start[0], { "FR", "a", cut }, start[2] }, { start[0], { "FR", "a", -3 }, start[2] }, { start[0], { "FR", "a", cut }, start[2] } },
         { -1, cut, 6 }, "Edited copy");
    // Outputs that are gone or owned by a matrix for a while keep their entries.
    run ({ { start[0], start[1] }, start }, { -1, 0, 6 }, "Fewer outputs for a while");
    run ({ { start[0], start[1], { "", "", 0 } }, start }, { -1, 0, 6 }, "Default row for a while");
    run ({ { start[2], start[0] }, start }, { -1, 0, 6 }, "Fewer outputs in another order");
    run ({ { start[2], { "FL", "a", -3 } }, start }, { cut, 0, 6 }, "Edited while the order was another one");
    run ({ { { "FL", "", 0 }, start[1], start[2] }, start }, { -1, 0, 6 }, "Matrix", { true, false, false });
    run ({ { { "FL", "", 0 }, start[1], start[2] }, { { "FL", "a", -3 }, start[1], start[2] }, start }, { cut, 0, 6 }, "Edited after the matrix", {});
}

const Suite suite { "roomcorrection", {
    { "user-gains", userGains }, { "followed-gains", followedGains },
    { "exported-gain", exportedGain },
    { "sweep-review", sweepReview }, { "window-rate", rateWindow },
    { "named-refusal", namedRefusal }, { "request-index", requestIndex },
    { "fresh-layout", freshLayout }, { "dedicated-only", dedicatedOnly }, { "feed-boundaries", feedBoundaries },
    { "stale-subs", staleSubs }, { "one-sided-sub", oneSidedSub },
    { "fractional-delay", fractionalDelay }, { "edge-boost", edgeBoost }
} };
}
