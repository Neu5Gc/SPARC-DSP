// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Mimo/MimoAuthoring.h"
#include "Persistence/LowbandMimoSerializer.h"
#include <chrono>
#include <complex>
#include <thread>

namespace
{
using namespace sparc::test;
using namespace xtc;
using namespace xtc::measurements;
using juce::var;
using juce::File;

void put (var object, const char* key, var value)
{
    object.getDynamicObject()->setProperty (key, value);
}

var physical (const File& folder, const std::vector<double>& delays, int peakOffset = 0,
              bool goodClock = true, bool echo = false)
{
    RoomCorrectionWorkspace::Snapshot snapshot;
    RoutingState route;
    route.outputChannels.resize (delays.size());
    for (size_t i = 0; i < delays.size(); ++i)
    {
        auto& out = route.outputChannels[i];
        out.speakerPosition = i == 0 ? "FL" : "FR";
        MeasurementPath m;
        m.key = { { MeasurementTargetDomain::hardwareOutput, (int) i }, MeasurementReceiverRole::omnidirectionalMicrophone };
        m.stableLabel = out.speakerPosition;
        m.routingOutputIndex = m.playbackOutputChannel = (int) i;
        m.sampleRate = 48000;
        m.physicalMicChannel = 0;
        m.measurementPositionId = echo ? "holdout" : "train";
        m.capturedTopologyIdentifier = "test";
        m.capturedOutputChannelCount = (int) delays.size();
        m.capturedOutputRoles.assign (delays.size(), OutputRole::speaker);
        m.validatedDirectPeakSample = 128 + (int) i * peakOffset;
        m.impulseSamples.resize (echo ? 70000 : 2048);
        m.impulseSamples[(size_t) m.validatedDirectPeakSample] = 1;
        if (echo) m.impulseSamples[128 + 65536] = .5f;
        auto& t = m.acousticTiming;
        t.status = AcousticTimingStatus::valid;
        t.referenceOutputIndex = 0;
        t.relativeDelaySamples = delays[i];
        t.relativeDelayMs = delays[i] / 48;
        t.snrDb = 60;
        t.confidence = 1;
        t.clockDriftAvailable = goodClock;
        juce::String error;
        check (snapshot.measurements.replaceTarget (m.key.target, { m }, error), error.toStdString());
    }
    auto captured = mimo::capturePhysical (snapshot, route, folder, {}, "test");
    check ((bool) captured, captured.error.toStdString());
    return captured.measurement;
}

std::complex<double> response (const var& cell, double hz)
{
    juce::FileInputStream input (File (cell["path"].toString()));
    check (input.openedOk() && input.setPosition (44), "Missing measurement WAV");
    std::complex<double> h {};
    for (int n = 0; !input.isExhausted(); ++n)
        h += (double) input.readFloat() * std::polar (1., -juce::MathConstants<double>::twoPi * hz * n / 48000.);
    return h;
}

void registeredTiming()
{
    ScopedFolder folder;
    for (double delay : { 24., -13.25, 40.125 })
    {
        const auto m = physical (folder.path.getChildFile (juce::Uuid().toString()), { 0., delay });
        check ((bool) m["positions"][0]["timing_eligible"], "Valid common reference lost after independent cropping");
        auto a = m["measurements"][0], b = m["measurements"][1];
        checkNear ((double) b["arrival_sample"] - (double) a["arrival_sample"], delay, 1.e-8, "Recorded arrival difference");
        for (double hz : { 120., 17500. })
            checkNear (std::abs (response (b, hz) / response (a, hz)
                - std::polar (1., -juce::MathConstants<double>::twoPi * hz * delay / 48000.)), 0, .0002, "Aligned WAV phase and level");
    }
    const auto original = physical (folder.path.getChildFile ("aligned"), { 0., 24. }, 24);
    checkNear ((double) original["measurements"][0]["arrival_sample"], 192, 0, "Equal origins need no extra guard");
    const auto bad = physical (folder.path.getChildFile ("untrusted"), { 0., 24. }, 0, false);
    check (! (bool) bad["positions"][0]["timing_eligible"], "Missing clock promoted");
}

void alignedAliases()
{
    ScopedFolder dir;
    spatial::SpatialConfiguration config;
    config.brirPreparation.alignDirectSound = false;
    config.brirPreparation.bassEnabled = false;
    for (int i = 0; i < 2; ++i)
    {
        juce::MemoryOutputStream wav;
        const int bytes = 12288 * 8;
        wav.write ("RIFF", 4); wav.writeInt (36 + bytes); wav.write ("WAVEfmt ", 8);
        wav.writeInt (16); wav.writeShort (3); wav.writeShort (2); wav.writeInt (48000);
        wav.writeInt (48000 * 8); wav.writeShort (8); wav.writeShort (32); wav.write ("data", 4); wav.writeInt (bytes);
        constexpr float burst[] { .04f,.12f,.5f,1,.45f,-.08f,-.34f,-.3f,-.16f,-.09f,.02f,.06f };
        for (int n = 0; n < 12288; ++n)
        {
            const int k = n - 1197 - i * 24;
            const auto x = k >= 0 && k < 12 ? burst[k] : 0.f;
            wav.writeFloat (x); wav.writeFloat (x);
        }
        const auto file = dir.path.getChildFile (i ? "right.wav" : "left.wav");
        check (file.replaceWithData (wav.getData(), wav.getDataSize()), "Source fixture");
        spatial::BrirAssignment assignment;
        assignment.channelId = i ? "FR" : "FL";
        assignment.stereoFile = file.getFullPathName();
        assignment.omniFile = dir.path.getChildFile ("left.wav").getFullPathName();
        config.virtualBrirs.push_back (assignment);
    }
    const auto shifted = mimo::captureSource (config, dir.path.getChildFile ("shifted"));
    check ((bool) shifted, shifted.error.toStdString());
    check (! shifted.measurement["speakers"][1].hasProperty ("shared_response_of"), "Distinct aligned WAVs labelled identical");
    config.virtualBrirs[1].stereoFile = config.virtualBrirs[0].stereoFile;
    const auto equal = mimo::captureSource (config, dir.path.getChildFile ("equal"));
    check ((bool) equal && equal.measurement["speakers"][1]["shared_response_of"].toString() == "FL", "Equal aligned WAV alias lost");
}

var generate (const File& root, bool iir, bool adaptive = false)
{
    auto recipe = mimo::emptyRecipe (false);
    auto m = physical (root.getChildFile ("train"), { 0. });
    if (! iir)
    {
        auto other = physical (root.getChildFile ("long"), { 0. }, 0, true, true);
        put (other["positions"][0], "split", "holdout");
        m = mimo::mergeCaptures (m, other);
    }
    auto s = m["settings"];
    put (s, "backend", iir ? "iir" : "fir");
    put (s, "direct_enabled", false);
    put (s, "iterations", 1);
    put (s, "fir_basis_count", 8);
    put (s, "iir_sections", 4);
    put (s, "iir_pole_strategy", adaptive ? "adaptive" : "logarithmic");
    put (s, "iir_max_decay_ms", 80);
    if (!iir) { put (s, "reference_delay_ms", 400./48); put (s, "new_runtime_latency_ms", 320./48); }
    put (recipe, "measurement", m);
    put (recipe, "reference_confirmed", true);
    mimo::DesignJob job;
    job.start (recipe, {}, root.getChildFile ("jobs"));
    while (job.status().running) std::this_thread::sleep_for (std::chrono::milliseconds (5));
    const auto status = job.status();
    check (status.complete, status.detail.toStdString());
    return status.review;
}

void holdout()
{
    ScopedFolder dir;
    auto review = generate (dir.path, false);
    const auto curve = review["curves"][1];
    const auto hz = (double) curve["frequency"][0];
    checkNear ((double) curve["magnitude"][0][0], 20*std::log10 (1.5), .0001, "Holdout echo absent in raw plot");
    std::shared_ptr<const LowbandMimoArtifact> filter;
    juce::String error;
    check (loadLowbandMimoArtifact (File (review["artifact"].toString()), filter, error), "Candidate missing");
    checkNear ((double) curve["magnitude"][1][0], 20*std::log10 (1.5 * std::abs (lowbandMimoResponse (*filter, 0, 0, hz))),
               .0001, "Corrected holdout plot");
}

void latency()
{
    ScopedFolder dir;
    const auto review = generate (dir.path, false);
    checkNear ((double) review["added_delay_ms"] * 48., 656, .00001, "Actual FIR added samples");
    checkNear ((double) review["reserved_delay_ms"] * 48., 720, .00001, "Reserved FIR samples");
}

void decay()
{
    ScopedFolder dir;
    for (bool adaptive : { false, true })
    {
        auto r = generate (dir.path.getChildFile (adaptive ? "adaptive" : "log"), true, adaptive);
        check (r["iir_decay_limit_active"].isBool() && (bool) r["iir_decay_limit_active"] == adaptive,
               "Missing or wrong decay control applicability");
        checkNear ((double) r["added_delay_ms"], 0, 0, "IIR latency");
    }
}

const Suite suite { "mimo", {
    { "registered-timing", registeredTiming }, { "aligned-aliases", alignedAliases },
    { "holdout", holdout }, { "latency", latency }, { "decay", decay }
} };
}
