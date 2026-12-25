#include "RendererPreset.h"
#include <juce_cryptography/juce_cryptography.h>
#include <set>

namespace xtc::spatial
{
RendererPackage loadRendererPackage(const juce::File& file, const std::function<bool()>& cancelled)
{
    RendererPackage result; result.manifest = file;
    auto fail = [&](juce::String error) { result.error = std::move(error); result.presets.clear(); return result; };
    if (!file.existsAsFile() || file.getSize() > 1024 * 1024)
        return fail("Renderer package is missing or exceeds 1 MiB.");
    juce::MemoryBlock bytes;
    if (!file.loadFileAsData(bytes)) return fail("Cannot read renderer package.");
    result.hash = juce::SHA256(bytes).toHexString();
    const auto json = juce::JSON::parse(juce::String::fromUTF8(static_cast<const char*>(bytes.getData()), (int)bytes.getSize()));
    if (json["schema"].toString() != "sparc-native-renderer-v1" || (int)json["sample_rate"] != 48000
        || json["coordinates"].toString() != "listener-x-front-y-left-z-up")
        return fail("Unsupported renderer package schema/rate/coordinates.");
    const auto* candidates = json["candidates"].getArray();
    if (!candidates || candidates->isEmpty() || candidates->size() > 32)
        return fail("Renderer package must contain 1..32 candidates.");
    result.title = json["title"].toString(); result.provenance = json["provenance"].toString();
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    const auto catalogue = channelCatalogue();
    std::set<juce::String> ids;
    juce::int64 totalBytes = 0;
    for (const auto& item : *candidates)
    {
        RendererPreset preset;
        preset.id = item["id"].toString(); preset.label = item["label"].toString();
        preset.description = item["description"].toString();
        if (preset.id.isEmpty() || preset.id.length() > 80 || preset.label.isEmpty() || !ids.insert(preset.id).second)
            return fail("Missing/duplicate renderer candidate identity.");
        const auto* responses = item["responses"].getArray();
        if (!responses || responses->isEmpty() || responses->size() > 32)
            return fail("Candidate must contain 1..32 stereo responses.");
        std::set<std::string> channels;
        for (const auto& entry : *responses)
        {
            if (cancelled && cancelled()) return fail("Renderer package load cancelled.");
            const auto id = entry["channel"].toString().toStdString();
            const auto channel = findChannel(catalogue, id);
            if (channel < 0 || catalogue.channels[(size_t)channel].isLfe || !channels.insert(id).second)
                return fail("Unknown/duplicate renderer direction: " + juce::String(id));
            const auto relative = entry["path"].toString();
            if (relative.isEmpty() || juce::File::isAbsolutePath(relative) || relative.contains(":")
                || juce::StringArray::fromTokens(relative.replaceCharacter('\\','/'), "/", "").contains(".."))
                return fail("Response paths must remain inside the package.");
            const auto wav = file.getParentDirectory().getChildFile(relative);
            if (!wav.isAChildOf(file.getParentDirectory()) || !wav.existsAsFile() || wav.getSize() > 2 * 1024 * 1024
                || (totalBytes += wav.getSize()) > 128 * 1024 * 1024)
                return fail("Response file is missing or exceeds package bounds.");
            // Validate exactly the bytes decoded below, without a hash/read race.
            juce::MemoryBlock pcm;
            if (!wav.loadFileAsData(pcm) || juce::SHA256(pcm).toHexString() != entry["sha256"].toString())
                return fail("Response hash mismatch: " + juce::String(id));
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(
                std::make_unique<juce::MemoryInputStream>(pcm, false)));
            if (!reader || reader->sampleRate != 48000 || reader->numChannels != 2 || !reader->usesFloatingPointData
                || reader->bitsPerSample != 32 || reader->lengthInSamples < 64 || reader->lengthInSamples > 131072
                || reader->lengthInSamples != (int)entry["frames"])
                return fail("Expected 48 kHz Float32 stereo, 64..131072 samples: " + juce::String(id));
            juce::AudioBuffer<float> buffer(2, (int)reader->lengthInSamples);
            if (!reader->read(&buffer, 0, buffer.getNumSamples(), 0, true, true)) return fail("Could not decode response.");
            double energy = 0;
            for (int ear = 0; ear < 2; ++ear)
                for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
                {
                    const auto value = buffer.getSample(ear, sample);
                    if (!std::isfinite(value)) return fail("Non-finite response sample.");
                    energy += (double)value * value;
                }
            if (energy <= 1.0e-24) return fail("Silent response: " + juce::String(id));
            preset.taps = std::max(preset.taps, buffer.getNumSamples());
            BrirAssignment a; a.channelId = id; a.stereoFile = wav.getFullPathName();
            a.stereoSha256 = entry["sha256"].toString();
            preset.responses.push_back(std::move(a));
        }
        result.presets.push_back(std::move(preset));
    }
    return result;
}

