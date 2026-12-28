#include "HeadTracking/YawCellSelector.h"
#include "HeadTracking/RelativeOrientation.h"
#include "Math/ComplexMatrix2x2.h"
#include "Measurements/BrirVoicing.h"
#include "Measurements/DenseGaussianSmoothing.h"
#include "Measurements/Clarity.h"
#include "Measurements/EtcEnvelope.h"
#include "Measurements/ImpulseTailConditioning.h"
#include "Measurements/RoomCorrectionDirectSound.h"
#include "Measurements/RoomCorrectionLogSmoothing.h"
#include "Spatialization/BrirPeakCorrespondence.h"
#include <cmath>
#include <iostream>
#include <limits>

int main()
{
    int errors = 0;
    auto check = [&](bool ok, const char* message) {
        if (!ok) { std::cerr << message << '\n'; ++errors; }
    };
    const auto m = xtc::ComplexMatrix2x2::identity() * 2.0;
    check(std::abs((m * m.inverse()).m00 - 1.0) < 1e-12, "matrix inverse");

    xtc::head_tracking::YawCellSelector yaw;
    using xtc::head_tracking::YawCellStatus;
    check(yaw.update(0, 1, 1).hasCell, "initial yaw");
    check(yaw.update(375, 2, 2).status == YawCellStatus::pending, "new yaw pending");
    check(yaw.update(375, 3, 2).centreDegrees == 0, "duplicate pose cannot advance dwell");
    const auto selected = yaw.update(375, 4, 3);
    check(selected.changed && selected.centreDegrees == 15, "yaw wrap and confirmation");
    xtc::head_tracking::YawCellSelectorConfig tooMany;
    tooMany.stepDegrees = 1.e-10;
    check(xtc::head_tracking::YawCellSelector(tooMany).update(0, 0).status
              == YawCellStatus::invalidConfiguration, "yaw index overflow");

    using namespace xtc::head_tracking;
    const double below = std::nextafter(180., 0.);
    const double above = std::nextafter(180., 360.);
    const double largest = std::numeric_limits<double>::max();
    const auto relative = YawCellSelector::recenterToZero;
    check(relative(below, 0) == below && relative(above, 0) == -below &&
          relative(-below, 0) == -below && relative(-above, 0) == below &&
          relative(180, 0) == -180 && relative(-180, 0) == -180, "yaw seam");
    check(std::abs(relative(largest, -largest)) <= 180 &&
          YawCellSelector::unwrapAround(5, 360) == 365, "relative and absolute yaw");
    const double invalidYaw = std::numeric_limits<double>::quiet_NaN();
    check(yaw.update(invalidYaw, 5, 4).status == YawCellStatus::invalidInput &&
          yaw.update(0, 5, 4).status == YawCellStatus::pending &&
          yaw.update(90, 6, 5).status == YawCellStatus::outOfCoverage &&
          yaw.update(invalidYaw, -1, 5).status == YawCellStatus::held &&
          yaw.update(0, 7, 6).status == YawCellStatus::pending, "yaw retry and cancellation");
    const auto turn = [](double degrees) {
        const double a = degrees * std::numbers::pi / 360;
        return Orientation {std::cos(a), 0, 0, std::sin(a)};
    };
    const Orientation tilted {1, .5, -.25, .15};
    const auto left = relativeOrientation(tilted, tilted * turn(15));
    const auto right = relativeOrientation(tilted, tilted * turn(15), -1);
    YawCellSelector recentered;
    check(left && right && std::abs(left->yawDegrees - 15) < 1e-10
          && std::abs(left->rotation.z + right->rotation.z) < 1e-12
          && right->select(recentered, 1, 1).centreDegrees == -15, "tilted relative heading");
    const auto wrap = relativeOrientation(turn(179), turn(-179));
    check(wrap && std::abs(wrap->yawDegrees - 2) < 1e-10, "heading crosses 180");
    check(!relativeOrientation({}, {0,0,0,0}) && !relativeOrientation({}, {1,0,1,0})
          && !relativeOrientation({}, {}, 0), "invalid or vertical pose");

    std::vector<double> f, db;
    for (int i = 1; i <= 500; ++i) { f.push_back(i); db.push_back(std::sin(i * 0.2)); }
    const auto bandwidth = [](double) { return 6.; };
    using xtc::measurements::smoothDenseGaussianSpectrum;
    check(smoothDenseGaussianSpectrum(f, db, 20., [](double){return -1.;}).empty(),
          "negative octave divisor rejected");
    check(smoothDenseGaussianSpectrum({20.,10.}, {0.,1.}, 20., bandwidth).empty(),
          "unordered axis rejected");
    const auto fast = smoothDenseGaussianSpectrum(f, db, 20., bandwidth);
    const auto ref = smoothDenseGaussianSpectrum(f, db, 20., bandwidth, {}, true);
    check(fast.size() == f.size() && ref.size() == f.size(), "smoothing lengths");
    for (size_t i = 0; i < std::min(fast.size(), ref.size()); ++i)
        check(std::abs(fast[i] - ref[i]) < 1e-8, "smoothing vs direct reference");

    constexpr int onset = 1500;
    std::vector<float> ir(8192);
    ir[onset] = 1.f;
    ir[onset + 2200] = .3f;
    using namespace xtc::measurements;
    const auto direct = analyseRoomCorrectionDirectSound(ir, onset);
    check(direct.valid && !direct.magnitudeDb.empty()
          && std::all_of(direct.magnitudeDb.begin(), direct.magnitudeDb.end(),
                         [](double v) { return std::abs(v) < 1.e-8; }), "isolated unit impulse");
    check(!analyseRoomCorrectionDirectSound(ir, onset, 44100).valid, "reject wrong rate");
    const std::vector<float> balanced {100, .5f, 0, .5f, 0};
    check(clarityDb(balanced, 1, 2) == 0. && !clarityDb(balanced, 1, 4)
          && !clarityDb(balanced, 1, 3) && !clarityDb(balanced, 6, 1), "clarity boundaries");
    const auto shortIr = attenuateIsolatedRinging({ir, ir});
    check(shortIr && !shortIr.applied && shortIr.channels[0] == ir, "short tail retained");
    const auto mode = xtc::FractionalOctaveSmoothingMode::octave6;
    const std::vector<double> flat(f.size(), -3.0);
    for (const auto& smooth : {smoothRoomCorrectionSpectrum(f, flat, mode, 20, false),
                              smoothRoomCorrectionLogSpectrum(f, flat, mode, 20, false)})
        check(smooth.size() == f.size() && std::all_of(smooth.begin(), smooth.end(),
              [](double x) { return std::abs(x + 3.) < 1.e-8; }), "flat spectrum");
    check(smoothRoomCorrectionSpectrum(f, flat, static_cast<xtc::FractionalOctaveSmoothingMode>(99),
                                      20., false).empty(), "invalid smoothing mode");

    namespace peak = xtc::spatial::correspondence;
    const auto features = peak::extractFeatures(ir, onset);
    check(features.error.empty() && features.reference == 1. && !features.peaks.empty(), "direct impulse");
    check(!peak::extractFeatures(ir, -1).error.empty(), "bad onset");

    acoustic::BrirVoicingInput input{"pair", {ir, ir}, {onset, onset}};
    const auto original = acoustic::voiceBrirSet({input}, {});
    check(original && original.responses.at(0).ears == input.ears, "BRIR bypass");
    acoustic::BrirVoicingSettings voice;
    voice.mode = 1;
    const auto tight = acoustic::voiceBrirSet({input}, voice);
    check(tight && tight.responses.at(0).ears[0] == tight.responses.at(0).ears[1], "linked bass");
    voice.mode = 2;
    const auto room = acoustic::voiceBrirSet({input}, voice);
    check(room && room.responses.at(0).ears[0] == room.responses.at(0).ears[1]
          && room.responses.at(0).ears != tight.responses.at(0).ears, "measured late bass");
    voice.mode = 3;
    check(!acoustic::voiceBrirSet({input}, voice), "donor required");
    auto donor = input;
    donor.ears[0].resize(16384);
    donor.ears[1].resize(16384);
    donor.ears[0][12000] = .6f;
    donor.ears[1][12000] = -.3f;
    auto dry = input;
    dry.ears[0][onset + 2200] = dry.ears[1][onset + 2200] = 0;
    dry.directSamples[1] += 4;
    dry.ears[1][onset] = 0;
    dry.ears[1][onset + 4] = 1;
    const auto wet = acoustic::voiceBrirSetWithDonor({dry}, voice, donor);
    check(wet && wet.responses.at(0).ears[0].size() > 16384 && wet.qa.at(0).bassItdSamples == 4,
          "long donor support and target arrival difference");
    if (wet) {
        const auto& pair = wet.responses.at(0).ears;
        const auto peak = [](const auto& v) {
            return std::max_element(v.begin() + 12000, v.end(),
                [](float a, float b){ return std::abs(a) < std::abs(b); }) - v.begin();
        };
        const auto p = peak(pair[0]);
        check(peak(pair[1]) == p + 4 && std::abs(pair[0][p]) > 1.e-6
            && std::abs(pair[1][p + 4] / pair[0][p] + .5f) < .001, "shared scale, polarity and alignment");
    }
    donor.excluded = true;
    check(!acoustic::voiceBrirSetWithDonor({dry}, voice, donor), "excluded donor");
    donor.excluded = false;
    check(acoustic::voiceBrirSetWithDonor({dry}, voice, donor, []{return true;}).cancelled, "donor cancellation");
    int polls = 0;
    const auto stopped = acoustic::voiceBrirSet({input}, {}, [&]{ return ++polls == 1; });
    check(stopped.cancelled && polls == 1 && stopped.responses.empty() && stopped.qa.empty(),
          "one-shot BRIR cancellation");
    voice.mode = 4;
    check(!acoustic::voiceBrirSet({input}, voice), "unsupported profile rejected");

    const auto measured = acoustic::measureEtcTarget({ir, ir}, 48000, onset);
    check(measured && !measured.target.empty(), "ETC measurement");
    acoustic::EtcSettings settings;
    settings.enabled = true;
    const auto matched = acoustic::matchEtcEnvelope({ir, ir}, 48000, onset, settings);
    check(matched && matched.channels.size() == 2 && matched.channels[0].size() == ir.size()
          && matched.channels[0] == matched.channels[1] && matched.protectedSamples == onset + 385
          && std::equal(ir.begin(), ir.begin() + matched.protectedSamples, matched.channels[0].begin()),
          "linked ETC and direct-sound protection");
    check(acoustic::matchEtcEnvelope({ir}, 48000, onset, settings, [] { return true; }).cancelled,
          "ETC cancellation");
    auto reference = ir;
    reference[onset + 2200] = 0;
    const auto refTarget = acoustic::measureEtcTarget({reference}, 48000, onset);
    if (!refTarget) return 1;
    settings.targetMinimumHz = 125;
    settings.targetMaximumHz = 20000;
    settings.target = refTarget.target;
    int checkpoints = 0;
    const auto decay = acoustic::matchEtcEnvelope({ir, ir}, 48000, onset, settings,
                                                 [&]{ ++checkpoints; return false; });
    int progress = 0;
    const auto cancelled = acoustic::matchEtcEnvelope({ir, ir}, 48000, onset, settings,
                                                     [&]{ return ++progress == checkpoints; });
    check(checkpoints > 1 && cancelled.cancelled && !cancelled.applied &&
          cancelled.channels.empty() && cancelled.traces.empty(), "cancel final ETC analysis");
    check(decay && decay.applied && decay.lateEnergyChangeDb < -.1
          && decay.channels[0] == decay.channels[1]
          && std::equal(ir.begin(), ir.begin()+onset+385, decay.channels[0].begin()),
          "measured attenuation protects direct sound");
    settings.target = {{500, 1000, -20}, {500, 0, -20}, {2000, 0, -60}, {2000, 1000, -60}};
    const auto custom = acoustic::matchEtcEnvelope({ir}, 48000, onset, settings);
    check(custom && custom.traces.at(4).frequencyHz == 1000
        && std::abs(custom.traces.at(4).targetDb.at(0) + 40) < 1e-8, "log-frequency interpolation");
    settings.target.push_back(settings.target.front());
    check(!acoustic::matchEtcEnvelope({ir}, 48000, onset, settings), "duplicate knot");
    settings.target = {{500, 1, -10}, {500, 10, -30}};
    check(!acoustic::matchEtcEnvelope({ir}, 48000, onset, settings), "missing zero time");
    settings.target = {{500, 0, 0}, {500, 100, 2}};
    check(!acoustic::matchEtcEnvelope({ir}, 48000, onset, settings), "positive target");
    return errors ? 1 : 0;
}
