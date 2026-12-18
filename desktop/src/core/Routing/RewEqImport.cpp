#include "RewEqImport.h"
#include <charconv>
#include <cmath>
#include <limits>
#include <optional>

namespace xtc
{
namespace
{
constexpr size_t maxTextBytes = 256 * 1024;
constexpr double eqSampleRate = 48000.0;
bool readNumber (juce::String text, double& value)
{
    if (text.startsWithChar('+')) text = text.substring(1);
    auto bytes = text.toStdString();
    auto result = std::from_chars (bytes.data(), bytes.data() + bytes.size(), value);
    return result.ec == std::errc{} && result.ptr == bytes.data() + bytes.size() && std::isfinite(value);
}
juce::String precise (double value)
{
    char text[64] {};
    auto end = std::to_chars (text, text + sizeof text, value, std::chars_format::general,
                              std::numeric_limits<double>::max_digits10);
    return end.ec == std::errc{} ? juce::String::fromUTF8(text, (int)(end.ptr - text)) : juce::String{};
}
bool header (const juce::String& line)
{
    for (auto prefix : { "Filter Settings file", "Room EQ V", "Equaliser:", "Equalizer:", "Dated:",
                         "Notes:", "Measurement:", "Target level:", "Created:" })
        if (line.startsWithIgnoreCase(prefix)) return true;
    return false;
}
juce::String typeToken (PeqBandType type)
{
    switch(type)
    {
        case PeqBandType::bell: return "PK";
        case PeqBandType::lowShelf: return "LSC";
        case PeqBandType::highShelf: return "HSC";
        case PeqBandType::notch: return "NO";
        case PeqBandType::highPass: return "HPQ";
        case PeqBandType::lowPass: return "LPQ";
    }
    return "UNSUPPORTED";
}
}

RewEqImportResult importRewEqText (const juce::String& text)
{
    RewEqImportResult result;
    result.config.peqBands.clear();
    auto reject = [&] (int line, juce::String message)
    {
        result.success = false;
        result.error = "Line " + juce::String(line) + ": " + message;
        result.config = {}; result.importedBandCount = 0; result.importedPreamp = false;
        return result;
    };
    if (text.getNumBytesAsUTF8() > maxTextBytes) return reject(1, "EQ text exceeds 256 KB.");
    const auto lines = juce::StringArray::fromLines(text);
    if (lines.size() > 4096) return reject(1, "EQ text has too many lines.");
    int lineNumber = 0;
    for (auto line : lines)
    {
        ++lineNumber;
        line = line.trimCharactersAtStart(juce::String::charToString(0xfeff)).upToFirstOccurrenceOf("#", false, false).trim();
        if (line.isEmpty() || header(line)) continue;
        if (line.length() > 2048) return reject(lineNumber, "EQ line is too long.");
        const auto colon = line.indexOfChar(':');
        if (colon < 0) return reject(lineNumber, "Expected a Filter or Preamp command.");
        const auto command = line.substring(0, colon).trim().toUpperCase();
        juce::StringArray tokens;
        tokens.addTokens(line.substring(colon + 1), " \t", "");
        tokens.removeEmptyStrings();
        if (command == "PREAMP")
        {
            double gain{};
            if (tokens.size() != 2 || !tokens[1].equalsIgnoreCase("dB") || !readNumber(tokens[0], gain))
                return reject(lineNumber, "Expected Preamp: <number> dB.");
            result.config.gainDb += gain;
            if (!std::isfinite(result.config.gainDb) || result.config.gainDb < -120.0 || result.config.gainDb > 24.0)
                return reject(lineNumber, "Combined preamp must be between -120 and +24 dB.");
            result.importedPreamp = true;
            continue;
        }
        if (!command.startsWith("FILTER")) return reject(lineNumber, "Unsupported command '" + command + "'; import one EQ without routing, expressions or includes.");
        const auto number = command.substring(6).trim();
        if (number.isNotEmpty() && !number.containsOnly("0123456789")) return reject(lineNumber, "Invalid filter number.");
        if (tokens.size() < 2 || (!tokens[0].equalsIgnoreCase("ON") && !tokens[0].equalsIgnoreCase("OFF")))
            return reject(lineNumber, "Filter must start with ON or OFF and a supported type.");
        if (result.config.peqBands.size() >= maximumPeqBandCount)
            return reject(lineNumber, "EQ exceeds the " + juce::String((int)maximumPeqBandCount) + " band limit; no filters were imported.");
        PeqBandConfig band;
        band.enabled = tokens[0].equalsIgnoreCase("ON");
        const auto type = tokens[1].toUpperCase();
        if (type == "NONE" && tokens.size() == 2)
        {
            band.enabled = false;
            result.config.peqBands.push_back(band);
            continue;
        }
        if (type == "PK" || type == "PEQ") band.type = PeqBandType::bell;
        else if (type == "LS" || type == "LSC" || type == "LSQ") band.type = PeqBandType::lowShelf;
        else if (type == "HS" || type == "HSC" || type == "HSQ") band.type = PeqBandType::highShelf;
        else if (type == "HP" || type == "HPQ") band.type = PeqBandType::highPass;
        else if (type == "LP" || type == "LPQ") band.type = PeqBandType::lowPass;
        else if (type == "NO") band.type = PeqBandType::notch;
        else return reject(lineNumber, "Unsupported filter type '" + type + "'; no filters were imported.");
        std::optional<double> frequency, gain, q, bandwidth;
        int i = 2;
        while (i < tokens.size())
        {
            const auto field = tokens[i++].toUpperCase();
            if (field == "BW")
            {
                if (i >= tokens.size() || !tokens[i++].equalsIgnoreCase("Oct"))
                    return reject(lineNumber, "Bandwidth must use BW Oct <number>.");
            }
            double value{};
            if (i >= tokens.size() || !readNumber(tokens[i++], value)) return reject(lineNumber, "Invalid numeric value after " + field + ".");
            if (field == "FC")
            {
                if (frequency || i >= tokens.size() || !tokens[i++].equalsIgnoreCase("Hz")) return reject(lineNumber, "Expected one Fc <number> Hz.");
                frequency = value;
            }
            else if (field == "GAIN")
            {
                if (gain || i >= tokens.size() || !tokens[i++].equalsIgnoreCase("dB")) return reject(lineNumber, "Expected one Gain <number> dB.");
                gain = value;
            }
            else if (field == "Q") { if(q || bandwidth) return reject(lineNumber,"Specify Q or bandwidth once."); q=value; }
            else if (field == "BW") { if(q || bandwidth) return reject(lineNumber,"Specify Q or bandwidth once."); bandwidth=value; }
            else return reject(lineNumber, "Unsupported filter parameter '" + field + "'.");
        }
        if (!frequency || *frequency < 10.0 || *frequency > 20000.0) return reject(lineNumber, "Frequency must be between 10 and 20000 Hz.");
        const bool usesGain = band.type == PeqBandType::bell || band.type == PeqBandType::lowShelf || band.type == PeqBandType::highShelf;
        if (usesGain && !gain) return reject(lineNumber, "This filter requires Gain.");
        if (!usesGain && gain && *gain != 0.0) return reject(lineNumber, "This filter does not apply gain.");
        if (gain && (*gain < -120.0 || *gain > 24.0)) return reject(lineNumber, "Gain must be between -120 and +24 dB.");
        if (bandwidth)
        {
            if (band.type != PeqBandType::bell && band.type != PeqBandType::notch)
                return reject(lineNumber, "Use explicit Q for this filter type.");
            if (*bandwidth <= 0.0 || *bandwidth > 16.0) return reject(lineNumber, "Bandwidth must be positive and at most 16 octaves.");
            const auto omega = juce::MathConstants<double>::twoPi * *frequency / eqSampleRate;
            q = 1.0 / (2.0 * std::sinh(std::log(2.0) * 0.5 * *bandwidth * omega / std::sin(omega)));
        }
        if (!q && (band.type == PeqBandType::bell || band.type == PeqBandType::notch))
            return reject(lineNumber, "This filter requires an explicit Q or bandwidth.");
        band.q = q.value_or(juce::MathConstants<double>::sqrt2 / 2.0);
        if (!std::isfinite(band.q) || band.q < 0.1 || band.q > 100.0) return reject(lineNumber, "Q must be between 0.1 and 100.");
        band.frequencyHz = *frequency;
        band.gainDb = gain.value_or(0.0);
        result.config.peqBands.push_back(band);
    }
    if (result.config.peqBands.empty() && !result.importedPreamp) return reject(1,"No Filter or Preamp commands were found.");
    result.importedBandCount = (int) result.config.peqBands.size();
    result.success = true;
    return result;
}

RewEqImportResult importRewEqFile (const juce::File& file)
{
    if (!file.existsAsFile()) return { false, "The selected EQ file does not exist.", {}, 0, false };
    if (file.getSize() > (juce::int64) maxTextBytes) return { false, "EQ text exceeds 256 KB.", {}, 0, false };
    return importRewEqText(file.loadFileAsString());
}

juce::String exportPeqText (const ChannelDspConfig& config)
{
    juce::String text = "# SPARC DSP PEQ - REW Generic / Equalizer APO\nPreamp: " + precise(config.gainDb) + " dB\n";
    for (size_t i=0; i<config.peqBands.size(); ++i)
    {
        const auto& band = config.peqBands[i];
        text += "Filter " + juce::String((int)i+1) + ": " + (band.enabled ? "ON " : "OFF ") + typeToken(band.type)
              + " Fc " + precise(band.frequencyHz) + " Hz";
        if (band.type == PeqBandType::bell || band.type == PeqBandType::lowShelf || band.type == PeqBandType::highShelf)
            text += " Gain " + precise(band.gainDb) + " dB";
        text += " Q " + precise(band.q) + "\n";
    }
    return text;
}
}
