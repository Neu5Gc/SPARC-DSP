// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Measurements/RoomCorrectionStages.h"
#include "Ui/Mimo/MimoDesigner.h"
#include <chrono>
#include <thread>

namespace xtc
{
struct MimoReviewTestAccess
{
    static void show (MimoDesigner& d, const juce::var& review)
    {
        d.generatedRevision = d.revision;
        d.generationKey = mimo::designKey (d.recipe);
        d.reviewResult (review);
    }
    static bool enabled (MimoDesigner& d) { return d.apply.isEnabled(); }
    static juce::String status (MimoDesigner& d) { return d.status.getText(); }
    static juce::String report (MimoDesigner& d) { return d.report.getText(); }
};
}

namespace
{
using namespace sparc::test;
using namespace xtc;
using namespace xtc::measurements;
using Access = MimoReviewTestAccess;

struct PhysicalFixture
{
    RoutingState routing;
    RoomCorrectionStageResult stage;
    PhysicalFixture()
    {
        routing.outputChannels.resize (1);
        auto& out = routing.outputChannels.front();
        out.role = OutputRole::speaker;
        out.speakerPosition = "FL";
        out.source = OutputSourceSelect::programBusLeft;
        stage.valid = true;
        auto& output = stage.outputs.emplace_back();
        output.outputIndex = 0;
        output.composed.valid = true;
        output.composed.sampleRate = 48000;
        output.composed.impulseResponse = { 1.f };
        auto& m = output.measurement;
        m.key = { { MeasurementTargetDomain::hardwareOutput, 0 }, MeasurementReceiverRole::omnidirectionalMicrophone };
        m.stableLabel = out.speakerPosition;
        m.outputRole = out.role;
        m.routingOutputIndex = m.playbackOutputChannel = m.physicalMicChannel = 0;
        m.sampleRate = 48000;
        m.measurementPositionId = "train";
        m.capturedTopologyIdentifier = "test";
        m.capturedOutputChannelCount = 1;
        m.capturedOutputRoles = { out.role };
        m.validatedDirectPeakSample = 128;
        m.impulseSamples.resize (2048);
        m.impulseSamples[128] = 1;
        auto& t = m.acousticTiming;
        t.status = AcousticTimingStatus::valid;
        t.referenceOutputIndex = 0;
        t.snrDb = 60;
        t.confidence = 1;
        t.clockDriftAvailable = true;
    }