bool configureRendererPreset(const SpatialConfiguration& original, const RendererPreset& preset,
    RendererInput input, const std::string& objectDirection, bool retainHeadphoneEq,
    SpatialConfiguration& result, juce::String& error)
{
    auto fail = [&](juce::String reason) { error = std::move(reason); return false; };
    if (preset.responses.empty() || preset.taps < 64 || preset.taps > 131072) return fail("Invalid renderer preset.");
    auto next = original;
    if (input == RendererInput::stereoBed || input == RendererInput::monoObject)
    {
        if (input == RendererInput::stereoBed && original.inputCount < 2) return fail("Stereo BED requires two active input channels.");
        next.upmixMode = UpmixMode::routingOnly; next.upmixBypassed = false;
        next.virtualLayout = input == RendererInput::stereoBed ? LayoutKind::stereo : LayoutKind::combined;
        next.matrix.clear();
        if (input == RendererInput::stereoBed) next.matrix = {{0, "FL", 1.0f}, {1, "FR", 1.0f}};
        else
        {
            const auto layout = makeLayout(next.virtualLayout); const int at = findChannel(layout, objectDirection);
            if (at < 0 || layout.channels[(size_t)at].isLfe) return fail("Choose a supported object direction.");
            next.matrix = {{0, objectDirection, 1.0f}};
        }
        next.scene.sources.clear();
        if(input==RendererInput::stereoBed)next.scene.sources=pcmScene(2,false);
        else {const auto catalogue=channelCatalogue();const auto& d=catalogue.channels[(size_t)findChannel(catalogue,objectDirection)];next.scene.sources.push_back({"Object 1",0,SceneSourceKind::object,{d.azimuthDegrees,d.elevationDegrees,1},1,0});}
    }
    else if (input != RendererInput::existing) return fail("Unknown input mapping policy.");
    const auto layout = makeLayout(next.virtualLayout);
    if (next.upmixMode != UpmixMode::bypass && !next.upmixBypassed)
    {
        const int inputs = usesUpmixPlugin(next) ? next.pluginOutputChannels : next.inputCount;
        if (std::none_of(next.matrix.begin(), next.matrix.end(), [&](const auto& cell)
            { return cell.input >= 0 && cell.input < inputs && cell.gain != 0 && findChannel(layout, cell.destinationId) >= 0; }))
            return fail("No input reaches the renderer. Choose stereo BED, mono object, or edit input mapping.");
    }
    // Identity BED target: no intermediate 7.1/7.1.4 downmix before these FIRs.
    for (const auto& channel : layout.channels)
        if (!channel.isLfe && std::none_of(preset.responses.begin(), preset.responses.end(),
            [&](const auto& response) { return response.channelId == channel.id; }))
            return fail("Package does not cover input direction: " + juce::String(channel.id));
    if (next.destination == RenderDestination::speakers) next.speakerSharedModel = next.sharedModel;
    next.enabled = true; next.rawBrirPlayback = true; next.projectWorkflow=true; next.destination = RenderDestination::headphones;
    next.field.enabled=true;next.field.mode=0;next.continuousBrir=false; // Package already contains its full field.
    next.sharedModel = false; // Explicit imported FIR bank, including synthesized candidates.
    next.listeningLayout = next.virtualLayout; next.secondaryListeningLayout.reset();
    next.virtualBrirs = preset.responses;
    next.measuredYawPoses.clear();
    next.brirPlaybackTaps = 8192;
    while (next.brirPlaybackTaps < preset.taps) next.brirPlaybackTaps *= 2;
    next.brirPreparation.binauralMimo = next.brirPreparation.bassEnabled = next.brirPreparation.alignDirectSound = false;
    next.correctionMode = 0; // A prepared comparison already contains its source correction.
    next.filterLatency.mode = 0; next.headphoneRoom.mode = 0; next.headphoneRoom.decayEnabled = false;
    next.spatialAutoGain = false; next.spatialGainTrimDb = 0;
    next.rawHeadphoneEqEnabled = retainHeadphoneEq && original.rawHeadphoneEqEnabled;
    SpatialConfiguration validated; juce::String why;
    if (!deserialise(serialise(next), validated, why)) return fail(why);
    result = std::move(next); error.clear(); return true;
}
}
