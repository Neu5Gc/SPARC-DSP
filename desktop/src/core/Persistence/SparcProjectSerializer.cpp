#include "SparcProjectSerializer.h"
#include "BoundedJson.h"
#include "ProjectFilePublication.h"

#include "Measurements/MeasurementResultSet.h"
#include "Measurements/RoomCorrectionStages.h"

#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>

namespace xtc::persistence
{
namespace
{
using namespace measurements;
constexpr int maximumEntries = detail::maximumProjectArchiveEntries;
constexpr juce::int64 maximumEntryBytes =
    detail::maximumProjectArchiveEntryBytes;
constexpr juce::int64 maximumTotalBytes =
    detail::maximumProjectArchiveTotalBytes;
constexpr int maximumPaths = 128;
constexpr int maximumSamples = 8 * 1024 * 1024;
constexpr int maximumCalibrationPoints = 65536;
constexpr double maximumExactJsonInteger = 9007199254740991.0;

bool finite (double value) { return std::isfinite (value); }
bool safeName (const juce::String &name)
{
    if (name.isEmpty () || name.length () > 160 || name != name.trim () ||
        name.startsWithChar ('/') || name.endsWithChar ('/') || name.containsChar ('\\') ||
        name.containsChar (':') || juce::File::isAbsolutePath (name))
        return false;

    juce::StringArray segments;
    segments.addTokens (name, "/", {});
    if (segments.isEmpty () || name.contains ("//"))
        return false;
    return std::all_of (segments.begin (), segments.end (), [] (const auto &segment)
    {
        return segment.isNotEmpty () && segment != "." && segment != "..";
    });
}
juce::String archiveId (int index) { return "p" + juce::String (index); }

bool isSha256Text (const juce::String &text)
{
    if (text.length () != 64)
        return false;
    return std::all_of (text.begin (), text.end (), [] (juce::juce_wchar character)
    {
        return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
    });
}

juce::var object () { return juce::var (new juce::DynamicObject ()); }
juce::DynamicObject *asObject (const juce::var &value) { return value.getDynamicObject (); }
bool requiredObject (const juce::var &value, juce::DynamicObject *&result)
{
    return (result = asObject (value)) != nullptr;
}
bool requiredString (juce::DynamicObject &o, const char *name, juce::String &value)
{
    if (!o.hasProperty (name) || !o.getProperty (name).isString ())
        return false;
    value = o.getProperty (name).toString ();
    return value.isNotEmpty ();
}
bool requiredText (juce::DynamicObject &o, const char *name, juce::String &value)
{
    if (!o.hasProperty (name) || !o.getProperty (name).isString ())
        return false;
    value = o.getProperty (name).toString ();
    return true;
}
bool requiredNumber (juce::DynamicObject &o, const char *name, double &value)
{
    if (!o.hasProperty (name))
        return false;
    const auto v = o.getProperty (name);
    if (!v.isDouble () && !v.isInt () && !v.isInt64 ())
        return false;
    value = (double)v;
    return finite (value);
}
bool requiredInt (juce::DynamicObject &o, const char *name, int &value)
{
    double number{};
    if (!requiredNumber (o, name, number) || number < (double)std::numeric_limits<int>::min () ||
        number > (double)std::numeric_limits<int>::max () || std::floor (number) != number)
        return false;
    value = (int)number;
    return true;
}
bool requiredBool (juce::DynamicObject &o, const char *name, bool &value)
{
    if (!o.hasProperty (name) || !o.getProperty (name).isBool ())
        return false;
    value = (bool)o.getProperty (name);
    return true;
}
void set (juce::DynamicObject &o, const char *n, const juce::String &v) { o.setProperty (n, v); }

juce::String domainText (MeasurementTargetDomain v)
{
    return v == MeasurementTargetDomain::processorInput ? "processorInput" : "hardwareOutput";
}
bool domainFrom (const juce::String &v, MeasurementTargetDomain &out)
{
    if (v == "processorInput")
    {
        out = MeasurementTargetDomain::processorInput;
        return true;
    }
    if (v == "hardwareOutput")
    {
        out = MeasurementTargetDomain::hardwareOutput;
        return true;
    }
    return false;
}
juce::String receiverText (MeasurementReceiverRole v)
{
    return v == MeasurementReceiverRole::leftEar    ? "leftEar"
           : v == MeasurementReceiverRole::rightEar ? "rightEar"
                                                    : "omnidirectionalMicrophone";
}
bool receiverFrom (const juce::String &v, MeasurementReceiverRole &out)
{
    if (v == "leftEar")
        out = MeasurementReceiverRole::leftEar;
    else if (v == "rightEar")
        out = MeasurementReceiverRole::rightEar;
    else if (v == "omnidirectionalMicrophone")
        out = MeasurementReceiverRole::omnidirectionalMicrophone;
    else
        return false;
    return true;
}
juce::String timingText (AcousticTimingStatus v)
{
    return v == AcousticTimingStatus::legacyUnknown ? "legacyUnknown"
           : v == AcousticTimingStatus::valid       ? "valid"
           : v == AcousticTimingStatus::referenceAligned ? "referenceAligned"
           : v == AcousticTimingStatus::invalid     ? "invalid"
                                                    : "unavailable";
}
bool timingFrom (const juce::String &v, AcousticTimingStatus &out)
{
    if (v == "legacyUnknown")
        out = AcousticTimingStatus::legacyUnknown;
    else if (v == "valid")
        out = AcousticTimingStatus::valid;
    else if (v == "referenceAligned")
        out = AcousticTimingStatus::referenceAligned;
    else if (v == "invalid")
        out = AcousticTimingStatus::invalid;
    else if (v == "unavailable")
        out = AcousticTimingStatus::unavailable;
    else
        return false;
    return true;
}
juce::String windowText (ImpulseWindowType v) { return v == ImpulseWindowType::off ? "off" : "tukey025"; }
bool windowFrom (const juce::String &v, ImpulseWindowType &out)
{
    if (v == "off")
        out = ImpulseWindowType::off;
    else if (v == "tukey025")
        out = ImpulseWindowType::tukey025;
    else
        return false;
    return true;
}
juce::String referenceText (ImpulseReferenceMode v)
{
    return v == ImpulseReferenceMode::irStart      ? "irStart"
           : v == ImpulseReferenceMode::directPeak ? "directPeak"
                                                   : "manual";
}
bool referenceFrom (const juce::String &v, ImpulseReferenceMode &out)
{
    if (v == "irStart")
        out = ImpulseReferenceMode::irStart;
    else if (v == "directPeak")
        out = ImpulseReferenceMode::directPeak;
    else if (v == "manual")
        out = ImpulseReferenceMode::manual;
    else
        return false;
    return true;
}

bool validateWavParameters (double rate,
                            const std::vector<float> &samples,
                            juce::String &error)
{
    if (!finite (rate) || rate < 8000.0 || rate > 384000.0 || std::floor (rate) != rate || samples.empty () ||
        samples.size () > maximumSamples)
    {
        error = "Invalid WAV parameters.";
        return false;
    }
    for (auto s : samples)
        if (!std::isfinite (s))
        {
            error = "Non-finite WAV sample.";
            return false;
        }
    return true;
}

bool writeValidatedWav (const juce::File &file,
                        double rate,
                        const std::vector<float> &samples,
                        juce::String &error)
{
    auto stream = file.createOutputStream ();
    if (!stream)
    {
        error = "Could not create WAV entry.";
        return false;
    }
    const auto data = (std::uint32_t)samples.size () * 4u;
    auto u16 = [&] (std::uint16_t x)
    { return stream->writeByte ((char)x) && stream->writeByte ((char)(x >> 8)); };
    auto u32 = [&] (std::uint32_t x)
    {
        for (int i = 0; i < 4; ++i)
            if (!stream->writeByte ((char)(x >> (8 * i))))
                return false;
        return true;
    };
    bool ok = stream->write ("RIFF", 4) && u32 (36u + data) && stream->write ("WAVEfmt ", 8) && u32 (16) &&
              u16 (3) && u16 (1) && u32 ((std::uint32_t)rate) && u32 ((std::uint32_t)rate * 4) && u16 (4) &&
              u16 (32) && stream->write ("data", 4) && u32 (data);
    for (auto sample : samples)
    {
        std::uint32_t bits;
        std::memcpy (&bits, &sample, 4);
        ok = u32 (bits) && ok;
    }
    stream->flush ();
    if (!ok || stream->getStatus ().failed ())
    {
        error = "Could not write WAV entry.";
        return false;
    }
    return true;
}

bool readWav (const juce::MemoryBlock &data, double &rate, std::vector<float> &samples, juce::String &error)
{
    const auto *b = static_cast<const std::uint8_t *> (data.getData ());
    const auto n = data.getSize ();
    auto u16 = [&] (size_t p) { return (std::uint16_t)(b[p] | (b[p + 1] << 8)); };
    auto u32 = [&] (size_t p)
    {
        return (std::uint32_t)b[p] | ((std::uint32_t)b[p + 1] << 8) | ((std::uint32_t)b[p + 2] << 16) |
               ((std::uint32_t)b[p + 3] << 24);
    };
    if (n < 44 || std::memcmp (b, "RIFF", 4) != 0 || std::memcmp (b + 8, "WAVE", 4) != 0 ||
        std::memcmp (b + 12, "fmt ", 4) != 0 || u32 (16) != 16 || u16 (20) != 3 || u16 (22) != 1 ||
        u16 (32) != 4 || u16 (34) != 32 || std::memcmp (b + 36, "data", 4) != 0)
    {
        error = "Malformed project WAV.";
        return false;
    }
    const auto bytes = u32 (40);
    if (bytes % 4 != 0 || bytes / 4 > (std::uint32_t)maximumSamples || bytes == 0 ||
        n != 44u + bytes)
    {
        error = "Project WAV has unsupported sample count.";
        return false;
    }
    rate = (double)u32 (24);
    if (rate < 8000 || rate > 384000 || u32 (28) != (std::uint32_t)rate * 4u)
    {
        error = "Project WAV has invalid sample rate.";
        return false;
    }
    samples.resize (bytes / 4);
    for (size_t i = 0; i < samples.size (); ++i)
    {
        std::uint32_t bits = u32 (44 + 4 * i);
        std::memcpy (&samples[i], &bits, 4);
        if (!std::isfinite (samples[i]))
        {
            error = "Project WAV has non-finite samples.";
            return false;
        }
    }
    return true;
}

juce::var serialisePath (const MeasurementPath &p, const juce::String &impulse)
{
    auto root = object ();
    auto &o = *asObject (root);
    o.setProperty ("id", measurementPathStableId (p.key));
    o.setProperty ("impulse", impulse);
    o.setProperty ("domain", domainText (p.key.target.domain));
    o.setProperty ("index", p.key.target.logicalIndex);
    o.setProperty ("receiver", receiverText (p.key.receiver));
    o.setProperty ("label", p.stableLabel);
    o.setProperty ("sampleRate", p.sampleRate);
    o.setProperty ("playbackOutputChannel", p.playbackOutputChannel);
    o.setProperty ("routingOutputIndex", p.routingOutputIndex);
    o.setProperty ("physicalMicChannel", p.physicalMicChannel);
    o.setProperty ("outputRole", toPersistentString (p.outputRole));
    o.setProperty ("capturedTopologyIdentifier", p.capturedTopologyIdentifier);
    if(p.responseCalibrationIdentity.isNotEmpty())o.setProperty("responseCalibrationIdentity", p.responseCalibrationIdentity);
    o.setProperty ("measurementPositionId", p.measurementPositionId);
    o.setProperty("captureCondition",p.captureCondition);
    o.setProperty("headphoneIdentifier",p.headphoneIdentifier);
    o.setProperty ("capturedUtc", p.capturedUtc);
    juce::Array<juce::var> verifiedOutputs;
    for (int output : p.verificationOutputChannels) verifiedOutputs.add(output);
    o.setProperty("verificationOutputChannels", verifiedOutputs);
    o.setProperty("verificationAppliedRevision", (juce::int64)p.verificationAppliedRevision);
    o.setProperty("verificationLimited", p.verificationLimited);
    o.setProperty("verificationNote", p.verificationNote);
    o.setProperty ("capturedOutputChannelCount", p.capturedOutputChannelCount);
    juce::Array<juce::var> capturedRoles;
    for (const auto role : p.capturedOutputRoles)
        capturedRoles.add (toPersistentString (role));
    o.setProperty ("capturedOutputRoles", capturedRoles);
    o.setProperty ("analysisRevision", (juce::int64)p.analysisRevision);
    o.setProperty ("directPeak", p.validatedDirectPeakSample);
    if (p.sweepRangeHz)
    {
        o.setProperty ("sweepStartHz", (*p.sweepRangeHz)[0]);
        o.setProperty ("sweepEndHz", (*p.sweepRangeHz)[1]);
    }
    o.setProperty ("visible", p.visible);
    o.setProperty ("selectedForExport", p.selectedForExport);
    auto t = object ();
    auto &x = *asObject (t);
    x.setProperty ("status", timingText (p.acousticTiming.status));
    x.setProperty ("referenceOutputIndex", p.acousticTiming.referenceOutputIndex);
    x.setProperty ("relativeDelaySamples", p.acousticTiming.relativeDelaySamples);
    x.setProperty ("relativeDelayMs", p.acousticTiming.relativeDelayMs);
    if (p.acousticTiming.status == AcousticTimingStatus::referenceAligned)
        x.setProperty ("referenceOriginSample", p.acousticTiming.referenceOriginSample);
    x.setProperty ("confidence", p.acousticTiming.confidence);
    x.setProperty ("snrDb", p.acousticTiming.snrDb);
    x.setProperty ("clockDriftAvailable", p.acousticTiming.clockDriftAvailable);
    x.setProperty ("clockDriftPpm", p.acousticTiming.clockDriftPpm);
    x.setProperty ("message", p.acousticTiming.message);
    o.setProperty ("timing", t);
    auto w = object ();
    auto &z = *asObject (w);
    z.setProperty ("type", windowText (p.impulseWindow.type));
    z.setProperty ("referenceMode", referenceText (p.impulseWindow.referenceMode));
    z.setProperty ("referenceSample", p.impulseWindow.referenceSample);
    z.setProperty ("leftMs", p.impulseWindow.leftMs);
    z.setProperty ("rightMs", p.impulseWindow.rightMs);
    o.setProperty ("window", w);
    return root;
}

juce::var serialiseTarget (const TargetCurveModel &t)
{
    auto r = object ();
    auto &o = *asObject (r);
    o.setProperty ("levelDb", t.targetLevelDb);
    o.setProperty ("tiltDbPerOctave", t.tiltDbPerOctave);
    o.setProperty ("shelfEnabled", t.bassShelf.enabled);
    o.setProperty ("shelfCornerHz", t.bassShelf.cornerHz);
    o.setProperty ("shelfGainDb", t.bassShelf.gainDb);
    o.setProperty ("shelfQ", t.bassShelf.q);
    juce::Array<juce::var> points;
    for (auto p : t.manualOffsets)
    {
        auto q = object ();
        asObject (q)->setProperty ("frequencyHz", p.frequencyHz);
        asObject (q)->setProperty ("offsetDb", p.offsetDb);
        points.add (q);
    }
    o.setProperty ("points", points);
    return r;
}

juce::var serialiseMicrophoneCalibration (
    const MicrophoneCalibrationState &state)
{
    auto root = object ();
    auto &o = *asObject (root);
    o.setProperty ("applyFrequencyResponse", state.applyFrequencyResponse);
    o.setProperty ("applySpl", state.applySpl);
    o.setProperty ("calibratorFrequencyHz", state.calibratorFrequencyHz);
    o.setProperty ("calibratedInputDeviceName",
                   state.calibratedInputDeviceName);
    o.setProperty ("calibratedPhysicalInputChannel",
                   state.calibratedPhysicalInputChannel);
    o.setProperty ("hasProfile", state.profile.has_value ());
    if (state.profile)
    {
        const auto &profile = *state.profile;
        auto profileJson = object ();
        auto &p = *asObject (profileJson);
        p.setProperty ("sourceName", profile.sourceName);
        p.setProperty ("sourceFormat", profile.sourceFormat);
        p.setProperty ("serialNumber", profile.serialNumber);
        p.setProperty ("hasAnalogGain", profile.analogGainDb.has_value ());
        if (profile.analogGainDb)
            p.setProperty ("analogGainDb", *profile.analogGainDb);
        p.setProperty ("convention", (int) profile.convention);
        p.setProperty ("conventionAmbiguous", profile.conventionAmbiguous);
        p.setProperty ("hasSensitivity",
                       profile.sensitivityDbfsAt94DbSpl.has_value ());
        if (profile.sensitivityDbfsAt94DbSpl)
            p.setProperty ("sensitivityDbfsAt94DbSpl",
                           *profile.sensitivityDbfsAt94DbSpl);
        p.setProperty ("sensitivityKind", (int) profile.sensitivityKind);
        p.setProperty ("phaseAvailable", profile.phaseAvailable);
        p.setProperty ("phaseComplete", profile.phaseComplete);
        juce::Array<juce::var> points;
        for (const auto &point : profile.points)
        {
            auto pointJson = object ();
            auto &q = *asObject (pointJson);
            q.setProperty ("frequencyHz", point.frequencyHz);
            q.setProperty ("levelDb", point.levelDb);
            q.setProperty ("hasPhase", point.phaseDegrees.has_value ());
            if (point.phaseDegrees)
                q.setProperty ("phaseDegrees", *point.phaseDegrees);
            points.add (pointJson);
        }
        p.setProperty ("points", points);
        o.setProperty ("profile", profileJson);
    }

    const auto hasPhysical = state.physicalCalibratorOffsetDb.has_value ();
    o.setProperty ("hasPhysicalCalibrator", hasPhysical);
    if (hasPhysical)
    {
        auto physical = object ();
        auto &p = *asObject (physical);
        p.setProperty ("offsetDb", *state.physicalCalibratorOffsetDb);
        p.setProperty ("referenceSpl",
                       *state.physicalCalibratorReferenceSpl);
        p.setProperty ("measuredDbfs",
                       *state.physicalCalibratorMeasuredDbfs);
        o.setProperty ("physicalCalibrator", physical);
    }
    return root;
}

bool deserialiseMicrophoneCalibration (
    const juce::var &value,
    MicrophoneCalibrationState &state,
    juce::String &error)
{
    juce::DynamicObject *o = nullptr;
    bool hasProfile = false;
    bool hasPhysical = false;
    if (!requiredObject (value, o) ||
        !requiredBool (*o, "applyFrequencyResponse",
                       state.applyFrequencyResponse) ||
        !requiredBool (*o, "applySpl", state.applySpl) ||
        !requiredNumber (*o, "calibratorFrequencyHz",
                         state.calibratorFrequencyHz) ||
        !requiredText (*o, "calibratedInputDeviceName",
                       state.calibratedInputDeviceName) ||
        !requiredInt (*o, "calibratedPhysicalInputChannel",
                      state.calibratedPhysicalInputChannel) ||
        !requiredBool (*o, "hasProfile", hasProfile) ||
        !requiredBool (*o, "hasPhysicalCalibrator", hasPhysical))
    {
        error = "Invalid project microphone calibration state.";
        return false;
    }

    if (hasProfile)
    {
        auto *p = asObject (o->getProperty ("profile"));
        MicrophoneCalibrationProfile profile;
        bool hasAnalogGain = false;
        bool hasSensitivity = false;
        int convention = -1;
        int sensitivityKind = -1;
        if (p == nullptr ||
            !requiredText (*p, "sourceName", profile.sourceName) ||
            !requiredText (*p, "sourceFormat", profile.sourceFormat) ||
            !requiredText (*p, "serialNumber", profile.serialNumber) ||
            !requiredBool (*p, "hasAnalogGain", hasAnalogGain) ||
            !requiredInt (*p, "convention", convention) ||
            convention < 0 || convention > 1 ||
            !requiredBool (*p, "conventionAmbiguous",
                           profile.conventionAmbiguous) ||
            !requiredBool (*p, "hasSensitivity", hasSensitivity) ||
            !requiredInt (*p, "sensitivityKind", sensitivityKind) ||
            sensitivityKind < 0 || sensitivityKind > 3 ||
            !requiredBool (*p, "phaseAvailable", profile.phaseAvailable) ||
            !requiredBool (*p, "phaseComplete", profile.phaseComplete))
        {
            error = "Invalid project microphone calibration profile.";
            return false;
        }
        profile.convention =
            (MicrophoneCalibrationCurveConvention) convention;
        profile.sensitivityKind =
            (MicrophoneSensitivityKind) sensitivityKind;
        if (hasAnalogGain)
        {
            double analogGain = 0.0;
            if (!requiredNumber (*p, "analogGainDb", analogGain))
            {
                error = "Invalid project microphone analog gain.";
                return false;
            }
            profile.analogGainDb = analogGain;
        }
        if (hasSensitivity)
        {
            double sensitivity = 0.0;
            if (!requiredNumber (*p, "sensitivityDbfsAt94DbSpl",
                                 sensitivity))
            {
                error = "Invalid project microphone sensitivity.";
                return false;
            }
            profile.sensitivityDbfsAt94DbSpl = sensitivity;
        }
        auto *points = p->getProperty ("points").getArray ();
        if (points == nullptr || points->size () > maximumCalibrationPoints)
        {
            error = "Invalid project microphone calibration points.";
            return false;
        }
        profile.points.reserve ((size_t) points->size ());
        for (const auto &pointValue : *points)
        {
            auto *q = asObject (pointValue);
            MicrophoneCalibrationPoint point;
            bool hasPhase = false;
            if (q == nullptr ||
                !requiredNumber (*q, "frequencyHz", point.frequencyHz) ||
                !requiredNumber (*q, "levelDb", point.levelDb) ||
                !requiredBool (*q, "hasPhase", hasPhase))
            {
                error = "Invalid project microphone calibration point.";
                return false;
            }
            if (hasPhase)
            {
                double phase = 0.0;
                if (!requiredNumber (*q, "phaseDegrees", phase))
                {
                    error = "Invalid project microphone calibration phase.";
                    return false;
                }
                point.phaseDegrees = phase;
            }
            profile.points.push_back (point);
        }
        state.profile = std::move (profile);
    }

    if (hasPhysical)
    {
        auto *p = asObject (o->getProperty ("physicalCalibrator"));
        double offset = 0.0;
        double reference = 0.0;
        double measured = 0.0;
        if (p == nullptr || !requiredNumber (*p, "offsetDb", offset) ||
            !requiredNumber (*p, "referenceSpl", reference) ||
            !requiredNumber (*p, "measuredDbfs", measured))
        {
            error = "Invalid project physical SPL calibration.";
            return false;
        }
        state.physicalCalibratorOffsetDb = offset;
        state.physicalCalibratorReferenceSpl = reference;
        state.physicalCalibratorMeasuredDbfs = measured;
    }

    if (!state.isValid (error))
    {
        error = "Invalid project microphone calibration: " + error;
        return false;
    }
    return true;
}

bool validSettings (const CorrectionSettings &s)
{
    const auto validOrder = s.linkwitzRileyOrder == 2 || s.linkwitzRileyOrder == 4 ||
                            s.linkwitzRileyOrder == 6 || s.linkwitzRileyOrder == 8;
    return (! s.technicalTarget || s.firLength == 4096) && s.firLength >= 256 && s.firLength <= 16384 && finite (s.correctionLowHz) &&
           finite (s.correctionHighHz) && s.correctionLowHz >= 10.0 &&
           s.correctionHighHz > s.correctionLowHz && finite (s.maximumBoostDb) &&
           s.maximumBoostDb >= 0.0 && s.maximumBoostDb <= 60.0 && finite (s.maximumCutDb) &&
           s.maximumCutDb >= 0.0 && s.maximumCutDb <= 120.0 &&
           finite (s.crossoverFrequencyHz) && s.crossoverFrequencyHz > 0.0 && validOrder &&
           finite (s.stableFdwCycles) && s.stableFdwCycles > 0.0 && s.stableFdwCycles <= 48.0;
}
juce::var serialiseDesign (const RoomCorrectionDesignEntry &d, const juce::String &filter)
{
    auto r = object ();
    auto &o = *asObject (r);
    o.setProperty ("id", d.stableId);
    o.setProperty ("included", d.included);
    // Restricted-output approval is an explicit session action, not project
    // data. Keep the v1 field for compatibility, but never persist a granted
    // approval into a file that may be reopened later.
    o.setProperty ("restrictedRoleAuthorised", false);
    auto s = object ();
    auto &x = *asObject (s);
    x.setProperty ("firLength", d.settings.firLength);
    x.setProperty ("technicalTarget", d.settings.technicalTarget);
    x.setProperty ("smoothingMode", (int)d.settings.smoothingMode);
    x.setProperty ("correctionLowHz", d.settings.correctionLowHz);
    x.setProperty ("correctionHighHz", d.settings.correctionHighHz);
    x.setProperty ("maximumBoostDb", d.settings.maximumBoostDb);
    x.setProperty ("maximumCutDb", d.settings.maximumCutDb);
    x.setProperty ("crossoverType", (int)d.settings.crossoverType);
    x.setProperty ("crossoverFrequencyHz", d.settings.crossoverFrequencyHz);
    x.setProperty ("linkwitzRileyOrder", d.settings.linkwitzRileyOrder);
    x.setProperty ("conditioningMode", (int)d.settings.conditioningMode);
    x.setProperty ("stableFdwCycles", d.settings.stableFdwCycles);
    o.setProperty ("settings", s);
    if (d.preview)
    {
        auto p = object ();
        auto &y = *asObject (p);
        y.setProperty ("sourceRevision", (juce::int64)d.preview->sourceRevision);
        y.setProperty ("appliedGainDb", d.preview->appliedGainDb);
        y.setProperty ("composedStages", d.preview->composedStages);
        y.setProperty ("appliedDelayMs", d.preview->appliedDelayMs);
        y.setProperty ("valid", d.preview->design.valid);
        y.setProperty ("sampleRate", d.preview->design.sampleRate);
        y.setProperty ("referenceLevelDb", d.preview->design.referenceLevelDb);
        y.setProperty ("summary", d.preview->design.summary);
        y.setProperty ("error", d.preview->design.error);
        if (d.preview->design.valid)
            y.setProperty ("filter", filter);
        o.setProperty ("preview", p);
    }
    return r;
}

struct PlannedWavEntry
{
    juce::String archivePath;
    juce::String stagingFileName;
    double sampleRate = 0.0;
    const std::vector<float> *samples = nullptr;
    juce::int64 expectedBytes = 0;
};

struct ProjectSavePlan
{
    juce::Array<juce::var> paths;
    juce::Array<juce::var> designs;
    std::vector<PlannedWavEntry> wavEntries;
    juce::String workspaceText;
    juce::int64 expectedManifestBytes = 0;
};

bool addProjectBudgetEntry (detail::ProjectArchiveBudget &budget,
                            juce::int64 bytes,
                            juce::String &error)
{
    if (bytes < 0 || bytes > maximumEntryBytes)
    {
        error = "A project archive entry exceeds the 64 MiB safety limit.";
        return false;
    }
    if (budget.entryCount >= maximumEntries)
    {
        error = "The project contains too many archive entries.";
        return false;
    }
    if (budget.totalBytes > maximumTotalBytes - bytes)
    {
        error = "The project exceeds the 512 MiB uncompressed archive safety limit.";
        return false;
    }
    return budget.tryAddEntry (bytes);
}

bool buildProjectSavePlan (const RoomCorrectionWorkspace::Snapshot &snapshot,
                           ProjectSavePlan &plan,
                           juce::String &error)
{
    juce::String calibrationError;
    if (!snapshot.microphoneCalibration.isValid (calibrationError))
    {
        error = "Invalid microphone calibration: " + calibrationError;
        return false;
    }

    const auto &measurementPaths = snapshot.measurements.pathsInDisplayOrder ();
    if (measurementPaths.size () > (size_t) maximumPaths ||
        snapshot.designs.size () > (size_t) maximumPaths)
    {
        error = "The project contains too many measurement paths or designs.";
        return false;
    }

    plan = {};
    plan.paths.ensureStorageAllocated ((int) measurementPaths.size ());
    plan.designs.ensureStorageAllocated ((int) snapshot.designs.size ());
    plan.wavEntries.reserve (measurementPaths.size () + snapshot.designs.size ());
    detail::ProjectArchiveBudget budget;

    auto addWav = [&] (juce::String archivePath,
                       juce::String stagingFileName,
                       double sampleRate,
                       const std::vector<float> &samples)
    {
        if (!validateWavParameters (sampleRate, samples, error))
            return false;
        const auto expectedBytes = juce::int64 { 44 }
            + (juce::int64) samples.size () * 4;
        if (!addProjectBudgetEntry (budget, expectedBytes, error))
            return false;
        plan.wavEntries.push_back ({ std::move (archivePath),
                                     std::move (stagingFileName),
                                     sampleRate,
                                     &samples,
                                     expectedBytes });
        return true;
    };

    auto index = 0;
    for (const auto &path : measurementPaths)
    {
        const auto id = archiveId (index++);
        const auto archivePath = "impulses/" + id + ".wav";
        if (!addWav (archivePath, id + ".wav", path.sampleRate,
                     path.impulseSamples))
            return false;
        plan.paths.add (serialisePath (path, archivePath));
    }

    index = 0;
    for (const auto &design : snapshot.designs)
    {
        juce::String filterPath;
        if (design.preview && design.preview->design.valid)
        {
            const auto id = archiveId (index++);
            filterPath = "filters/" + id + ".wav";
            if (!addWav (filterPath, "f" + id + ".wav",
                         design.preview->design.sampleRate,
                         design.preview->design.impulseResponse))
                return false;
        }
        plan.designs.add (serialiseDesign (design, filterPath));
    }

    auto workspace = object ();
    auto &workspaceObject = *asObject (workspace);
    workspaceObject.setProperty ("measurementPositionId", snapshot.measurementPositionId);
    workspaceObject.setProperty ("measurementInputIdentity", snapshot.measurementInputIdentity);
    workspaceObject.setProperty ("measurementContextRevision", (juce::int64)snapshot.measurementContextRevision);
    workspaceObject.setProperty ("plotRevision", (juce::int64)snapshot.plotRevision);
    workspaceObject.setProperty ("revision", (juce::int64) snapshot.revision);
    workspaceObject.setProperty ("targetCurveInitialised",
                                 snapshot.targetCurveInitialised);
    workspaceObject.setProperty ("target", serialiseTarget (snapshot.targetCurve));
    workspaceObject.setProperty (
        "microphoneCalibration",
        serialiseMicrophoneCalibration (snapshot.microphoneCalibration));
    workspaceObject.setProperty ("paths", plan.paths);
    workspaceObject.setProperty ("designs", plan.designs);
    workspaceObject.setProperty ("stagedWorkflow", snapshot.stagedWorkflow);
    plan.workspaceText = juce::JSON::toString (workspace, true);
    const auto workspaceBytes =
        (juce::int64) plan.workspaceText.getNumBytesAsUTF8 ();
    if (!addProjectBudgetEntry (budget, workspaceBytes, error))
        return false;

    constexpr auto placeholderSha256 =
        "0000000000000000000000000000000000000000000000000000000000000000";
    juce::Array<juce::var> listed;
    listed.ensureStorageAllocated ((int) plan.wavEntries.size () + 1);
    for (const auto &entry : plan.wavEntries)
    {
        auto listedEntry = object ();
        auto &listedObject = *asObject (listedEntry);
        listedObject.setProperty ("path", entry.archivePath);
        listedObject.setProperty ("size", entry.expectedBytes);
        listedObject.setProperty ("sha256", placeholderSha256);
        listed.add (listedEntry);
    }
    {
        auto listedEntry = object ();
        auto &listedObject = *asObject (listedEntry);
        listedObject.setProperty ("path", "workspace.json");
        listedObject.setProperty ("size", workspaceBytes);
        listedObject.setProperty ("sha256", placeholderSha256);
        listed.add (listedEntry);
    }
    auto manifest = object ();
    auto &manifestObject = *asObject (manifest);
    manifestObject.setProperty ("schema", "sparc-dsp-project");
    manifestObject.setProperty ("version", 2);
    manifestObject.setProperty ("entries", listed);
    const auto manifestText = juce::JSON::toString (manifest, true);
    plan.expectedManifestBytes =
        (juce::int64) manifestText.getNumBytesAsUTF8 ();
    return addProjectBudgetEntry (budget, plan.expectedManifestBytes, error);
}

bool writeText (const juce::File &f, const juce::String &s) { return f.replaceWithText (s); }
} // namespace

bool SparcProjectSerializer::saveRoomCorrectionWorkspace (const juce::File &requested,
                                                          const RoomCorrectionWorkspace::Snapshot &snapshot,
                                                          juce::String &error, bool allowOverwrite)
{
    const auto target =
        requested.hasFileExtension (".sparcproj") ? requested : requested.withFileExtension (".sparcproj");
    const bool replacing = target.existsAsFile ();
    if (replacing && !allowOverwrite)
    {
        error = "Project already exists. Choose another file or confirm replacement: " + target.getFullPathName ();
        return false;
    }
    ProjectSavePlan plan;
    if (!buildProjectSavePlan (snapshot, plan, error))
        return false;

    if ((target.exists () && !target.existsAsFile ()) ||
        (!target.getParentDirectory ().exists () && !target.getParentDirectory ().createDirectory ()))
    {
        error = "Project target directory is unavailable.";
        return false;
    }
    // Concurrent saves must never share candidate bytes before exclusive publication.
    const auto dir = target.getSiblingFile (".sparc-project-" + juce::Uuid ().toString ());
    if (!dir.createDirectory ())
    {
        error = "Could not create project staging directory.";
        return false;
    }
    const auto archive = dir.getChildFile ("verified-project.tmp");
    auto cleanup = [&] { dir.deleteRecursively (); };
    std::vector<std::pair<juce::String, juce::File>> entries;
    entries.reserve (plan.wavEntries.size () + 2);
    for (const auto &entry : plan.wavEntries)
    {
        const auto stagedFile = dir.getChildFile (entry.stagingFileName);
        if (entry.samples == nullptr
            || !writeValidatedWav (stagedFile,
                                   entry.sampleRate,
                                   *entry.samples,
                                   error)
            || stagedFile.getSize () != entry.expectedBytes)
        {
            cleanup ();
            if (error.isEmpty ())
                error = "Staged project WAV size did not match its preflight plan.";
            return false;
        }
        entries.emplace_back (entry.archivePath, stagedFile);
    }

    const auto workspaceFile = dir.getChildFile ("workspace.json");
    if (!writeText (workspaceFile, plan.workspaceText)
        || workspaceFile.getSize ()
               != (juce::int64) plan.workspaceText.getNumBytesAsUTF8 ())
    {
        cleanup ();
        error = "Could not stage workspace JSON.";
        return false;
    }
    entries.emplace_back ("workspace.json", workspaceFile);
    auto manifest = object ();
    auto &mo = *asObject (manifest);
    mo.setProperty ("schema", "sparc-dsp-project");
    mo.setProperty ("version", 2);
    juce::Array<juce::var> listed;
    for (auto &e : entries)
    {
        auto q = object ();
        auto &qo = *asObject (q);
        qo.setProperty ("path", e.first);
        qo.setProperty ("size", (juce::int64)e.second.getSize ());
        qo.setProperty ("sha256", juce::SHA256 (e.second).toHexString ());
        listed.add (q);
    }
    mo.setProperty ("entries", listed);
    const auto manifestFile = dir.getChildFile ("manifest.json");
    const auto manifestText = juce::JSON::toString (manifest, true);
    if ((juce::int64) manifestText.getNumBytesAsUTF8 ()
            != plan.expectedManifestBytes
        || !writeText (manifestFile, manifestText)
        || manifestFile.getSize () != plan.expectedManifestBytes)
    {
        cleanup ();
        error = "Could not stage manifest JSON.";
        return false;
    }
    entries.emplace_back ("manifest.json", manifestFile);
    auto out = archive.createOutputStream ();
    if (!out)
    {
        cleanup ();
        error = "Could not create temporary project archive.";
        return false;
    }
    juce::ZipFile::Builder b;
    for (auto &e : entries)
        b.addFile (e.second, 0, e.first);
    const auto zipped = b.writeToStream (*out, nullptr);
    out.reset ();
    if (!zipped)
    {
        cleanup ();
        error = "Could not write project archive.";
        return false;
    }
    RoomCorrectionWorkspace::Snapshot verified;
    if (!loadRoomCorrectionWorkspace (archive, verified, error))
    {
        cleanup ();
        error = "Project verification failed: " + error;
        return false;
    }
    const auto published = replacing
        ? archive.replaceFileIn (target)
        : project_file_publication::moveNew (archive, target);
    if (!published)
    {
        cleanup ();
        error = "Could not publish verified project.";
        return false;
    }
    cleanup ();
    error.clear ();
    return true;
}

bool SparcProjectSerializer::loadRoomCorrectionWorkspace (const juce::File &source,
                                                          RoomCorrectionWorkspace::Snapshot &snapshot,
                                                          juce::String &error)
{
    if (!source.existsAsFile ())
    {
        error = "Project file does not exist.";
        return false;
    }
    juce::ZipFile zip (source);
    if (zip.getNumEntries () < 2 || zip.getNumEntries () > maximumEntries)
    {
        error = "Project archive has an invalid entry count.";
        return false;
    }
    std::map<juce::String, juce::MemoryBlock> data;
    detail::ProjectArchiveBudget budget;
    for (int i = 0; i < zip.getNumEntries (); ++i)
    {
        auto *e = zip.getEntry (i);
        if (e == nullptr || !safeName (e->filename) || e->isSymbolicLink || e->uncompressedSize < 0 ||
            e->uncompressedSize > maximumEntryBytes ||
            !data.emplace (e->filename, juce::MemoryBlock ()).second)
        {
            error = "Project archive contains unsafe or duplicate entries.";
            return false;
        }
        if (!budget.tryAddEntry (e->uncompressedSize))
        {
            error = "Project archive is too large.";
            return false;
        }
        std::unique_ptr<juce::InputStream> input (zip.createStreamForEntry (i));
        if (!input)
        {
            error = "Could not extract project entry.";
            return false;
        }
        input->readIntoMemoryBlock (data[e->filename], e->uncompressedSize);
        if ((juce::int64)data[e->filename].getSize () != e->uncompressedSize)
        {
            error = "Could not extract project entry.";
            return false;
        }
    }
    auto manifestIt = data.find ("manifest.json"), workspaceIt = data.find ("workspace.json");
    if (manifestIt == data.end () || workspaceIt == data.end ())
    {
        error = "Project archive is missing required JSON.";
        return false;
    }
    for (const auto* bytes : { &manifestIt->second, &workspaceIt->second })
        if (!detail::boundedJson (static_cast<const char*> (bytes->getData()), bytes->getSize()))
        {
            error = juce::String::fromUTF8 ("프로젝트의 측정 정보를 읽을 수 없습니다. 원본 파일을 확인하세요.");
            return false;
        }
    auto manifest = juce::JSON::parse (juce::String::fromUTF8 ((const char *)manifestIt->second.getData (),
                                                               (int)manifestIt->second.getSize ()));
    juce::DynamicObject *mo;
    if (!requiredObject (manifest, mo))
    {
        error = "Malformed project manifest.";
        return false;
    }
    juce::String schema;
    int version = 0;
    if (!requiredString (*mo, "schema", schema) || schema != "sparc-dsp-project" ||
        !requiredInt (*mo, "version", version) ||
        (version != 1 && version != 2) ||
        mo->getProperty ("entries").getArray () == nullptr)
    {
        error = "Unsupported project schema.";
        return false;
    }
    std::set<juce::String> checked;
    for (auto &v : *mo->getProperty ("entries").getArray ())
    {
        juce::DynamicObject *q;
        juce::String path, hash;
        double size = 0.0;
        if (!requiredObject (v, q) || !requiredString (*q, "path", path) || !safeName (path) ||
            !requiredNumber (*q, "size", size) || size < 0 || size > maximumEntryBytes || std::floor (size) != size ||
            !requiredString (*q, "sha256", hash) || !isSha256Text (hash) ||
            !checked.insert (path).second)
        {
            error = "Malformed project manifest entry.";
            return false;
        }
        auto it = data.find (path);
        if (it == data.end () || (juce::int64)size != (juce::int64)it->second.getSize () ||
            juce::SHA256 (it->second.getData (), it->second.getSize ()).toHexString () != hash)
        {
            error = "Project checksum mismatch.";
            return false;
        }
    }
    if (checked.size () != data.size () - 1 || checked.count ("workspace.json") != 1)
    {
        error = "Project manifest does not cover archive entries.";
        return false;
    }
    auto root = juce::JSON::parse (juce::String::fromUTF8 ((const char *)workspaceIt->second.getData (),
                                                           (int)workspaceIt->second.getSize ()));
    juce::DynamicObject *ro;
    if (!requiredObject (root, ro))
    {
        error = "Malformed workspace JSON.";
        return false;
    }
    RoomCorrectionWorkspace::Snapshot candidate;
    double revision;
    if (!requiredNumber (*ro, "revision", revision) || revision < 0 ||
        revision > maximumExactJsonInteger || std::floor (revision) != revision)
    {
        error = "Invalid workspace metadata.";
        return false;
    }
    if (ro->hasProperty ("targetCurveInitialised") &&
        !requiredBool (*ro, "targetCurveInitialised", candidate.targetCurveInitialised))
    {
        error = "Invalid workspace metadata.";
        return false;
    }
    candidate.measurementPositionId = ro->getProperty ("measurementPositionId").toString();
    candidate.measurementInputIdentity = ro->getProperty ("measurementInputIdentity").toString();
    candidate.revision = (std::uint64_t)revision;
    candidate.measurementContextRevision = (std::uint64_t)(juce::int64)ro->getProperty("measurementContextRevision");
    candidate.plotRevision = (std::uint64_t)(juce::int64)ro->getProperty("plotRevision");
    if (version >= 2)
    {
        if (!ro->hasProperty ("microphoneCalibration") ||
            !deserialiseMicrophoneCalibration (
                ro->getProperty ("microphoneCalibration"),
                candidate.microphoneCalibration,
                error))
            return false;
    }
    if (auto *t = asObject (ro->getProperty ("target")))
    {
        auto &x = *t;
        auto &z = candidate.targetCurve;
        if (!requiredNumber (x, "levelDb", z.targetLevelDb) ||
            !requiredNumber (x, "tiltDbPerOctave", z.tiltDbPerOctave) ||
            !requiredBool (x, "shelfEnabled", z.bassShelf.enabled) ||
            !requiredNumber (x, "shelfCornerHz", z.bassShelf.cornerHz) ||
            !requiredNumber (x, "shelfGainDb", z.bassShelf.gainDb) ||
            !requiredNumber (x, "shelfQ", z.bassShelf.q))
        {
            error = "Invalid project target.";
            return false;
        }
        auto *a = x.getProperty ("points").getArray ();
        if (!a || a->size () > 256)
        {
            error = "Invalid target points.";
            return false;
        }
        for (auto &v : *a)
        {
            auto *p = asObject (v);
            RoomCorrectionTargetCurvePoint point;
            if (!p || !requiredNumber (*p, "frequencyHz", point.frequencyHz) ||
                !requiredNumber (*p, "offsetDb", point.offsetDb))
            {
                error = "Invalid target point.";
                return false;
            }
            z.manualOffsets.push_back (point);
        }
    }
    else if (candidate.targetCurveInitialised)
    {
        error = "Project target is missing.";
        return false;
    }
    if (ro->hasProperty ("target"))
    {
        std::string why;
        if (!TargetCurveModel::validateAndNormalize (candidate.targetCurve, why))
        {
            error = "Invalid project target: " + juce::String (why);
            return false;
        }
    }
    auto *pa = ro->getProperty ("paths").getArray ();
    if (!pa || pa->size () > maximumPaths)
    {
        error = "Invalid project path list.";
        return false;
    }
    std::map<MeasurementTargetKey, std::vector<MeasurementPath>,
             bool (*) (const MeasurementTargetKey &, const MeasurementTargetKey &)>
        groups (
            [] (const auto &a, const auto &b)
            {
                return a.domain != b.domain ? (int)a.domain < (int)b.domain : a.logicalIndex < b.logicalIndex;
            });
    std::set<juce::String> referencedAssets;
    for (auto &v : *pa)
    {
        auto *p = asObject (v);
        MeasurementPath m;
        juce::String s, pathId, impulse, role;
        if (!p || !requiredString (*p, "id", pathId) || !requiredString (*p, "impulse", impulse) ||
            !requiredString (*p, "domain", s) || !domainFrom (s, m.key.target.domain) ||
            !requiredInt (*p, "index", m.key.target.logicalIndex) || m.key.target.logicalIndex < 0 ||
            !requiredString (*p, "receiver", s) || !receiverFrom (s, m.key.receiver) ||
            !requiredString (*p, "label", m.stableLabel) ||
            !requiredNumber (*p, "sampleRate", m.sampleRate) || m.sampleRate < 8000 ||
            m.sampleRate > 384000 || !requiredInt (*p, "playbackOutputChannel", m.playbackOutputChannel) ||
            m.playbackOutputChannel < 0 || !requiredInt (*p, "routingOutputIndex", m.routingOutputIndex) ||
            !requiredInt (*p, "physicalMicChannel", m.physicalMicChannel) || m.physicalMicChannel < 0 ||
            !requiredString (*p, "outputRole", role) || !outputRoleFromPersistentString (role).has_value () ||
            !requiredInt (*p, "directPeak", m.validatedDirectPeakSample) ||
            !requiredBool (*p, "visible", m.visible) ||
            !requiredBool (*p, "selectedForExport", m.selectedForExport) ||
            pathId != measurementPathStableId (m.key))
        {
            error = "Invalid project path metadata.";
            return false;
        }
        if (p->hasProperty ("sweepStartHz") || p->hasProperty ("sweepEndHz"))
        {
            double low = 0, high = 0;
            if (!requiredNumber (*p, "sweepStartHz", low) || !requiredNumber (*p, "sweepEndHz", high)
                || !(0.0 < low && low < high && high <= 0.5 * m.sampleRate))
            {
                error = juce::String::fromUTF8 ("저장된 측정 주파수 범위를 확인하세요.");
                return false;
            }
            m.sweepRangeHz = std::array { low, high };
        }
        m.outputRole = *outputRoleFromPersistentString (role);
        m.capturedTopologyIdentifier = p->getProperty ("capturedTopologyIdentifier").toString();
        if (p->hasProperty ("responseCalibrationIdentity")
            && ! requiredString (*p, "responseCalibrationIdentity", m.responseCalibrationIdentity))
        {
            error = "Invalid measurement response calibration identity.";
            return false;
        }
        m.measurementPositionId = p->getProperty ("measurementPositionId").toString();
        m.captureCondition=p->getProperty("captureCondition").toString();
        m.headphoneIdentifier=p->getProperty("headphoneIdentifier").toString();
        if(m.captureCondition.length()>128||m.headphoneIdentifier.length()>1024){error="Invalid measurement wearing condition.";return false;}
        m.capturedUtc = p->getProperty ("capturedUtc").toString();
        if (auto* outputs = p->getProperty("verificationOutputChannels").getArray())
            for(const auto& output : *outputs) { const int n=(int)output; if(n<0 || n>=128) {error="Invalid verification output."; return false;} m.verificationOutputChannels.push_back(n); }
        m.verificationAppliedRevision = (std::uint64_t)(juce::int64)p->getProperty("verificationAppliedRevision");
        m.verificationLimited = (bool)p->getProperty("verificationLimited");
        m.verificationNote = p->getProperty("verificationNote").toString();
        if (!requiredInt (*p, "capturedOutputChannelCount",
                          m.capturedOutputChannelCount)
            || m.capturedOutputChannelCount <= 0
            || m.capturedOutputChannelCount > 128)
        {
            error = "Invalid project output topology.";
            return false;
        }
        const auto* capturedRoles =
            p->getProperty ("capturedOutputRoles").getArray();
        if (capturedRoles == nullptr
            || capturedRoles->size() != m.capturedOutputChannelCount)
        {
            error = "Invalid project output topology.";
            return false;
        }
        for (const auto& capturedRole : *capturedRoles)
        {
            const auto parsedRole =
                outputRoleFromPersistentString (capturedRole.toString());
            if (! capturedRole.isString() || ! parsedRole.has_value())
            {
                error = "Invalid project output role topology.";
                return false;
            }
            m.capturedOutputRoles.push_back (*parsedRole);
        }
        double ar;
        if (!requiredNumber (*p, "analysisRevision", ar) || ar < 0 ||
            ar > maximumExactJsonInteger || std::floor (ar) != ar)
        {
            error = "Invalid path revision.";
            return false;
        }
        m.analysisRevision = (std::uint64_t)ar;
        if (m.key.target.domain == MeasurementTargetDomain::hardwareOutput
            && (m.routingOutputIndex < 0
                || m.routingOutputIndex >= m.capturedOutputChannelCount))
        {
            error = "Invalid hardware routing index.";
            return false;
        }
        if (!safeName (impulse) || !impulse.startsWith ("impulses/") ||
            !impulse.endsWithIgnoreCase (".wav") || !referencedAssets.insert (impulse).second)
        {
            error = "Invalid or duplicate project impulse reference.";
            return false;
        }
        auto it = data.find (impulse);
        double rate;
        if (it == data.end () || !readWav (it->second, rate, m.impulseSamples, error) ||
            rate != m.sampleRate || m.validatedDirectPeakSample >= (int)m.impulseSamples.size () ||
            m.validatedDirectPeakSample < -1)
        {
            if (error.isEmpty ())
                error = "Invalid project impulse.";
            return false;
        }
        auto *t = asObject (p->getProperty ("timing"));
        auto *w = asObject (p->getProperty ("window"));
        if (!t || !w || !requiredString (*t, "status", s) || !timingFrom (s, m.acousticTiming.status) ||
            !requiredInt (*t, "referenceOutputIndex", m.acousticTiming.referenceOutputIndex) ||
            !requiredNumber (*t, "relativeDelaySamples", m.acousticTiming.relativeDelaySamples) ||
            !requiredNumber (*t, "relativeDelayMs", m.acousticTiming.relativeDelayMs) ||
            !requiredNumber (*t, "confidence", m.acousticTiming.confidence) ||
            !requiredNumber (*t, "snrDb", m.acousticTiming.snrDb) ||
            !requiredBool (*t, "clockDriftAvailable", m.acousticTiming.clockDriftAvailable) ||
            !requiredNumber (*t, "clockDriftPpm", m.acousticTiming.clockDriftPpm) ||
            !requiredText (*t, "message", m.acousticTiming.message) || !requiredString (*w, "type", s) ||
            !windowFrom (s, m.impulseWindow.type) || !requiredString (*w, "referenceMode", s) ||
            !referenceFrom (s, m.impulseWindow.referenceMode) ||
            !requiredInt (*w, "referenceSample", m.impulseWindow.referenceSample) ||
            !requiredNumber (*w, "leftMs", m.impulseWindow.leftMs) ||
            !requiredNumber (*w, "rightMs", m.impulseWindow.rightMs) || m.impulseWindow.leftMs < 0 ||
            m.impulseWindow.rightMs < 0 || m.impulseWindow.leftMs > 3600000.0 ||
            m.impulseWindow.rightMs > 3600000.0 ||
            m.impulseWindow.referenceSample < -1 ||
            m.impulseWindow.referenceSample >= (int)m.impulseSamples.size () ||
            m.acousticTiming.confidence < 0.0 || m.acousticTiming.confidence > 1.0 ||
            (m.acousticTiming.status == AcousticTimingStatus::valid &&
             m.acousticTiming.referenceOutputIndex < 0))
        {
            error = "Invalid path timing or window.";
            return false;
        }
        // Allow rounding to the nearest sample at the recorded rate. Room
        // prediction uses milliseconds while MIMO aligns in samples.
        if (std::abs (m.acousticTiming.relativeDelaySamples
                      - m.acousticTiming.relativeDelayMs * (m.sampleRate / 1000.0)) > 0.5)
        {
            error = "Path timing delay in samples and milliseconds disagree.";
            return false;
        }
        if (m.acousticTiming.status == AcousticTimingStatus::referenceAligned
            && (!requiredNumber (*t, "referenceOriginSample", m.acousticTiming.referenceOriginSample)
                || !isUsableAcousticTiming (m.acousticTiming) || m.outputRole != OutputRole::lfe
                || m.validatedDirectPeakSample != -1 || m.impulseWindow.type != ImpulseWindowType::off
                || std::abs (m.acousticTiming.referenceOriginSample) > m.sampleRate * 10.0))
        {
            error = "Invalid reference-aligned LFE timing or impulse window.";
            return false;
        }
        groups[m.key.target].push_back (std::move (m));
    }
    for (auto &g : groups)
    {
        juce::String why;
        if (!candidate.measurements.replaceTarget (g.first, std::move (g.second), why))
        {
            error = "Invalid project measurements: " + why;
            return false;
        }
    }
    candidate.stagedWorkflow = ro->getProperty ("stagedWorkflow");
    auto *da = ro->getProperty ("designs").getArray ();
    if (da)
    {
        if (da->size () > maximumPaths)
        {
            error = "Too many project designs.";
            return false;
        }
        std::set<juce::String> designIds;
        for (auto &v : *da)
        {
            auto *d = asObject (v);
            RoomCorrectionDesignEntry x;
            auto *settings = d ? asObject (d->getProperty ("settings")) : nullptr;
            int smoothing = 0;
            bool persistedRestrictedRoleAuthorisation = false;
            if (!d || !requiredString (*d, "id", x.stableId) || !designIds.insert (x.stableId).second ||
                !requiredBool (*d, "included", x.included) ||
                !requiredBool (*d, "restrictedRoleAuthorised", persistedRestrictedRoleAuthorisation) || !settings ||
                !requiredInt (*settings, "firLength", x.settings.firLength) ||
                !requiredInt (*settings, "smoothingMode", smoothing) || smoothing < 0 || smoothing > 5)
            {
                error = "Invalid project design.";
                return false;
            }
            // Accept the legacy field so existing projects remain readable,
            // but reopening a project must require a fresh explicit approval.
            x.restrictedRoleAuthorised = false;
            MeasurementPathKey key;
            bool found = false;
            for (const auto &path : candidate.measurements.pathsInDisplayOrder ())
                if (measurementPathStableId (path.key) == x.stableId)
                {
                    key = path.key;
                    found = true;
                    break;
                }
            if (!found)
            {
                error = "Project design has no matching measurement path.";
                return false;
            }
            x.key = key;
            const auto *measurement = candidate.measurements.findPath (key);
            if (measurement == nullptr)
            {
                error = "Project design has no matching measurement path.";
                return false;
            }
            x.settings.smoothingMode = (FractionalOctaveSmoothingMode)smoothing;
            int ct, cm;
            if (!requiredNumber (*settings, "correctionLowHz", x.settings.correctionLowHz) ||
                !requiredNumber (*settings, "correctionHighHz", x.settings.correctionHighHz) ||
                !requiredNumber (*settings, "maximumBoostDb", x.settings.maximumBoostDb) ||
                !requiredNumber (*settings, "maximumCutDb", x.settings.maximumCutDb) ||
                !requiredInt (*settings, "crossoverType", ct) ||
                !requiredNumber (*settings, "crossoverFrequencyHz", x.settings.crossoverFrequencyHz) ||
                !requiredInt (*settings, "linkwitzRileyOrder", x.settings.linkwitzRileyOrder) ||
                !requiredInt (*settings, "conditioningMode", cm) ||
                !requiredNumber (*settings, "stableFdwCycles", x.settings.stableFdwCycles) ||
                ct < 0 || ct > 2 || cm < 0 || cm > 2)
            {
                error = "Invalid design settings.";
                return false;
            }
            if (settings->hasProperty ("technicalTarget"))
            {
                if (! settings->getProperty ("technicalTarget").isBool())
                { error = "Invalid technical target policy."; return false; }
                x.settings.technicalTarget = (bool) settings->getProperty ("technicalTarget");
            }
            x.settings.crossoverType = (CrossoverType)ct;
            x.settings.conditioningMode = (CorrectionConditioningMode)cm;
            if ((x.settings.conditioningMode == CorrectionConditioningMode::referenceAligned)
                    != (measurement->acousticTiming.status == AcousticTimingStatus::referenceAligned))
            { error = "Correction conditioning does not match the measurement timing policy."; return false; }
            if (!validSettings (x.settings) ||
                x.settings.correctionHighHz > measurement->sampleRate * 0.45 ||
                x.settings.crossoverFrequencyHz >= measurement->sampleRate * 0.5)
            {
                error = "Design frequencies exceed the measurement sample-rate limits.";
                return false;
            }
            if (auto *pr = asObject (d->getProperty ("preview")))
            {
                RoomCorrectionDesignPreview preview;
                double sr;
                if (!requiredNumber (*pr, "sourceRevision", sr) || sr < 0 ||
                    sr > maximumExactJsonInteger || std::floor (sr) != sr ||
                    !requiredNumber (*pr, "appliedDelayMs", preview.appliedDelayMs) ||
                    preview.appliedDelayMs < 0.0 ||
                    !requiredBool (*pr, "valid", preview.design.valid) ||
                    !requiredNumber (*pr, "sampleRate", preview.design.sampleRate) ||
                    !requiredNumber (*pr, "referenceLevelDb", preview.design.referenceLevelDb) ||
                    !requiredText (*pr, "summary", preview.design.summary) ||
                    !requiredText (*pr, "error", preview.design.error))
                {
                    error = "Invalid design preview.";
                    return false;
                }
                if (pr->hasProperty ("appliedGainDb") && (!requiredNumber (*pr, "appliedGainDb", preview.appliedGainDb) || preview.appliedGainDb < -120.0 || preview.appliedGainDb > 24.0))
                { error = "Invalid correction output gain."; return false; }
                preview.composedStages = pr->hasProperty("composedStages") && pr->getProperty("composedStages").isBool() && (bool)pr->getProperty("composedStages");
                preview.sourceRevision = (std::uint64_t)sr;
                if (preview.design.valid)
                {
                    juce::String f;
                    if (!requiredString (*pr, "filter", f))
                    {
                        error = "Preview filter missing.";
                        return false;
                    }
                    if (!safeName (f) || !f.startsWith ("filters/") ||
                        !f.endsWithIgnoreCase (".wav") || !referencedAssets.insert (f).second)
                    {
                        error = "Invalid or duplicate project filter reference.";
                        return false;
                    }
                    auto fi = data.find (f);
                    double rate;
                    if (fi == data.end () ||
                        !readWav (fi->second, rate, preview.design.impulseResponse, error) ||
                        rate != preview.design.sampleRate ||
                        preview.design.sampleRate != measurement->sampleRate ||
                        (preview.composedStages ? (preview.design.impulseResponse.empty () || preview.design.impulseResponse.size () > 65536) : preview.design.impulseResponse.size () != (size_t)x.settings.firLength))
                    {
                        if (error.isEmpty ())
                            error = "Invalid preview filter.";
                        return false;
                    }

                    if (!candidate.targetCurveInitialised)
                    {
                        error = "A valid project filter requires an editable target curve.";
                        return false;
                    }
                    std::vector<float> preparedMeasurement;
                    if (!prepareCorrectionInput (*measurement, preparedMeasurement, error))
                    {
                        error = "Could not reconstruct project filter diagnostics: " + error;
                        return false;
                    }
                    const auto persistedFilter = preview.design.impulseResponse;
                    const auto persistedSummary = preview.design.summary;
                    const auto persistedError = preview.design.error;
                    const auto persistedReferenceLevel = preview.design.referenceLevelDb;
                    auto rebuilt = preview.composedStages
                        ? rebuildRoomCorrectionStageDiagnostics (
                            preparedMeasurement, measurement->sampleRate, x.settings,
                            candidate.targetCurve, preview.appliedDelayMs, persistedFilter,
                            &candidate.microphoneCalibration)
                        : rebuildCorrectionDiagnosticsFromStoredFilter (
                        preparedMeasurement,
                        measurement->sampleRate,
                        x.settings,
                        candidate.targetCurve,
                        measurement->validatedDirectPeakSample,
                        preview.appliedDelayMs,
                        persistedFilter,
                        &candidate.microphoneCalibration);
                    if (!rebuilt.valid)
                    {
                        error = "Could not reconstruct project filter diagnostics: " +
                                rebuilt.error;
                        return false;
                    }
                    rebuilt.summary = persistedSummary;
                    rebuilt.error = persistedError;
                    rebuilt.referenceLevelDb = persistedReferenceLevel;
                    preview.design = std::move (rebuilt);
                }
                x.preview = std::move (preview);
            }
            candidate.designs.push_back (std::move (x));
        }
    }
    for (const auto &[path, ignored] : data)
    {
        juce::ignoreUnused (ignored);
        if (path != "manifest.json" && path != "workspace.json" &&
            referencedAssets.count (path) == 0)
        {
            error = "Project archive contains an unreferenced asset.";
            return false;
        }
    }
    snapshot = std::move (candidate);
    error.clear ();
    return true;
}
} // namespace xtc::persistence
