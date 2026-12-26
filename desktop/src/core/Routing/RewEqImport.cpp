#include "RewEqImport.h"
#include <charconv>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace xtc
{
namespace
{
constexpr size_t maxTextBytes = 256 * 1024;
constexpr double eqSampleRate = 48000.0;
// Strict and locale-free. std::from_chars for double only exists from macOS 26.
bool readNumber (const juce::String& text, double& value)
{
    auto at = text.getCharPointer();
    const auto skipSign = [&at] { if (*at == '+' || *at == '-') ++at; };
    const auto skipDigits = [&at] { int count = 0; for (; at.isDigit(); ++at) ++count; return count; };
    skipSign();
    int digits = skipDigits();
    if (*at == '.') { ++at; digits += skipDigits(); }
    if (digits == 0) return false;
    if (*at == 'e' || *at == 'E')
    {
        ++at;
        skipSign();
        const int exponentDigits = skipDigits();
        if (exponentDigits == 0 || exponentDigits > 4) return false;
    }
    value = text.getDoubleValue();
    return at.isEmpty() && std::isfinite(value);
}
juce::String precise (double value)
{
    char text[64] {};
    auto end = std::to_chars (text, text + sizeof text, value, std::chars_format::general,
                              std::numeric_limits<double>::max_digits10);
    return end.ec == std::errc{} ? juce::String::fromUTF8(text, (int)(end.ptr - text)) : juce::String{};
}
juce::String ko (const char* text) { return juce::String::fromUTF8(text); }
bool filterSwitch (const juce::String& token)
{
    return token.equalsIgnoreCase("ON") || token.equalsIgnoreCase("OFF");
}
bool numberedFilter (const juce::String& line)
{
    if (!line.startsWithIgnoreCase("Filter")) return false;
    const auto number = line.substring(6).upToFirstOccurrenceOf(":", false, false).trim();
    return line.containsChar(':') && number.isNotEmpty() && number.containsOnly("0123456789");
}
bool header (const juce::String& line)
{
    for (auto prefix : { "Filter Settings file", "Room EQ V", "Equaliser:", "Equalizer:", "Dated:",
                         "Notes:", "Measurement:", "Target level:", "Created:" })
        if (line.startsWithIgnoreCase(prefix)) return true;
    return false;
}
// Equalizer APO commands that change the sound and cannot become one EQ.
// "Device:" is not here: it only selects a device and is a common REW note.
bool soundCommand (const juce::String& command)
{
    return juce::StringArray { "Include", "Channel", "Copy", "Stage", "Delay", "GraphicEQ", "Convolution",
                               "LoudnessCorrection", "VSTPlugin", "Eval", "If", "ElseIf", "Else", "EndIf" }.contains(command, true);
}
// A REW export has header lines, "Notes:" with the user's own lines, "Equaliser:"
// and one line with the measurement name above its filters. Only the user's lines
// may look like a command and still be text. Unknown header lines are text too.
class RewPreamble
{
public:
    // "Notes:" without an "Equaliser:" line above the filters has no visible end.
    static bool closesNotes (const juce::StringArray& lines, int next)
    {
        for (; next < lines.size(); ++next)
        {
            const auto line = lines[next].replaceCharacter('\t', ' ').trim();
            if (equaliserLine(line)) return true;
            if (numberedFilter(line) || (line.startsWithIgnoreCase("Filter:") && line.containsIgnoreCase(" Fc "))) return false;
        }
        return false;
    }
    bool isText (const juce::String& line, const juce::StringArray& lines, int next)
    {
        if (line.startsWithIgnoreCase("Notes:")) { inNotes = true; return true; }
        if (equaliserLine(line))
        {
            inNotes = false;
            nameFollows = true;
            return true;
        }
        if (header(line)) { nameFollows = false; return true; }
        if (line.startsWithIgnoreCase("Filter"))
        {
            // A word after "Filter" can be a title or a header. Keep numeric
            // slots and unnumbered ON/OFF directives strict even without ':'.
            const auto suffix = line.substring(6).trimStart();
            if (suffix.isEmpty() || !suffix.getCharPointer().isLetter())
                return inNotes && line.startsWithIgnoreCase("Filter:") && closesNotes(lines, next);
            if (!line.containsChar(':'))
            {
                auto words = juce::StringArray::fromTokens(suffix, " \t", "");
                words.removeEmptyStrings();
                // Even a bad slot can precede a recognisable filter body.
                if (filterSwitch(words[0]) || (words.size() > 1 && filterSwitch(words[1]) && hasFilterFields(words)))
                    return false;
            }
        }
        if (!line.containsChar(':')) { nameFollows = false; return true; }
        const bool usersLine = inNotes || std::exchange(nameFollows, false);
        const auto command = line.upToFirstOccurrenceOf(":", false, false).trim();
        juce::StringArray tokens;
        tokens.addTokens(line.fromFirstOccurrenceOf(":", false, false), " \t", "");
        tokens.removeEmptyStrings();
        // "FilterX: ON ..." and "Filter x: OFF ..." still need number
        // validation. A labelled note can say "Filter placement: on the wall".
        if (command.startsWithIgnoreCase("Filter") && !tokens.isEmpty() && filterSwitch(tokens[0]))
            return inNotes && juce::CharacterFunctions::isWhitespace(command[6])
                   && !hasFilterFields(tokens) && closesNotes(lines, next);
        if (command.equalsIgnoreCase("Preamp"))
        {
            // Among the notes a positive value is a microphone gain, not an EQ level.
            double gain{};
            return usersLine && (tokens.size() != 2 || !tokens[1].equalsIgnoreCase("dB") || !readNumber(tokens[0], gain)
                                 || (gain > 0.0 && inNotes && closesNotes(lines, next)));
        }
        return usersLine || !soundCommand(command);
    }

private:
    static bool hasFilterFields (const juce::StringArray& words)
    {
        for (auto field : { "None", "Fc", "Gain", "Q", "BW" })
            if (words.contains(field, true)) return true;
        return false;
    }
    static bool equaliserLine (const juce::String& line)
    { return line.startsWithIgnoreCase("Equaliser:") || line.startsWithIgnoreCase("Equalizer:"); }
    bool inNotes = false, nameFollows = false;
};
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
        result.error = juce::String(line) + ko("번째 줄: ") + message;
        result.config = {}; result.importedBandCount = 0; result.importedPreamp = false;
        return result;
    };
    if (text.getNumBytesAsUTF8() > maxTextBytes) return reject(1, ko("EQ 텍스트가 256 KB를 넘습니다."));
    const auto lines = juce::StringArray::fromLines(text);
    if (lines.size() > 4096) return reject(1, ko("EQ 텍스트의 줄이 너무 많습니다."));
    int lineNumber = 0;
    // Every command and every line below the first filter must be understood.
    std::optional<RewPreamble> preamble;
    bool firstLine = true;
    for (auto line : lines)
    {
        ++lineNumber;
        line = line.trimCharactersAtStart(juce::String::charToString(0xfeff)).upToFirstOccurrenceOf("#", false, false).trim();
        if (line.isEmpty()) continue;
        if (std::exchange(firstLine, false) && line.startsWithIgnoreCase("Filter Settings file")) preamble.emplace();
        if (preamble ? preamble->isText(line, lines, lineNumber) : header(line)) continue;
        if (line.length() > 2048) return reject(lineNumber, ko("줄이 너무 깁니다."));
        const auto colon = line.indexOfChar(':');
        if (colon < 0) return reject(lineNumber, ko("Filter 또는 Preamp로 시작하는 줄이 아닙니다."));
        const auto command = line.substring(0, colon).trim().toUpperCase();
        juce::StringArray tokens;
        tokens.addTokens(line.substring(colon + 1), " \t", "");
        tokens.removeEmptyStrings();
        if (command == "PREAMP")
        {
            double gain{};
            if (tokens.size() != 2 || !tokens[1].equalsIgnoreCase("dB") || !readNumber(tokens[0], gain))
                return reject(lineNumber, ko("Preamp: 숫자 dB 형식이어야 합니다."));
            result.config.gainDb += gain;
            if (!std::isfinite(result.config.gainDb) || result.config.gainDb < -120.0 || result.config.gainDb > 24.0)
                return reject(lineNumber, ko("프리앰프 합계는 -120~+24 dB여야 합니다."));
            result.importedPreamp = true;
            continue;
        }
        if (!command.startsWith("FILTER")) return reject(lineNumber, ko("지원하지 않는 명령입니다: ") + command + ko(". 라우팅·수식·Include가 없는 EQ 하나만 가져올 수 있습니다."));
        preamble.reset();
        const auto number = command.substring(6).trim();
        if (number.isNotEmpty() && !number.containsOnly("0123456789")) return reject(lineNumber, ko("필터 번호가 잘못되었습니다."));
        if (tokens.size() < 2 || !filterSwitch(tokens[0]))
            return reject(lineNumber, ko("필터는 ON 또는 OFF와 지원하는 종류로 시작해야 합니다."));
        if (result.config.peqBands.size() >= maximumPeqBandCount)
            return reject(lineNumber, ko("밴드가 ") + juce::String((int)maximumPeqBandCount) + ko("개를 넘어 가져오지 않았습니다."));
        PeqBandConfig band;
        band.enabled = tokens[0].equalsIgnoreCase("ON");
        auto type = tokens[1].toUpperCase();
        int i = 2;
        // REW writes shelves and passes with an adjustable Q as two words.
        if ((type == "LS" || type == "HS" || type == "LP" || type == "HP") && tokens.size() > 3
            && tokens[2].equalsIgnoreCase("Q") && tokens[3].equalsIgnoreCase("Fc")) { type << "Q"; i = 3; }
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
        else if (type == "NO" || type == "NOTCH") band.type = PeqBandType::notch;
        else return reject(lineNumber, ko("지원하지 않는 필터 종류라 가져오지 않았습니다: ") + tokens[1]);
        std::optional<double> frequency, gain, q, bandwidth;
        while (i < tokens.size())
        {
            const auto field = tokens[i++].toUpperCase();
            if (field == "BW")
            {
                if (i >= tokens.size() || !tokens[i++].equalsIgnoreCase("Oct"))
                    return reject(lineNumber, ko("대역폭은 BW Oct 숫자 형식이어야 합니다."));
            }
            double value{};
            if (i >= tokens.size() || !readNumber(tokens[i++], value)) return reject(lineNumber, field + ko(" 뒤의 숫자를 읽을 수 없습니다."));
            if (field == "FC")
            {
                if (frequency || i >= tokens.size() || !tokens[i++].equalsIgnoreCase("Hz")) return reject(lineNumber, ko("Fc 숫자 Hz가 한 번 있어야 합니다."));
                frequency = value;
            }
            else if (field == "GAIN")
            {
                if (gain || i >= tokens.size() || !tokens[i++].equalsIgnoreCase("dB")) return reject(lineNumber, ko("Gain 숫자 dB가 한 번 있어야 합니다."));
                gain = value;
            }
            else if (field == "Q") { if(q || bandwidth) return reject(lineNumber,ko("Q와 대역폭 중 하나만 한 번 적어야 합니다.")); q=value; }
            else if (field == "BW") { if(q || bandwidth) return reject(lineNumber,ko("Q와 대역폭 중 하나만 한 번 적어야 합니다.")); bandwidth=value; }
            else return reject(lineNumber, ko("지원하지 않는 필터 값입니다: ") + field);
        }
        if (!frequency || *frequency < 10.0 || *frequency > 20000.0) return reject(lineNumber, ko("주파수는 10~20000 Hz여야 합니다."));
        const bool usesGain = band.type == PeqBandType::bell || band.type == PeqBandType::lowShelf || band.type == PeqBandType::highShelf;
        if (usesGain && !gain) return reject(lineNumber, ko("이 필터에는 Gain이 필요합니다."));
        if (!usesGain && gain && *gain != 0.0) return reject(lineNumber, ko("이 필터 종류에는 Gain을 쓸 수 없습니다."));
        if (gain && (*gain < -120.0 || *gain > 24.0)) return reject(lineNumber, ko("Gain은 -120~+24 dB여야 합니다."));
        if (bandwidth)
        {
            if (band.type != PeqBandType::bell && band.type != PeqBandType::notch)
                return reject(lineNumber, ko("이 필터 종류에는 대역폭 대신 Q를 적어야 합니다."));
            if (*bandwidth <= 0.0 || *bandwidth > 16.0) return reject(lineNumber, ko("대역폭은 0보다 크고 16옥타브 이하여야 합니다."));
            const auto omega = juce::MathConstants<double>::twoPi * *frequency / eqSampleRate;
            q = 1.0 / (2.0 * std::sinh(std::log(2.0) * 0.5 * *bandwidth * omega / std::sin(omega)));
        }
        if (!q && (band.type == PeqBandType::bell || band.type == PeqBandType::notch))
            return reject(lineNumber, ko("이 필터에는 Q 또는 대역폭이 필요합니다."));
        band.q = q.value_or(juce::MathConstants<double>::sqrt2 / 2.0);
        if (!std::isfinite(band.q) || band.q < 0.1 || band.q > 100.0) return reject(lineNumber, ko("Q는 0.1~100이어야 합니다."));
        band.frequencyHz = *frequency;
        band.gainDb = gain.value_or(0.0);
        result.config.peqBands.push_back(band);
    }
    if (result.config.peqBands.empty() && !result.importedPreamp) return reject(1,ko("Filter 또는 Preamp 줄이 없습니다."));
    result.importedBandCount = (int) result.config.peqBands.size();
    result.success = true;
    return result;
}

RewEqImportResult importRewEqFile (const juce::File& file)
{
    if (!file.existsAsFile()) return { false, ko("선택한 EQ 파일이 없습니다."), {}, 0, false };
    if (file.getSize() > (juce::int64) maxTextBytes) return { false, ko("EQ 텍스트가 256 KB를 넘습니다."), {}, 0, false };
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
