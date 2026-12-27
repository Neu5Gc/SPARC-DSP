// SPDX-License-Identifier: AGPL-3.0-only
#include "Brir/PersonalHrirProfile.h"
#include "Persistence/FormulaPresetSerializer.h"
#include "Persistence/HeadphonePresetLibrary.h"
#include "Persistence/RoutingPresetSerializer.h"
#include "Persistence/SparcProjectSerializer.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Persistence/XtcPresetSerializer.h"
#include "Spatialization/SpatialImpulseImport.h"

void checkLoaderBoundaries()
{
    using namespace xtc;
    using namespace persistence;
    int failures = 0;
    auto check = [&] (bool ok, const char* label)
    {
        if (!ok) { std::fprintf (stderr, "Unexpected result: %s\n", label); ++failures; }
    };
    XtcPreset xtcPreset;
    xtcPreset.name = "control";
    FormulaPreset formula;
    formula.name = "control";
    check (deserialiseXtcPresets (serialiseXtcPresets ({xtcPreset})).size() == 1, "XTC round trip");
    check (deserialiseFormulaPresets (serialiseFormulaPresets ({formula})).size() == 1, "formula round trip");
    for (const auto* token : {"null", "true", "\"bad\"", "[]", "{}", "1e999", "-1e999"})
    {
        const auto json = juce::String ("[{\"name\":\"test\",\"outputGainDb\":") + token + "}]";
        check (deserialiseXtcPresets (json).empty(), json.toRawUTF8());
        check (deserialiseFormulaPresets (json.replace ("outputGainDb", "baseBetaDb")).empty(), "formula gain");
    }
    for (const auto* token : {"0", "-1", "1.5", "1e100", "\"bad\""})
        check (deserialiseXtcPresets (juce::String ("[{\"name\":\"test\",\"filterLength\":") + token + "}]").empty(),
               "filter length");

    check (deserialiseXtcPresets (R"([{"name":"bad","residualCrossTargetBandsDb":[null]}])").empty(),
           "XTC bands");
    check (deserialiseFormulaPresets (R"([{"name":"bad","bandOffsetsDb":["x"]}])").empty(), "formula bands");
    xtcPreset.outputGainDb = std::numeric_limits<double>::infinity();
    formula.baseBetaDb = std::numeric_limits<double>::quiet_NaN();
    check (juce::JSON::parse (serialiseXtcPresets ({xtcPreset})).size() == 0, "invalid XTC export");
    check (juce::JSON::parse (serialiseFormulaPresets ({formula})).size() == 0, "invalid formula export");

    juce::TemporaryFile wav (".wav"), sofa (".sofa"), project (".sparcproj"), hp (".sparcheadphone");
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    juce::String error;
    spatial::SpatialPostEqSettings settings;
    measurements::RoomCorrectionWorkspace::Snapshot snapshot;
    auto system = std::make_unique<SystemPresetSnapshot>();
    for (auto json : {"{}", "null", "[1]", "[{\"name\":\"x\",\"state\":false}]", "[{\"state\":["})
        check (deserialiseRoutingPresets (json).empty(), "invalid routing");
    juce::Random random (2803);
    for (int n : {1, 4, 8, 16, 32, 64, 128, 512, 4096})
    {
        juce::MemoryBlock bytes ((size_t) n);
        random.fillBitsRandomly (bytes.getData(), bytes.getSize());
        for (auto* temp : {&wav, &sofa, &project})
            check (temp->getFile().replaceWithData (bytes.getData(), bytes.getSize()), "write fixture");
        check (!PersonalHrirProfile::loadSimpleFreeFieldSofa (sofa.getFile()), "invalid SOFA");
        check (!SparcProjectSerializer::loadRoomCorrectionWorkspace (project.getFile(), snapshot, error), "invalid room");
        check (!SystemPresetSerializer::load (project.getFile(), project.getFile().getParentDirectory(),
                                              *system, error, SystemPresetSerializer::AssetLifetime::staged), "invalid system");
        check (!spatial::impulse_batch_detail::validateFile (wav.getFile(), 2, formats, error, {}), "invalid WAV");
    }
    constexpr unsigned char hdf[] {0x89, 'H', 'D', 'F', 13, 10, 26, 10};
    check (sofa.getFile().replaceWithData (hdf, sizeof hdf), "write SOFA signature");
    check (!PersonalHrirProfile::loadSimpleFreeFieldSofa (sofa.getFile()), "truncated SOFA");
    for (const auto* text : {"{}", "[]", "null", "{\"format\":\"SPARC-headphone-preset-v1\",\"settings\":false}"})
    {
        check (hp.getFile().replaceWithText (text), "write headphone");
        check (!headphone_presets::load (hp.getFile(), settings, error), "invalid headphone");
    }
    juce::var document (new juce::DynamicObject());
    auto& preset = *document.getDynamicObject();
    preset.setProperty ("format", "SPARC-headphone-preset-v1");
    preset.setProperty ("settings", spatial::serialisePostEq ({}));
    preset.setProperty ("assets", juce::Array<juce::var>());
    check (hp.getFile().replaceWithText (juce::JSON::toString (document))
           && headphone_presets::load (hp.getFile(), settings, error), "headphone control");
    for (auto invalid : {"null", "[{}]", "[{\"slot\":-1}]", "[{\"slot\":5}]"})
    {
        preset.setProperty ("assets", juce::JSON::parse (invalid));
        check (hp.getFile().replaceWithText (juce::JSON::toString (document)), "write asset table");
        check (!headphone_presets::load (hp.getFile(), settings, error), "invalid asset table");
    }
    for (auto entry : {"workspace.json", "manifest.json", "../workspace.json"})
    {
        juce::ZipFile::Builder zip;
        for (const char* name : {"manifest.json", entry})
            zip.addEntry (new juce::MemoryInputStream ("{}", 2, false), 0, name, {});
        juce::MemoryOutputStream bytes;
        check (zip.writeToStream (bytes, nullptr)
               && project.getFile().replaceWithData (bytes.getData(), bytes.getDataSize()), "write archive");
        check (!SparcProjectSerializer::loadRoomCorrectionWorkspace (project.getFile(), snapshot, error), "invalid archive");
    }
    for (int rate : {1, 48000, 10000000})
        for (float sample : {0.25f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
        {
            juce::MemoryOutputStream data;
            data.write ("RIFF", 4); data.writeInt (36 + 512); data.write ("WAVEfmt ", 8);
            data.writeInt (16); data.writeShort (3); data.writeShort (2);
            data.writeInt (rate); data.writeInt (rate * 8); data.writeShort (8); data.writeShort (32);
            data.write ("data", 4); data.writeInt (512);
            for (int i = 0; i < 128; ++i) data.writeFloat (i == 127 ? sample : 0.f);
            check (wav.getFile().replaceWithData (data.getData(), data.getDataSize()), "write WAV");
            check (spatial::impulse_batch_detail::validateFile (wav.getFile(), 2, formats, error, {})
                   == (rate == 48000 && std::isfinite (sample)), "IR boundary");
        }
    if (failures) throw std::runtime_error ("Loader boundary failure");
}
