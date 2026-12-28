#include "HybridArtifact.h"
#include "AutoRoomCalibrator.h"
#include "RoomSite.h"
#include "../Persistence/LowbandMimoSerializer.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
namespace xtc::mimo::native
{
juce::MemoryBlock encodeArtifact(const juce::var &, const juce::MemoryBlock &);
}
namespace xtc::room
{
juce::var designHybrid(const juce::File &wav, const juce::File &directory, bool active)
{
    using namespace juce;
    using Cal = AutoRoomCalibrator;
    MemoryBlock bytes;
    if (wav.getSize() > 8 * 1024 * 1024 || !wav.loadFileAsData(bytes))
        throw std::runtime_error("Cannot read measurement WAV.");
    WavAudioFormat format;
    std::unique_ptr<AudioFormatReader> reader(format.createReaderFor(new MemoryInputStream(bytes, false), true));
    AudioBuffer<float> ir(28, 48000);
    if (!reader || reader->sampleRate != 48000 || reader->numChannels != 28 || reader->lengthInSamples != 48000 ||
        !reader->read(ir.getArrayOfWritePointers(), 28, 0, 48000))
        throw std::runtime_error(
            "Expected 48 kHz, 28 channels, 48000 frames (3 L/R pairs + Omni, each FL FR SUB1 SUB2).");
    Cal::HybridResult result;
    const auto status = Cal::solveHybrid(ir.getArrayOfReadPointers(), 28, 48000, active, result);
    if (status != Cal::Status::ok)
        throw std::runtime_error(status == Cal::Status::excessCancellation
                                     ? "Seat peak or pre-ringing limit exceeded."
                                     : "Check onset, level, decay mode and Omni reference.");
    auto meta = JSON::parse(R"({
      "format":"sparc.mimo.native.v1","payload_endian":"little","backend":"fir","sample_rate":48000,
      "input_ids":["FL","FR"],"output_ids":["FL","FR","SUB1","SUB2"],"primary_outputs":[0,1],
      "reference_delay_samples":0,"declared_new_buffer_samples":256,"maximum_additional_samples":720,
      "contains_direct_eq":true,"contains_lowband_mimo":true,"reference_baked_in":true,"makeup_gain_db":0,
      "status":"offline_validated_pending_physical_acceptance","origin_kind":"hybrid_room","stage_id":"room.hybrid.v1",
      "offline_qualified":true,"timing_qualified":true,"generator_settings":{"design_domain":"physical"},
      "payload_layout":"output-input-tap-f32le"
    })");
    auto &obj = *meta.getDynamicObject();
    const auto &p = result.plan;
    obj.setProperty("fir_length", Cal::HybridResult::taps);
    obj.setProperty("path_delays_samples", Array<var>{0, 0, 0, 0, 0, 0, p.delay, p.delay});
    obj.setProperty("source_package_sha256", SHA256(bytes).toHexString());
    Array<var> sites;
    for (unsigned i = 0; i < 7; i++)
    {
        auto site = measurementSite(i);
        var row(new DynamicObject);
        row.getDynamicObject()->setProperty("seat", int(site.seat));
        row.getDynamicObject()->setProperty("capture", int(site.capture));
        row.getDynamicObject()->setProperty("sensor", site.sensor == Site::left    ? "left"
                                                      : site.sensor == Site::right ? "right"
                                                                                   : "omni");
        sites.add(row);
    }
    obj.setProperty("sites", sites);
    obj.setProperty("support_enabled", active);
    obj.setProperty("crossover_hz", p.hz);
    obj.setProperty("sub2_fraction", p.split);
    obj.setProperty("sub2_sign", p.sign);
    obj.setProperty("mode_hz", result.modeHz);
    obj.setProperty("pre_db", result.preDb);
    obj.setProperty("omni_before", result.omniBefore);
    obj.setProperty("omni_after", result.omniAfter);
    // solveHybrid returns ok only after checking the actual quantized paths.
    var checks(new DynamicObject);
    for (auto key : {"solver", "realized_drive_grid", "numeric", "direct_gain_limits", "direct_acoustic_target",
                     "acoustic_target", "measured_multipoint_qualification", "realized_seat_protection"})
        checks.getDynamicObject()->setProperty(key, true);
    obj.setProperty("gates", checks);
    auto encoded =
        mimo::native::encodeArtifact(meta, MemoryBlock(result.fir.data(), result.fir.size() * sizeof(float)));
    String error;
    std::shared_ptr<const LowbandMimoArtifact> decoded;
    if (!decodeLowbandMimoArtifact(encoded.getData(), encoded.getSize(), decoded, error) ||
        decoded->fir != result.fir)
        throw std::runtime_error("Hybrid FIR round trip failed.");
    auto file = directory.getChildFile("hybrid.sparcmimo");
    if (directory.createDirectory().failed() || !file.replaceWithData(encoded.getData(), encoded.getSize()))
        throw std::runtime_error("Cannot save hybrid FIR.");
    obj.setProperty("artifact", file.getFullPathName());
    obj.setProperty("sha256", SHA256(encoded).toHexString());
    obj.setProperty("eligible", true);
    return meta;
}
} // namespace xtc::room
