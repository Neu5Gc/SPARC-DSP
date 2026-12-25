// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Spatialization/BinauralBrirPreparation.h"
#include "Spatialization/TrackedStereoXtc.h"
#include "Xtc/Evaluation/XtcAnalysis.h"
#include "Xtc/Generation/GeneratorRenderer.h"
#include "Measurements/BinauralMimoMetrics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

using namespace sparc::test;
using namespace xtc::spatial;

namespace
{
std::vector<StereoBrir> pairWithEcho (int echo)
{
    std::vector<StereoBrir> pair (2);
    for (int j = 0; j < 2; ++j)
    {
        pair[j].direction = { j == 0 ? "FL" : "FR", j == 0 ? 30.0 : -30.0 };
        for (int e = 0; e < 2; ++e)
        {
            auto& v = pair[j].ears[e];
            const int direct = 80 + j + (j == e ? 0 : 9);
            v.resize (8192);
            v[direct] = j == e ? 0.8f : 0.45f;
            if (echo > 0) v[direct + echo] = -0.12f;
        }
    }
    return pair;
}

void lateTail()
{
    BrirSourcePreparationResult source;
    source.responses = pairWithEcho (500);
    const auto result = prepareBinauralBrirs (source, {});
    check (bool (result), result.error.toStdString());
    for (size_t i = 0; i < source.responses.size(); ++i)
        check (source.responses[i].ears == result.responses[i].ears, "Short echo acquired a new low-band tail");
    check (result.report.contains (juce::String::fromUTF8 ("잔향이 늘어")), "Missing late-energy fallback reason");
}

void nothingToFit()
{
    BrirSourcePreparationResult source;
    source.responses = pairWithEcho (0);
    auto lfe = source.responses.front();
    lfe.direction.id = "LFE";
    lfe.direction.lowFrequencyEffects = true;
    source.responses.insert (source.responses.begin() + 1, lfe);
    BinauralPreparationStatus status;
    const auto result = prepareBinauralBrirs (source, {}, &status);
    check (bool (result), result.error.toStdString());
    using Outcome = acoustic::BinauralMimoOutcome;
    check (status.overall == Outcome::nothingToFit && status.directions == std::vector<Outcome> {
        Outcome::nothingToFit, Outcome::excluded, Outcome::nothingToFit }, "Direction statuses lost");
    check (binauralPreparationSummary (result).contains (juce::String::fromUTF8 ("보정할 잔향이 없")), "Direct-only inputs reported as corrected");
    for (size_t i = 0; i < source.responses.size(); ++i)
        check (source.responses[i].ears == result.responses[i].ears, "Direct-only samples changed");
}

void unequalSupport()
{
    auto pair = pairWithEcho (500);
    for (auto& ear : pair[1].ears) { ear.resize (8194); ear.back() = 0.02f; }
    HeadphoneRoomSettings room;
    room.mode = 1;
    room.useSpeakerGenerator = room.physicalReferencePlayback = true;
    const auto result = prepareHeadphoneRoom (pair, room);
    check (bool (result), result.error.toStdString());
    for (size_t i = 0; i < 2; ++i)
        check (result.responses[i].ears == pair[i].ears, "Playback samples or support changed");
    for (auto& ear : pair[0].ears) ear.resize (8194);
    const auto control = prepareHeadphoneRoom (pair, room);
    check (bool (control) && result.xtc.size() == 4 && result.xtc.size() == control.xtc.size(), "Missing FIR paths");
    check (result.delaySamples == control.delaySamples && result.referenceOriginSamples == 80, "Changed time origin");
    for (size_t i = 0; i < 4; ++i)
        check (result.xtc[i].taps == control.xtc[i].taps, "Unequal paths differ from explicit zero padding");
}

void responseRange()
{
    std::array<std::vector<float>, 4> h;
    for (auto& x : h) x.resize (4096);
    h[0][97] = .8f; h[1][121] = .24f; h[2][110] = .16f; h[3][113] = .64f;
    auto brir = xtc::BrirData::createFromChannels ("range", 48000, h);
    auto d = xtc::adaptive::createDesign (*brir, {}, xtc::adaptive::StaticDesignSource::personalizedMeasuredBrir);
    auto bank = xtc::generation::renderBank ({ xtc::generation::singlePosition (d) });
    check (bool (bank), bank.error.toStdString());
    auto a = xtc::XtcAnalysis::analyse (*brir, *d, &bank.filters.front(), xtc::AnalysisStaticMode::publicStatic,
                                        xtc::AnalysisCanonicalMode::inPhase, xtc::AnalysisSmoothingMode::off);
    check (a.plots.size() >= 2 && a.plots[0].suggestedRangeDb == a.plots[1].suggestedRangeDb, "Response axes differ");
    for (size_t i = 0; i < 2; ++i)
        for (const auto& trace : a.plots[i].series)
            for (size_t k = 0; k < trace.frequenciesHz.size(); ++k)
                if (trace.frequenciesHz[k] >= 20 && trace.frequenciesHz[k] <= 20000)
                    check (a.plots[i].suggestedRangeDb.contains (trace.valuesDb[k]), "Default scale hides " + trace.name.toStdString());

    // No finite point in the focus band. Fall back to both full display axes.
    xtc::AnalysisPlotData original, estimate;
    original.series.resize (1);
    estimate.series.resize (1);
    original.series[0].frequenciesHz = { 0, 20, 1000, 20000 };
    original.series[0].valuesDb = { -180, -30, std::numeric_limits<double>::quiet_NaN(), -9 };
    estimate.series[0].frequenciesHz = { 50, 20000, 24000 };
    estimate.series[0].valuesDb = { -20, 6, 90 };
    xtc::XtcAnalysis::shareResponseRange (original, estimate);
    check (original.suggestedRangeDb == estimate.suggestedRangeDb && original.lockSuggestedRangeDb
           && estimate.lockSuggestedRangeDb, "Shared axis lost");
    checkNear (original.suggestedRangeDb.getStart(), -36, 1e-8, "Lower display edge");
    checkNear (original.suggestedRangeDb.getEnd(), 12, 1e-8, "Upper display edge");
}

void measuredRange()
{
    xtc::AnalysisPlotData original, estimate;
    original.series.resize (1);
    estimate.series.resize (1);
    original.series[0].frequenciesHz = { 20, 100, 800, 18000 };
    original.series[0].valuesDb = { -140, -55, -12, -120 };
    estimate.series[0].frequenciesHz = { 400, 10000, 20000 };
    estimate.series[0].valuesDb = { -180, -4, 10 };
    xtc::XtcAnalysis::shareResponseRange (original, estimate);
    checkNear (original.suggestedRangeDb.getStart(), -104 - 100.0 / 6, 1e-8, "Deep null stretched response range");
    checkNear (estimate.suggestedRangeDb.getEnd(), -4 + 100.0 / 6, 1e-8, "Top octave stretched response range");
    estimate.series[0].valuesDb[0] = -40;
    xtc::XtcAnalysis::shareResponseRange (original, estimate);
    checkNear (estimate.suggestedRangeDb.getStart(), -55 - 51.0 / 6, 1e-8, "Roll-off stretched response range");
    checkNear (original.suggestedRangeDb.getEnd(), -4 + 51.0 / 6, 1e-8, "Lost upper focus boundary");

    // A finite point in only one plot still sets the shared focus band.
    estimate.series[0].valuesDb = { std::numeric_limits<double>::quiet_NaN(), -std::numeric_limits<double>::infinity(), 10 };
    xtc::XtcAnalysis::shareResponseRange (original, estimate);
    checkNear (estimate.suggestedRangeDb.getEnd(), -12 + 43.0 / 6, 1e-8, "Fell back on just one empty plot");
}

void cancelSmoothing()
{
    std::vector<double> hz (32769), db (hz.size());
    for (size_t k = 0; k < hz.size(); ++k) { hz[k] = k * .7; db[k] = std::sin (.01 * k); }
    int polls = 0;
    const auto mode = xtc::FractionalOctaveSmoothingMode::octave3;
    auto cancelled = xtc::applyFractionalOctaveSmoothingToTargetAxis (hz, db, hz, mode, 20., 25000, 25001,
                                                                     [&] { return ++polls == 4; });
    check (cancelled.empty() && polls == 4, "Cancellation ignored inside one wide smoothing window");
    hz.resize (4097); db.resize (4097);
    const auto full = xtc::applyFractionalOctaveSmoothingToTargetAxis (hz, db, hz, mode, 20.);
    const auto partial = xtc::applyFractionalOctaveSmoothingToTargetAxis (hz, db, hz, mode, 20., 8, 4000, [] { return false; });
    for (size_t k = 0; k < hz.size(); ++k)
        check (partial[k] == (k >= 8 && k < 4000 ? full[k] : db[k]), "Changed smoothing or edge support");
}

template<class Test> void await (Test done, const char* failure = "Worker failed to advance")
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
    while (! done())
    {
        check (std::chrono::steady_clock::now() < deadline, failure);
        std::this_thread::yield();
    }
}

