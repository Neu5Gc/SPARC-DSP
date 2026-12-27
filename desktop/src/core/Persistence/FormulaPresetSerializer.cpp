#include "PresetNumbers.h"
#include "FormulaPresetSerializer.h"

namespace xtc::persistence
{
namespace
{
bool validFormulaNumbers (const juce::DynamicObject& object)
{
    return detail::validPresetNumbers (object,
        { "baseBetaDb", "amplitudeFreedom", "designFdwCycles", "xtcLowCutoffHz", "xtcHighCutoffHz",
          "relativePeakCeilingDb" },
        { "xtcLowSlopeDbPerOct", "xtcHighSlopeDbPerOct" },
        "bandOffsetsDb");
}

juce::String serialiseBandOffsets (const std::vector<double>& offsets)
{
    juce::Array<juce::var> bandArray;

    for (const auto offset : offsets)
        bandArray.add (offset);

    return juce::JSON::toString (juce::var (bandArray));
}

std::vector<double> deserialiseBandOffsets (const juce::String& json)
{
    std::vector<double> offsets;

    if (json.isEmpty())
        return offsets;

    const auto parsed = juce::JSON::parse (json);

    if (const auto* array = parsed.getArray())
    {
        offsets.reserve ((size_t) array->size());

        for (const auto& value : *array)
            offsets.push_back ((double) value);
    }

    return offsets;
}
}

juce::String serialiseFormulaPresets (const std::vector<FormulaPreset>& presets)
{
    juce::Array<juce::var> presetArray;

    for (const auto& preset : presets)
    {
        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("name", preset.name);
        object->setProperty ("expression", preset.expression);
        object->setProperty ("baseBetaDb", preset.baseBetaDb);
        object->setProperty ("amplitudeFreedom", preset.amplitudeFreedom);
        object->setProperty ("bandOffsetsDb", juce::JSON::parse (serialiseBandOffsets (preset.bandOffsetsDb)));
        object->setProperty ("designFdwEnabled", preset.designFdwEnabled);
        object->setProperty ("designFdwCycles", preset.designFdwCycles);
        object->setProperty ("xtcLowCutoffHz", preset.xtcLowCutoffHz);
        object->setProperty ("xtcLowSlopeDbPerOct", preset.xtcLowSlopeDbPerOct);
        object->setProperty ("xtcHighCutoffHz", preset.xtcHighCutoffHz);
        object->setProperty ("xtcHighSlopeDbPerOct", preset.xtcHighSlopeDbPerOct);
        object->setProperty ("relativePeakCeilingEnabled", preset.relativePeakCeilingEnabled);
        object->setProperty ("relativePeakCeilingDb", preset.relativePeakCeilingDb);
        if (validFormulaNumbers (*object))
            presetArray.add (juce::var (object.release()));
    }

    return juce::JSON::toString (juce::var (presetArray));
}

std::vector<FormulaPreset> deserialiseFormulaPresets (const juce::String& json)
{
    std::vector<FormulaPreset> presets;

    if (json.isEmpty())
        return presets;

    const auto parsed = juce::JSON::parse (json);

    if (const auto* array = parsed.getArray())
    {
        presets.reserve ((size_t) array->size());

        for (const auto& entry : *array)
        {
            if (auto* object = entry.getDynamicObject())
            {
                if (!validFormulaNumbers (*object)) continue;
                FormulaPreset preset;
                preset.name = object->getProperty ("name").toString().trim();
                preset.expression = object->getProperty ("expression").toString();
                preset.baseBetaDb = object->hasProperty ("baseBetaDb") ? (double) object->getProperty ("baseBetaDb")
                                                                       : preset.baseBetaDb;
                preset.amplitudeFreedom = object->hasProperty ("amplitudeFreedom") ? (double) object->getProperty ("amplitudeFreedom")
                                                                                   : preset.amplitudeFreedom;

                if (object->hasProperty ("bandOffsetsDb"))
                    preset.bandOffsetsDb = deserialiseBandOffsets (juce::JSON::toString (object->getProperty ("bandOffsetsDb")));

                preset.designFdwEnabled = object->hasProperty ("designFdwEnabled") ? (bool) object->getProperty ("designFdwEnabled")
                                                                                   : preset.designFdwEnabled;
                preset.designFdwCycles = object->hasProperty ("designFdwCycles") ? (double) object->getProperty ("designFdwCycles")
                                                                                 : preset.designFdwCycles;
                preset.xtcLowCutoffHz = object->hasProperty ("xtcLowCutoffHz") ? (double) object->getProperty ("xtcLowCutoffHz") : preset.xtcLowCutoffHz;
                preset.xtcLowSlopeDbPerOct = object->hasProperty ("xtcLowSlopeDbPerOct") ? (int) object->getProperty ("xtcLowSlopeDbPerOct") : preset.xtcLowSlopeDbPerOct;
                preset.xtcHighCutoffHz = object->hasProperty ("xtcHighCutoffHz") ? (double) object->getProperty ("xtcHighCutoffHz") : preset.xtcHighCutoffHz;
                preset.xtcHighSlopeDbPerOct = object->hasProperty ("xtcHighSlopeDbPerOct") ? (int) object->getProperty ("xtcHighSlopeDbPerOct") : preset.xtcHighSlopeDbPerOct;
                preset.relativePeakCeilingEnabled = object->hasProperty ("relativePeakCeilingEnabled") ? (bool) object->getProperty ("relativePeakCeilingEnabled")
                                                                                                      : preset.relativePeakCeilingEnabled;
                preset.relativePeakCeilingDb = object->hasProperty ("relativePeakCeilingDb") ? (double) object->getProperty ("relativePeakCeilingDb")
                                                                                            : preset.relativePeakCeilingDb;

                if (preset.name.isNotEmpty())
                    presets.push_back (std::move (preset));
            }
        }
    }

    return presets;
}
} // namespace xtc::persistence
