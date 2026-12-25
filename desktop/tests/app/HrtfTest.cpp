// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Spatial/SpatialGraphArchive.h"
#include "Spatialization/SparseDirectHrtf.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadSofaSource.h"
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <memory>

using namespace sparc::test;

namespace
{
using namespace xtc::spatial;

void writeResponse (const juce::File& file, int lag)
{
    juce::AudioBuffer<float> audio (2, 8192);
    audio.clear();
    for (int ear = 0; ear < 2; ++ear)
    {
        const int shift = ear == 0 ? -lag / 2 : lag / 2;
        const float level = shift > 0 ? 0.325f : 0.5f;
        audio.setSample (ear, 400 + shift, level);
        audio.setSample (ear, 1364 + shift, level * 0.1f);
    }

    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    const auto options = juce::AudioFormatWriterOptions{}.withSampleRate (48000).withNumChannels (2).withBitsPerSample (16);
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor (stream, options);
    check (writer && writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()), "Write measured BRIR fixture");
}

void checkDirections (const SparseDirectHrtf& field)
{
    const auto query = [&] (double azimuth, double elevation)
    {
        auto response = field.query (azimuth, elevation);
        check (bool (response), response.error.toStdString());
        for (const auto& ear : response.response.ears)
            check (! ear.empty() && std::all_of (ear.begin(), ear.end(), [] (float v) { return std::isfinite (v); }),
                   "Finite stereo response");
        return response;
    };

    const auto left = query (30, 0), right = query (-30, 0);
    check (left.itdSamples > 0 && right.itdSamples < 0, "Positive azimuth must give positive R minus L delay");
    const auto peak = [] (const auto& ear) { return std::max_element (ear.begin(), ear.end()) - ear.begin(); };
    check (peak (left.response.ears[1]) - peak (left.response.ears[0]) == 12, "Left ear must lead by 12 samples");
    check (left.response.ears[0] == right.response.ears[1] && left.response.ears[1] == right.response.ears[0],
           "Symmetric measurements must mirror the ears");
    check (query (0, 0).response.ears == query (360, 0).response.ears, "0/360 seam");
    for (const double elevation : { -90.0, 90.0 })
    {
        const auto a = query (0, elevation), b = query (123, elevation);
        for (size_t ear = 0; ear < 2; ++ear)
            for (size_t i = 0; i < a.response.ears[ear].size(); ++i)
                checkNear (a.response.ears[ear][i], b.response.ears[ear][i], 1.0e-6, "Pole response");
    }
}

void roundTrip (int policy)
{
    ScopedFolder folder;
    SpatialConfiguration c;
    c.enabled = c.projectWorkflow = c.rawBrirPlayback = c.fixedRmsGain = true;
    c.rendererMode = RendererMode::spatial;
    c.destination = RenderDestination::headphones;
    c.inputCount = 2;
    c.upmixMode = UpmixMode::routingOnly;
    c.speakerXtcEnabled = c.sharedModel = false;
    c.virtualLayout = LayoutKind::lrc;
    c.headphoneEtcTargetCsv.clear();
    c.continuousBrir = c.field.enabled = true;
    c.field.mode = 1;
    c.field.directPolicy = policy;
    c.explicitOutputRouting = c.roleManagedOutputs = true;
    c.spatialToVirtual = c.virtualToHardware = { { 0, 0, 1 }, { 1, 1, 1 } };
    for (const auto& direction : makeLayout (c.virtualLayout).channels)
    {
        const auto file = folder.path.getChildFile (direction.id + ".wav");
        writeResponse (file, direction.id == "FL" ? 12 : direction.id == "FR" ? -12 : 0);
        BrirAssignment entry;
        entry.channelId = direction.id;
        entry.stereoFile = file.getFullPathName();
        c.virtualBrirs.push_back (entry);
    }
    xtc::RoutingState routing;
    routing.outputChannels.resize (2);
    for (auto& output : routing.outputChannels) output.role = xtc::OutputRole::headphone;
    routing.outputChannels[0].speakerPosition = "HPL";
    routing.outputChannels[1].speakerPosition = "HPR";
    auto graph = designSpatialGraph (c, routing);
    check (graph && graph.trackedField && graph.trackedField->measuredDirect, "Design sparse Direct: " + graph.error.toStdString());
    if (policy == 0) checkDirections (*graph.trackedField->measuredDirect);

    juce::String error;
    const auto first = folder.path.getChildFile ("first.bin"), second = folder.path.getChildFile ("second.bin");
    if (! saveSpatialGraph (first, graph, error)) throw Failure ("Save: " + error.toStdString());
    SpatialGraphDesign restored;
    if (! loadSpatialGraph (first, restored, error)) throw Failure ("Reload: " + error.toStdString());
    check (restored.trackedField && restored.trackedField->measuredDirect
           && restored.configuration.field.directPolicy == policy
           && restored.referenceDelaySamples == graph.referenceDelaySamples, "Reload changed Direct policy or timing");
    const auto a = graph.trackedField->measuredDirect->query (17.5, 8);
    const auto b = restored.trackedField->measuredDirect->query (17.5, 8);
    check (a && b && a.response.ears == b.response.ears, "Reload changed the interpolated ear filters");
    if (! saveSpatialGraph (second, restored, error)) throw Failure ("Resave: " + error.toStdString());
    check (first.hasIdenticalContentTo (second), "Reload changed the archived graph");

    ++graph.referenceDelaySamples;
    check (! saveSpatialGraph (second, graph, error) && error.isNotEmpty() && first.hasIdenticalContentTo (second),
           "Reject mismatched timing without replacing the good archive");
    restored.configuration.continuousBrir = false;
    check (! saveSpatialGraph (second, restored, error) && error.isNotEmpty(), "Reject sparse Direct on a fixed route");
}