enum class Fault { nan, tooLong, empty, missingInput };

template<Fault fault>
void recoverPose()
{
    using Model = TrackedStereoXtcDesign;
    auto model = std::make_shared<Model>();
    model->neutralTransfer.resize (2);
    for (auto& input : model->neutralTransfer)
        for (auto& ear : input.ears) ear.resize (128);
    model->neutralTransfer[0].ears[0][0] = .25f;
    TrackedStereoXtc player;
    juce::String error;
    auto work = [&] (const ListenerPose& pose, const std::function<bool()>&)
    {
        Model::Snapshot result;
        result.transfer = model->neutralTransfer;
        if (pose.position[1] < 0)
        {
            auto& ear = result.transfer[1].ears[1];
            if constexpr (fault == Fault::nan) ear.back() = std::numeric_limits<float>::quiet_NaN();
            if constexpr (fault == Fault::tooLong) ear.resize (129);
            if constexpr (fault == Fault::empty) ear.clear();
            if constexpr (fault == Fault::missingInput) result.transfer.pop_back();
        }
        else result.transfer[0].ears[0][0] = .75f;
        return result;
    };
    check (player.prepareWithWorker (model, 128, error, work), error.toStdString());
    auto render = [&]
    {
        std::array<float, 128> x {}, zero {}, l {}, r {};
        x.fill (1);
        const float* in[] { x.data(), zero.data() };
        float* out[] { l.data(), r.data() };
        for (int i = 0; i < 3; ++i) check (player.process (in, out, 128), "Offline render failed");
        return l.back();
    };
    ListenerPose pose;
    pose.position[1] = -.02;
    check (player.enqueue (pose), "First pose rejected");
    await ([&] { return player.stats().failures || player.stats().prepared; }, "Worker stuck publishing invalid transfer");
    check (player.stats().failures == 1 && !player.stats().prepared, "Invalid transfer published");
    check (player.detail().contains (juce::String::fromUTF8 ("필터")), "No invalid transfer message");
    checkNear (render(), .25, 1e-6, "Lost previous filters");
    pose.position[1] = .03;
    check (player.enqueue (pose), "Next pose rejected");
    await ([&] { return player.stats().prepared == 1; });
    checkNear (render(), .75, 1e-6, "Valid pose after failure was not heard");
    check (!player.detail().contains (juce::String::fromUTF8 ("필터")), "Stale failure after recovery");
}

