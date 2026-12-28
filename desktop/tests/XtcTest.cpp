// SPDX-License-Identifier: AGPL-3.0-only
#include "Brir/BrirData.h"
#include "Persistence/GeneratorSettingsSerializer.h"
#include "Spatialization/HeadphoneRoomSimulation.h"
#include "Xtc/Generation/GeneratorRenderer.h"
#include "Xtc/Processing/FdrpCentreDesign.h"
#include "Xtc/SharedDummyHead/GeometrySharedHrtf.h"
#include "Persistence/SystemPresetSerializer.h"
#include <limits>
#include <numeric>
#include <stdexcept>

void checkPublicXtc()
{
    using namespace xtc;
    namespace gen = xtc::generation;
    auto check = [] (bool ok, const juce::String& message) {
        if (!ok) throw std::runtime_error (message.toStdString());
    };
    {
        using namespace shared_dummy_head;
        auto source = std::make_shared<SofaSource>();
        source->sampleRate = 48000;
        source->irLength = 1;
        source->measurementDistanceMetres = 1.4;
        TrackingSettings geometry;
        geometry.lateralRangeCm = 15;
        geometry.listeningDistanceCm = 40;
        auto& frontal = source->frontalResponsesByElevationAndAzimuthDeg[0];
        for (int angle : {-30, 30}) frontal[angle] = {{1}, {1}};
        check (bool (buildSharedTrackingBank (source, {}, geometry)), "valid tracking bank rejected");
        frontal[30].leftEar[0] = std::numeric_limits<float>::max();
        const auto overflow = buildSharedTrackingBank (source, {}, geometry);
        check (!overflow && overflow.error.isNotEmpty(), "tracking gain overflow accepted");
        for (const auto& cell : overflow.measurements)
            check (!cell, "partial tracking bank after overflow");

        geometry.motionAxis = 1;
        geometry.yawRangeDegrees = 30;
        geometry.speakerSpacingCm = geometry.speakerDistanceCm = 100;
        geometry.templateTiming = 0;
        for (int angle = -175; angle <= 180; angle += 5)
            source->responsesByElevationAndAzimuthDeg[0][angle] = {{1}, {1}};
        for (int path = 0; path < 4; ++path)
        {
            const double coordinate = path < 2 ? 2 : -2;
            check (bool (evaluateGeometrySharedPathSpectrum (*source, geometry, coordinate, path, 1000)),
                   "side-on tracking direction rejected");
        }
        check (!geometrySharedPathAt (geometry, 2.001, 0), "out-of-range tracking coordinate accepted");
    }
    auto legacy = persistence::legacyGeneratorSettings();
    check (legacy.kind == gen::GeneratorKind::fdrpLegacy && !gen::publicStereoSupported (legacy),
           "legacy settings must not inherit a new generator");
    std::array<std::vector<float>, 4> h;
    for (auto& v : h) v.resize (2048);
    // Source-first WAV order. Distinct contralateral gains and delays expose a transpose.
    h[0][64] = h[3][64] = 1.0f;
    h[1][70] = .25f;
    h[2][76] = .125f;
    auto brir = BrirData::createFromChannels ("asymmetric", 48000, h);
    check (brir != nullptr, "invalid test BRIR");
    auto group = [&] (const gen::Settings& settings) {
        adaptive::Settings request;
        request.generator = settings;
        auto design = adaptive::createDesign (*brir, request, adaptive::StaticDesignSource::personalizedMeasuredBrir);
        check (design && design->isValid(), "invalid context");
        return gen::singlePosition (design);
    };
    auto unsupported = gen::Settings{};
    unsupported.weakShaping = true;
    check (!gen::renderBank ({group (unsupported)}), "unsupported options accepted");
    check (!gen::renderBank ({group ({})}, [] { return true; }), "cancel ignored");
    for (int mode = 0; mode < 3; ++mode)
    {
        gen::Settings settings;
        if (mode != 0) settings.kind = gen::GeneratorKind::race;
        if (mode == 2)
        {
            settings.raceModel = gen::RaceModel::manual;
            settings.raceAttenuationDb = { 20 * std::log10 (.125), 20 * std::log10 (.25) };
            settings.raceDelayUs = { 250, 125 };
        }
        gen::Settings roundtrip;
        check (persistence::deserialiseGeneratorSettings (persistence::serialiseGeneratorSettings (settings), roundtrip)
               && roundtrip == settings, "settings changed");
        auto g = group (settings);
        auto bank = gen::renderBank ({g, g, g, g, g});
        check (bank && bank.filters.size() == 5, "tracking bank: " + bank.error);
        const auto& first = bank.filters.front();
        for (const auto& f : bank.filters)
            check (f.isValid() && isFdrpCentrePlaybackSupported (f) && f.generatorSettings == settings
                   && f.designDelaySamples == first.designDelaySamples && f.matrixLatencySamples == first.matrixLatencySamples
                   && f.filterLength == 4096, "invalid tracking cell");
        const auto& c = first.impulseResponses;
        // At DC both diagonal transfers should dominate their off-diagonal residuals.
        auto dc = [&] (int i) { return std::accumulate (c[i].begin(), c[i].end(), 0.0); };
        check (std::abs (dc(0) + .125 * dc(2)) > .5 && std::abs (dc(3) + .25 * dc(1)) > .5
               && std::abs (dc(1) + .125 * dc(3)) < .03 && std::abs (dc(2) + .25 * dc(0)) < .03,
               "wrong stereo cancellation, mode " + juce::String (mode));
        // Test delay as well as polarity. With unit direct paths, these are
        // the exact cross terms of H*C after removing the common BRIR prefix.
        double crossPower = 0, directPower = 0;
        for (size_t i = 0; i < c[0].size() + 12; ++i)
        {
            auto at = [&] (int k, size_t n) { return n < c[k].size() ? double (c[k][n]) : 0.0; };
            crossPower += std::pow (at(1, i) + .125 * at(3, i - 12), 2)
                        + std::pow (at(2, i) + .25 * at(0, i - 6), 2);
            directPower += std::pow (at(0, i) + .125 * at(2, i - 12), 2)
                         + std::pow (at(3, i) + .25 * at(1, i - 6), 2);
        }
        check (crossPower < .001 * directPower, "residual exceeds -30 dB in mode " + juce::String (mode));
        juce::TemporaryFile file (".wav");
        juce::String error;
        check (first.saveToWavFile (file.getFile(), error), error);
        juce::TemporaryFile project (".sparcproj");
        persistence::SystemPresetSnapshot saved, loaded;
        saved.name = "XTC";
        saved.xtc.enabled = true;
        saved.xtc.mode = "personal-static";
        saved.xtc.artifacts.push_back ({"static", 0, first});
        using Serializer = persistence::SystemPresetSerializer;
        check (Serializer::save (project.getFile(), saved, error), error);
        check (Serializer::load (project.getFile(), project.getFile().getParentDirectory(), loaded, error,
                                 Serializer::AssetLifetime::staged), error);
        check (loaded.xtc.artifacts.size() == 1
               && loaded.xtc.artifacts.front().filters.impulseResponses == c
               && loaded.xtc.artifacts.front().filters.generatorSettings == settings
               && isFdrpCentrePlaybackSupported (loaded.xtc.artifacts.front().filters), "project FIR changed");
        auto stale = first;
        stale.effectiveGenerator = gen::GeneratorKind::fdrpLegacy;
        check (!isFdrpCentrePlaybackSupported (stale) && !stale.saveToWavFile (file.getFile(), error),
               "mismatched generator accepted");
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const auto data = BrirData::loadFromFile (file.getFile(), formats);
        check (bool (data), data.error);
        constexpr int order[] = {0, 2, 1, 3};
        for (int i = 0; i < 4; ++i)
            check (data.data->getChannel (static_cast<ResponseChannel> (i)) == c[order[i]], "WAV path order");
    }
    spatial::HeadphoneRoomSettings room;
    room.mode = 1;
    room.useSpeakerGenerator = room.physicalReferencePlayback = true;
    spatial::StereoBrir left, right;
    left.direction = {"FL", 30};
    right.direction = {"FR", -30};
    left.ears = {h[0], h[1]};
    right.ears = {h[2], h[3]};
    const auto result = spatial::prepareHeadphoneRoom ({left, right}, room);
    check (bool(result) && !result.xtc.empty(), "virtual room: " + result.error);
    room.generator = legacy;
    check (!spatial::prepareHeadphoneRoom ({left, right}, room), "legacy room silently replaced");
}
