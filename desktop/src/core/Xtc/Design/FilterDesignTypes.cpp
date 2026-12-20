#include "FilterDesignTypes.h"
#include "XtcFilterWavExport.h"

namespace xtc
{
namespace
{
void hashBytes (std::uint64_t& hash, const void* data, size_t size) noexcept
{
    static constexpr std::uint64_t prime = 1099511628211ull;
    const auto* bytes = static_cast<const std::uint8_t*> (data);

    for (size_t index = 0; index < size; ++index)
    {
        hash ^= bytes[index];
        hash *= prime;
    }
}

template <typename Value>
void hashValue (std::uint64_t& hash, const Value& value) noexcept
{
    hashBytes (hash, &value, sizeof (Value));
}
} // namespace

bool DesignedFilterSet::saveToWavFile (const juce::File& target, juce::String& error) const
{
    return exportXtcFilterWav (target, *this, error);
}

std::uint64_t computeDesignedFilterFingerprint (const DesignedFilterSet& filters) noexcept
{
    std::uint64_t hash = 1469598103934665603ull;

    const auto variant = (int) filters.staticVariant;
    hashValue (hash, variant);
    hashValue (hash, filters.sampleRate);
    hashValue (hash, filters.fftSize);
    hashValue (hash, filters.filterLength);
    hashValue (hash, filters.matrixFilterLength);
    hashValue (hash, filters.designDelaySamples);
    hashValue (hash, filters.matrixLatencySamples);
    hashValue (hash, filters.outputTrimLinear);
    if(filters.generatorSettings.monoCorrection!=generation::MonoCorrectionMode::off)
    {
        const auto quality=filters.generatorSettings.monoQuality;
        const int version=quality==generation::MonoCorrectionQuality::legacy?5:6;
        hashValue(hash,version);hashValue(hash,filters.generatorSettings.monoCorrection);hashValue(hash,filters.generatorSettings.monoLatencyBudgetMs);
        if(quality!=generation::MonoCorrectionQuality::legacy)hashValue(hash,quality);
    }
    if(filters.generatorSettings.centreAmount>0)
    {hashValue(hash,filters.generatorSettings.centreAmount);hashValue(hash,(int)filters.generatorSettings.centreMode);const int version=4;hashValue(hash,version);}

    for (const auto& impulse : filters.impulseResponses)
    {
        const auto size = (std::uint64_t) impulse.size();
        hashValue (hash, size);
        if (! impulse.empty())
            hashBytes (hash, impulse.data(), impulse.size() * sizeof (float));
    }

    return hash;
}

juce::String formatDesignedFilterFingerprint (std::uint64_t value)
{
    const auto high = juce::String::toHexString ((int) ((value >> 32) & 0xffffffffull)).paddedLeft ('0', 8);
    const auto low = juce::String::toHexString ((int) (value & 0xffffffffull)).paddedLeft ('0', 8);
    return high + low;
}
} // namespace xtc