void slowWorker()
{
    using Model = TrackedStereoXtcDesign;
    auto model = std::make_shared<Model>();
    model->neutralTransfer.resize (2);
    for (auto& response : model->neutralTransfer)
        for (auto& ear : response.ears) ear.resize (128);
    std::atomic<int> started { 0 }, release { 0 };
    std::atomic<bool> stopped { false };
    juce::String error;
    auto player = std::make_unique<TrackedStereoXtc>();
    auto work = [&] (const ListenerPose& pose, const std::function<bool()>& cancel)
    {
        Model::Snapshot result;
        const int call = ++started;
        while (release.load() < call)
        {
            if (cancel()) { stopped = true; return result; }
            std::this_thread::yield();
        }
        result.transfer = model->neutralTransfer;
        result.transfer[0].ears[0][0] = float (pose.position[1]);
        return result;
    };
    check (player->prepareWithWorker (model, 128, error, work), error.toStdString());
    auto send = [&] (double y)
    {
        ListenerPose pose;
        pose.position[1] = y;
        check (player->enqueue (pose), "Valid pending pose dropped");
    };
    auto hear = [&] (int call, double expected, unsigned prepared)
    {
        release = call;
        await ([&] { return player->stats().prepared >= prepared || stopped.load(); });
        check (!stopped, "Newer pose cancelled an in-flight valid update");
        std::array<float, 128> x {}, zero {}, l {}, r {};
        x.fill (1);
        const float* in[] { x.data(), zero.data() };
        float* out[] { l.data(), r.data() };
        for (int i = 0; i < 3; ++i) check (player->process (in, out, 128), "Offline render failed");
        checkNear (l.back(), expected, 1e-6, "Applied pose gain");
    };
    send (.01);
    await ([&] { return started == 1; });
    for (int i = 0; i < 10; ++i) send (.01);
    check (player->stats().requested == 1, "Repeated target superseded the same outstanding pose");
    hear (1, .01, 1);
    send (.02);
    await ([&] { return started == 2; });
    for (int i = 1; i <= 100; ++i) send (.02 + .001 * i);
    hear (2, .02, 2);
    await ([&] { return started == 3; });
    hear (3, .12, 3);
    send (-.04);
    await ([&] { return started == 4; });
    auto replacement = std::make_shared<Model>();
    replacement->neutralTransfer = model->neutralTransfer;
    replacement->neutralTransfer[0].ears[0][0] = .7f;
    auto next = std::make_unique<TrackedStereoXtc>();
    check (next->prepareWithWorker (replacement, 128, error, work), error.toStdString());
    player = std::move (next);
    check (stopped, "Teardown did not cancel the old model");
    stopped = false;
    check (player->stats().prepared == 0, "Old work leaked into the replacement");
    send (-.04);
    await ([&] { return started == 5; });
    hear (5, -.04, 1);
    send (-.0401);
    await ([&] { return started == 6; });
    player.reset();
    check (stopped, "Replacement teardown left work running");

    // The normal worker must reach the designer, which rejects a model without an HRTF.
    TrackedStereoXtc normal;
    check (normal.prepare (model, 128, error), error.toStdString());
    check (normal.enqueue ({}), "Initial request rejected");
    await ([&] { return normal.stats().failures == 1; });
    check (normal.detail().contains ("Invalid tracked stereo listener pose/model"), "Default worker did not invoke designer");
    check (normal.enqueue ({}), "Retry rejected");
    await ([&] { return normal.stats().failures == 2; });
}

const Suite suite { "xtc", {
    { "invalid-nan", recoverPose<Fault::nan> }, { "invalid-length", recoverPose<Fault::tooLong> },
    { "invalid-empty", recoverPose<Fault::empty> }, { "invalid-count", recoverPose<Fault::missingInput> },
    { "measured-range", measuredRange },
    { "slow-worker", slowWorker }, { "late-tail", lateTail }, { "nothing-to-fit", nothingToFit },
    { "range", responseRange }, { "cancel-smoothing", cancelSmoothing }, { "unequal-support", unequalSupport }
} };
}