    mimo::Capture capture (const juce::File& directory) const
    {
        const auto& m = stage.outputs.front().measurement;
        RoomCorrectionWorkspace::Snapshot snapshot;
        juce::String error;
        check (snapshot.measurements.replaceTarget (m.key.target, { m }, error), error.toStdString());
        return mimo::capturePhysical (snapshot, routing, directory, {}, "test");
    }
};

void commonTiming()
{
    ScopedFolder dir;
    PhysicalFixture fixture;
    auto& t = fixture.stage.outputs.front().measurement.acousticTiming;
    for (double samples : { -479999.123456789, -13.25, 0., 0.0000123, 479999.987654321 })
    {
        // The workspace serializer uses the default JUCE JSON precision.
        const juce::var pair (juce::Array<juce::var> { samples, samples / 48. });
        const auto saved = juce::JSON::parse (juce::JSON::toString (pair, true));
        t.relativeDelaySamples = saved[0];
        t.relativeDelayMs = saved[1];
        check (hasConsistentRelativeDelay (t, 48000), "Project round trip changed timing");
    }
    t.relativeDelaySamples = -13.25;
    t.relativeDelayMs = t.relativeDelaySamples / 48.;
    const auto ok = fixture.capture (dir.path.getChildFile ("good"));
    check (ok && (bool) ok.measurement["positions"][0]["timing_eligible"], "Valid signed fractional delay rejected");
    const auto exact = predictRoomCorrectionMeasurement (fixture.stage, fixture.routing);
    check (exact.valid && ! exact.channels.empty(), "Valid fractional prediction rejected");
    t.relativeDelayMs = (t.relativeDelaySamples + .5) / 48.;
    const auto rounded = fixture.capture (dir.path.getChildFile ("rounded"));
    check (rounded && (bool) rounded.measurement["positions"][0]["timing_eligible"], "MIMO rejected half-sample rounding");
    const auto boundary = predictRoomCorrectionMeasurement (fixture.stage, fixture.routing);
    check (boundary.valid && ! boundary.channels.empty() && boundary.timeOriginSamples == exact.timeOriginSamples
           && boundary.channels.front().impulse == exact.channels.front().impulse, "Prediction ignored canonical sample timing");
    t.relativeDelayMs = (t.relativeDelaySamples - .501) / 48.;
    const auto bad = fixture.capture (dir.path.getChildFile ("bad"));
    check (! bad && bad.error.contains ("relative delay"), "MIMO used contradictory delay units");
    const auto prediction = predictRoomCorrectionMeasurement (fixture.stage, fixture.routing);
    check (! prediction.valid && prediction.error.contains ("relative delay"), "Room prediction used contradictory delay units");
}

void bufferGate()
{
    ScopedFolder dir;
    const auto capture = PhysicalFixture().capture (dir.path.getChildFile ("measurement"));
    check ((bool) capture, capture.error.toStdString());
    auto recipe = mimo::emptyRecipe (false);
    recipe.getDynamicObject()->setProperty ("measurement", capture.measurement);
    recipe.getDynamicObject()->setProperty ("reference_confirmed", true);
    auto* settings = recipe["measurement"]["settings"].getDynamicObject();
    settings->setProperty ("backend", "fir");
    settings->setProperty ("direct_enabled", false);
    settings->setProperty ("iterations", 1);
    settings->setProperty ("fir_basis_count", 8);
    settings->setProperty ("new_runtime_latency_ms", 128. / 48);
    mimo::DesignJob job;
    job.start (recipe, {}, dir.path.getChildFile ("jobs"));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds (120);
    while (job.status().running && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    const auto status = job.status();
    check (status.complete, status.detail.toStdString());
    const auto gate = status.review["gates"]["processing_buffer_budget"];
    check ((int) status.review["processing_latency_samples"] == 256 && gate.isBool() && ! (bool) gate,
           "Native FIR evaluation missed the 128-sample processing budget");
}

void applyBudget()
{
    const auto runtime = juce::File::getCurrentWorkingDirectory().getChildFile ("tools/lowband_mimo_generator");
    for (int samples : { 128, 255, 256 })
    {
        auto recipe = mimo::emptyRecipe (false);
        recipe["measurement"]["settings"].getDynamicObject()->setProperty ("new_runtime_latency_ms", samples / 48.);
        MimoDesigner d (recipe, {}, {}, {}, runtime);
        // An older saved review can be offline-qualified without a buffer gate.
        auto review = juce::JSON::parse (R"({"eligible":true,"curves":[],"reserved_delay_ms":15,"processing_latency_samples":256})");
        review.getDynamicObject()->setProperty ("settings", d.recipeSnapshot()["measurement"]["settings"]);
        Access::show (d, review);
        const bool fits = samples >= 256;
        check (d.canApply() == fits && Access::enabled (d) == fits, "Apply disagrees with the physical FIR budget");
        if (! fits)
        {
            check (Access::status (d).contains (juce::String::fromUTF8 ("처리 버퍼 한도 초과"))
                   && Access::report (d).contains (juce::String::fromUTF8 ("필터 적용 보류"))
                   && Access::report (d).contains (juce::String (samples)), "Buffer refusal needs a reason and the limit");
        }
        review.getDynamicObject()->setProperty ("processing_latency_samples", 0);
        Access::show (d, review);
        check (d.canApply() && Access::enabled (d), "A direct path does not require partition latency");
        review.getDynamicObject()->setProperty ("gates", juce::JSON::parse (R"({"processing_buffer_budget":false})"));
        Access::show (d, review);
        check (! d.canApply() && ! Access::enabled (d), "A failed installation check cannot be overridden by offline approval");
    }
}

const Suite suite { "mimoui", {
    { "common-timing", commonTiming }, { "processing-budget", bufferGate }, { "apply-budget", applyBudget }
} };
}