constexpr auto sofaName = "AizuEleWOF@48000.sofa";

juce::File copySofa (const juce::File& directory)
{
    check (directory.createDirectory().wasOk(), "Create SOFA directory");
    const auto copy = directory.getChildFile (sofaName);
    check (juce::File::getCurrentWorkingDirectory().getChildFile (sofaName).copyFileTo (copy), "Copy desktop SOFA");
    return copy;
}

void unicodeSofa()
{
    ScopedFolder folder;
    const auto plain = juce::File::getCurrentWorkingDirectory();
    const auto unicode = folder.path.getChildFile (juce::String::fromUTF8 ("청취실 Café"));
    const auto copy = copySofa (unicode);
    const auto original = xtc::shared_dummy_head::loadBuiltInSofaSource (plain, plain);
    const auto loaded = xtc::shared_dummy_head::loadBuiltInSofaSource (unicode, unicode);
    check (original && loaded, "Read SOFA: " + (original.error + loaded.error).toStdString());
    check (original.source->sourceFile == plain.getChildFile (sofaName) && loaded.source->sourceFile == copy,
           "Expected the requested SOFA in each folder");
    check (original.source->auditedPeakAligned && loaded.source->auditedPeakAligned
           && juce::SHA256 (original.source->sourceFile) == juce::SHA256 (copy), "Reviewed SOFA digest");
    const auto& rings = loaded.source->responsesByElevationAndAzimuthDeg;
    check (rings.size() == 3 && loaded.source->sampleRate == 48000, "Reviewed SOFA rings and sample rate");
    for (const int elevation : { -30, 0, 30 })
    {
        const auto& reference = original.source->responsesByElevationAndAzimuthDeg.at (elevation);
        check (reference.size() == 72 && rings.at (elevation).size() == reference.size(), "Complete SOFA ring");
        for (const auto& [angle, expected] : reference)
        {
            const auto& actual = rings.at (elevation).at (angle);
            check (actual.leftEar == expected.leftEar && actual.rightEar == expected.rightEar
                   && actual.leftDelaySeconds == expected.leftDelaySeconds && actual.rightDelaySeconds == expected.rightDelaySeconds,
                   "SOFA ear data changed on the Unicode path");
        }
    }
}

void sofaErrors()
{
    ScopedFolder folder;
    const auto file = folder.path.getChildFile (sofaName);
    check (file.create().wasOk(), "Create empty SOFA");
    const auto load = [&] { return xtc::shared_dummy_head::loadBuiltInSofaSource (folder.path, folder.path); };
    const auto empty = load();
    check (file.appendData ("bad SOFA", 8), "Write malformed SOFA");
    const auto malformed = load();
    check (! empty && ! malformed && empty.error.isNotEmpty() && malformed.error.isNotEmpty()
           && empty.error != malformed.error, "Distinguish an empty read from a malformed SOFA");
}

void boundedSofa()
{
    ScopedFolder folder;
    const auto file = copySofa (folder.path);
    {
        juce::FileOutputStream stream (file);
        check (stream.openedOk() && stream.setPosition (16 * 1024 * 1024) && stream.writeByte (0), "Pad SOFA fixture");
    }
    const auto loaded = xtc::shared_dummy_head::loadBuiltInSofaSource (folder.path, folder.path);
    check (! loaded && loaded.error.isNotEmpty(), "Reject an oversized SOFA even with a valid prefix");
}

void packagedSofa()
{
    ScopedFolder folder;
    const auto working = folder.path.getChildFile ("A-working");
    const auto exe = folder.path.getChildFile ("Z-package/Contents/MacOS");
    check (exe.createDirectory().wasOk(), "Create executable folder");
   #if JUCE_MAC
    const auto packaged = copySofa (exe.getSiblingFile ("Resources"));
   #else
    const auto packaged = copySofa (exe);
   #endif
    const auto other = copySofa (working);
    check (other.appendData ("\0", 1), "Change working copy digest");
    const auto fallback = xtc::shared_dummy_head::loadBuiltInSofaSource (folder.path, working);
    check (fallback && ! fallback.source->auditedPeakAligned && fallback.source->sourceFile == other,
           "Keep the structurally valid development fallback when no package is present");
    const auto loaded = xtc::shared_dummy_head::loadBuiltInSofaSource (exe, working);
    check (loaded && loaded.source->auditedPeakAligned && loaded.source->sourceFile == packaged,
           "Working copy shadowed the packaged SOFA");
}

const Suite suite { "hrtf", {
    { "unicode-sofa", unicodeSofa },
    { "sofa-errors", sofaErrors },
    { "bounded-sofa", boundedSofa },
    { "packaged-sofa", packagedSofa },
    { "short-direct", [] { roundTrip (0); } },
    { "frequency-direct", [] { roundTrip (1); } }
} };
}
