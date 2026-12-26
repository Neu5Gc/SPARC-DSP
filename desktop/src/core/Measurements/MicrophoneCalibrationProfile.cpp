#include "MicrophoneCalibrationProfile.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cmath>
#include <limits>

namespace xtc::measurements
{
namespace
{
constexpr auto maximumCalibrationFileBytes = 4 * 1024 * 1024;
constexpr auto maximumCalibrationPoints = 65536;
constexpr auto maximumAbsoluteResponseDb = 240.0;
constexpr auto minimumSensitivityDbfs = -240.0;
constexpr auto maximumSensitivityDbfs = 20.0;
constexpr auto maximumAbsoluteAnalogGainDb = 120.0;
constexpr auto maximumCalibratorFrequencyHz = 200000.0;
constexpr auto minimumCalibratorReferenceSpl = 20.0;
constexpr auto maximumCalibratorReferenceSpl = 200.0;
constexpr auto minimumMeasuredDbfs = -240.0;
constexpr auto maximumMeasuredDbfs = 20.0;
constexpr auto minimumPhysicalOffsetDb = -40.0;
constexpr auto maximumPhysicalOffsetDb = 240.0;
constexpr auto maximumSourceNameCharacters = 512;
constexpr auto maximumSourceFormatCharacters = 128;
constexpr auto maximumSerialNumberCharacters = 256;
constexpr auto maximumDeviceNameCharacters = 512;
constexpr auto maximumCalibrationLineCharacters = 4096;

bool finite (double value) noexcept { return std::isfinite (value); }
bool positiveFinite (double value) noexcept { return finite (value) && value > 0.0; }

juce::String ko (const char* text) { return juce::String::fromUTF8 (text); }
bool isDigit (juce::juce_wchar c) noexcept { return c >= '0' && c <= '9'; }
bool isBlank (juce::juce_wchar c) noexcept { return c == ' ' || c == '\t'; }

bool parseStrictNumber (const juce::String& token, double& value)
{
    // Rejects hexadecimal and named values, which strtod would accept.
    if (token.isEmpty() || ! token.containsOnly ("0123456789+-.eE"))
        return false;
    const auto utf8 = token.toStdString();
    errno = 0;
    char* end = nullptr;
    value = std::strtod (utf8.c_str(), &end);
    return end == utf8.c_str() + utf8.size() && errno != ERANGE && finite (value);
}

bool startsLikeNumber (const juce::String& text)
{
    const auto first = text[0], second = text[1];
    return isDigit (first)
        || ((first == '+' || first == '-') && (isDigit (second) || second == '.' || second == ','))
        || (first == '.' && isDigit (second));
}

bool namesNonFiniteNumber (const juce::String& token)
{
    const auto name = token.trimCharactersAtStart ("+-").toLowerCase();
    return name == "nan" || name == "inf" || name == "infinity";
}

/** One comma with digits behind it, the only way a comma can be a decimal mark. */
bool hasDecimalComma (const juce::String& token)
{
    const auto comma = token.indexOfChar (',');
    return comma >= 0 && comma == token.lastIndexOfChar (',') && isDigit (token[comma + 1])
        && (comma == 0 || isDigit (token[comma - 1]) || token[comma - 1] == '+' || token[comma - 1] == '-');
}

/** "1,000" can be one hertz or one thousand. */
bool couldBeThousands (const juce::String& token)
{
    const auto comma = token.indexOfChar (',');
    return comma >= 1 && comma <= 3 && token[0] != '0'
        && token.substring (0, comma).containsOnly ("0123456789")
        && token.substring (comma + 1).upToFirstOccurrenceOf (".", false, false).length() == 3
        && token.substring (comma + 1).containsOnly ("0123456789.");
}

bool looksLikeDateOrTime (const juce::String& token)
{
    auto groups = 1;
    auto afterDigit = false;
    juce::juce_wchar separator = 0;
    for (auto p = token.getCharPointer(); ! p.isEmpty();)
    {
        const auto c = p.getAndAdvance();
        if (isDigit (c)) { afterDigit = true; continue; }
        if (c == 'T' || c == 'Z' || c == ',') break;
        // One kind of separator only, so that a damaged "20.0-1.25" stays a row to complain about.
        if (! afterDigit || (c != '-' && c != '/' && c != '.' && c != ':') || (separator != 0 && c != separator)) return false;
        separator = c;
        ++groups;
        afterDigit = false;
    }
    return groups >= 3 || (groups == 2 && (separator == '/' || separator == ':'));
}

/** The meaning of a comma can only be settled for the whole file, so rows are
    collected first and read afterwards. */
struct CalibrationTextRow
{
    int line = 0;
    juce::String text;
    juce::StringArray fields;
    bool commaSeparates = false;
    bool commaIsDecimal = false;
    bool quoted = false;
    bool onlyCommas = false;
    bool emptyTabCell = false;
    bool hasPoint = false;
    bool unclear = false;
};

CalibrationTextRow splitCalibrationRow (int lineNumber, const juce::String& source)
{
    CalibrationTextRow row;
    row.line = lineNumber;
    row.text = source;
    auto text = source.upToFirstOccurrenceOf ("#", false, false).trim();

    if (const auto semicolon = text.indexOfChar (';'); semicolon >= 0)
    {
        const auto before = text.substring (0, semicolon).trimEnd();
        const auto after = text.substring (semicolon + 1).trimStart();
        const auto holdsWholeRow = before.containsAnyOf (" \t") || (before.containsChar (',') && before.containsChar ('.'));
        if (after.isNotEmpty() && holdsWholeRow && ! startsLikeNumber (after) && after[0] != '"' && ! namesNonFiniteNumber (after))
            text = before; // a comment behind the values
    }

    const auto finish = [&row]
    {
        while (! row.fields.isEmpty() && row.fields[row.fields.size() - 1].isEmpty())
            row.fields.remove (row.fields.size() - 1);
        for (int index = 0; index < juce::jmin (3, row.fields.size()); ++index)
        {
            const auto& field = row.fields[index];
            const auto numeric = startsLikeNumber (field);
            row.hasPoint |= numeric && field.containsChar ('.');
            row.commaIsDecimal |= numeric && field.containsChar (',');
        }
        return row;
    };

    if (text.containsChar (';'))
    {
        juce::StringArray parts;
        parts.addTokens (text, ";", "\"");
        for (const auto& part : parts) row.fields.add (part.trim().unquoted().trim());
        return finish();
    }
    if (text.containsChar ('"'))
    {
        juce::StringArray parts;
        parts.addTokens (text, ",\t", "\"");
        if (parts.size() >= 2)
        {
            row.quoted = true;
            for (const auto& part : parts) row.fields.add (part.trim().unquoted().trim());
            return finish();
        }
        text = text.removeCharacters ("\"").trim();
    }

    row.onlyCommas = text.containsChar (',') && ! text.containsAnyOf (" \t");
    if (row.onlyCommas)
    {
        row.fields.addTokens (text, ",", "");
        row.commaSeparates = true;
        finish();
        row.commaIsDecimal = false;
        return row;
    }

    // Blanks separate. A comma next to a blank separates too, any other one stays in its field.
    const auto commaIsSpaced = [&text] (int index)
    { return index + 1 >= text.length() || isBlank (text[index + 1]) || isBlank (text[index - 1]); };
    for (int index = 0; index < text.length(); ++index)
        row.commaSeparates |= text[index] == ',' && commaIsSpaced (index);
    juce::String field;
    auto tabs = 0;
    auto separated = false;
    const auto flush = [&]
    {
        if (field.containsChar (',') && field.containsChar ('.') && row.commaSeparates && ! couldBeThousands (field))
            row.fields.addTokens (field, ",", "");
        else if (field.isNotEmpty())
            row.fields.add (field);
        field.clear();
    };
    for (int index = 0; index < text.length(); ++index)
    {
        const auto c = text[index];
        const auto separator = c == ',' && commaIsSpaced (index);
        if (! separator && ! isBlank (c))
        {
            field += c;
            tabs = 0;
            separated = false;
            continue;
        }
        flush();
        if (separator)
        {
            row.unclear |= separated && index + 1 < text.length() && row.fields.size() < 2;
            separated = true;
        }
        if (c == '\t' && ++tabs > 1 && row.fields.size() == 1) row.emptyTabCell = true;
    }
    flush();
    return finish();
}

/** Text in front of the values that happens to start with a digit. */
bool isLeadingText (const CalibrationTextRow& row)
{
    const auto first = row.fields[0].toLowerCase();
    if ((first.endsWith ("hz") || first.endsWith ("khz")) && isDigit (first[0]))
        return true;
    const auto second = row.fields[1];
    return second.isNotEmpty() && ! second.containsAnyOf ("0123456789") && ! namesNonFiniteNumber (second)
        && juce::CharacterFunctions::isLetter (second[0]);
}

/** The first number in text, with a point or a comma as decimal mark, and what follows it. */
std::optional<double> readLabelledNumber (const juce::String& text, juce::String& remainder)
{
    for (int start = 0; start < text.length(); ++start)
    {
        if (! startsLikeNumber (text.substring (start, start + 2)))
            continue;
        auto end = start + 1;
        auto mark = false;
        for (; end < text.length(); ++end)
        {
            if (isDigit (text[end])) continue;
            if (mark || (text[end] != '.' && text[end] != ',') || ! isDigit (text[end + 1])) break;
            mark = true;
        }
        double value = 0.0;
        remainder = text.substring (end);
        if (parseStrictNumber (text.substring (start, end).replaceCharacter (',', '.'), value))
            return value;
        return std::nullopt;
    }
    return std::nullopt;
}

juce::String conventionDescription (MicrophoneCalibrationCurveConvention convention)
{
    return convention == MicrophoneCalibrationCurveConvention::responseToSubtract
        ? "response (subtracted)" : "correction (added)";
}
} // namespace

bool MicrophoneCalibrationProfile::isValid (juce::String& error) const
{
    if (sourceName.length() > maximumSourceNameCharacters
        || sourceFormat.length() > maximumSourceFormatCharacters
        || serialNumber.length() > maximumSerialNumberCharacters)
    {
        error = "Microphone calibration text metadata is too long.";
        return false;
    }
    if (points.empty() && ! sensitivityDbfsAt94DbSpl.has_value())
    {
        error = "Microphone calibration contains neither frequency response nor sensitivity.";
        return false;
    }
    if (convention != MicrophoneCalibrationCurveConvention::responseToSubtract
        && convention != MicrophoneCalibrationCurveConvention::correctionToAdd)
    {
        error = "Microphone calibration curve convention is invalid.";
        return false;
    }
    if (sensitivityKind < MicrophoneSensitivityKind::none
        || sensitivityKind > MicrophoneSensitivityKind::physicalCalibrator)
    {
        error = "Microphone sensitivity source is invalid.";
        return false;
    }
    if (sensitivityDbfsAt94DbSpl.has_value()
        && (! finite (*sensitivityDbfsAt94DbSpl)
            || *sensitivityDbfsAt94DbSpl < minimumSensitivityDbfs
            || *sensitivityDbfsAt94DbSpl > maximumSensitivityDbfs
            || sensitivityKind == MicrophoneSensitivityKind::none))
    {
        error = "Microphone sensitivity is outside the supported dBFS range or has no source.";
        return false;
    }
    if (! sensitivityDbfsAt94DbSpl.has_value() && sensitivityKind != MicrophoneSensitivityKind::none)
    {
        error = "Microphone sensitivity source requires a value.";
        return false;
    }
    if (analogGainDb.has_value()
        && (! finite (*analogGainDb)
            || std::abs (*analogGainDb) > maximumAbsoluteAnalogGainDb))
    {
        error = "Analog gain is outside the supported range.";
        return false;
    }
    if (phaseComplete && ! phaseAvailable)
    {
        error = "Complete phase data requires phase availability.";
        return false;
    }
    if (! points.empty() && points.size() < 2)
    {
        error = "Frequency-response calibration requires at least two points.";
        return false;
    }

    auto previousFrequency = 0.0;
    auto phaseCount = 0;
    for (const auto& point : points)
    {
        if (! positiveFinite (point.frequencyHz) || ! finite (point.levelDb)
            || point.frequencyHz > maximumCalibratorFrequencyHz
            || std::abs (point.levelDb) > maximumAbsoluteResponseDb
            || point.frequencyHz <= previousFrequency)
        {
            error = "Calibration points exceed the supported range or are not strictly increasing.";
            return false;
        }
        if (point.phaseDegrees.has_value())
        {
            if (! finite (*point.phaseDegrees))
            {
                error = "Calibration phase values must be finite.";
                return false;
            }
            ++phaseCount;
        }
        previousFrequency = point.frequencyHz;
    }
    if (phaseAvailable != (phaseCount > 0) || phaseComplete != (! points.empty() && phaseCount == (int) points.size()))
    {
        error = "Calibration phase metadata does not match the points.";
        return false;
    }
    error.clear();
    return true;
}

double MicrophoneCalibrationProfile::frequencyCorrectionDbAt (double frequencyHz) const noexcept
{
    // Called once per FFT bin. The curve was checked when it was loaded or set,
    // so only the two points in use are guarded here.
    if (! positiveFinite (frequencyHz) || points.size() < 2)
        return 0.0;

    const auto convert = [this] (double level)
    {
        if (! finite (level)) return 0.0;
        return convention == MicrophoneCalibrationCurveConvention::responseToSubtract ? -level : level;
    };
    // The end values are held, because 0 dB outside the file would be a step in the corrected curve.
    if (frequencyHz <= points.front().frequencyHz)
        return convert (points.front().levelDb);
    if (frequencyHz >= points.back().frequencyHz)
        return convert (points.back().levelDb);
    const auto upper = std::lower_bound (points.begin(), points.end(), frequencyHz,
                                         [] (const auto& point, double value) { return point.frequencyHz < value; });
    if (upper == points.begin() || upper == points.end())
        return 0.0;
    if (upper->frequencyHz == frequencyHz)
        return convert (upper->levelDb);
    const auto& lower = *std::prev (upper);
    const auto t = (std::log (frequencyHz) - std::log (lower.frequencyHz))
                 / (std::log (upper->frequencyHz) - std::log (lower.frequencyHz));
    return convert (lower.levelDb + t * (upper->levelDb - lower.levelDb));
}

std::optional<double> MicrophoneCalibrationProfile::fileSplOffsetDb() const noexcept
{
    if (! sensitivityDbfsAt94DbSpl.has_value() || ! finite (*sensitivityDbfsAt94DbSpl))
        return std::nullopt;
    return 94.0 - *sensitivityDbfsAt94DbSpl;
}

juce::String MicrophoneCalibrationProfile::describe() const
{
    auto result = sourceFormat.isNotEmpty() ? sourceFormat : "Microphone calibration";
    if (points.size() >= 2)
        result << ": " << points.size() << " FR points, " << conventionDescription (convention);
    if (sensitivityDbfsAt94DbSpl.has_value())
        result << ", sensitivity " << juce::String (*sensitivityDbfsAt94DbSpl, 2) << " dBFS @ 94 dB SPL";
    if (serialNumber.isNotEmpty())
        result << ", S/N " << serialNumber;
    return result;
}

bool MicrophoneCalibrationState::isValid (juce::String& error) const
{
    if (calibratedInputDeviceName.length() > maximumDeviceNameCharacters)
    {
        error = "Calibrated input device name is too long.";
        return false;
    }
    if (profile.has_value() && ! profile->isValid (error))
        return false;
    if (! positiveFinite (calibratorFrequencyHz)
        || calibratorFrequencyHz > maximumCalibratorFrequencyHz)
    {
        error = "Calibrator frequency must be finite and positive.";
        return false;
    }
    const auto calibratorFields = physicalCalibratorOffsetDb.has_value()
                               || physicalCalibratorReferenceSpl.has_value()
                               || physicalCalibratorMeasuredDbfs.has_value();
    if (calibratorFields)
    {
        if (! physicalCalibratorOffsetDb.has_value() || ! physicalCalibratorReferenceSpl.has_value()
            || ! physicalCalibratorMeasuredDbfs.has_value() || ! finite (*physicalCalibratorOffsetDb)
            || ! finite (*physicalCalibratorReferenceSpl) || ! finite (*physicalCalibratorMeasuredDbfs)
            || *physicalCalibratorOffsetDb < minimumPhysicalOffsetDb
            || *physicalCalibratorOffsetDb > maximumPhysicalOffsetDb
            || *physicalCalibratorReferenceSpl < minimumCalibratorReferenceSpl
            || *physicalCalibratorReferenceSpl > maximumCalibratorReferenceSpl
            || *physicalCalibratorMeasuredDbfs < minimumMeasuredDbfs
            || *physicalCalibratorMeasuredDbfs > maximumMeasuredDbfs)
        {
            error = "Physical calibrator data is incomplete or outside the supported range.";
            return false;
        }
        if (calibratedInputDeviceName.isEmpty() || calibratedPhysicalInputChannel < 0)
        {
            error = "Physical calibrator data must be bound to an input device and channel.";
            return false;
        }
    }
    else if (calibratedInputDeviceName.isNotEmpty() || calibratedPhysicalInputChannel != -1)
    {
        error = "Input device binding requires physical calibrator data.";
        return false;
    }
    if (applyFrequencyResponse && (! profile.has_value() || profile->points.size() < 2))
    {
        error = "Frequency-response correction requires a loaded FR calibration.";
        return false;
    }
    if (applyFrequencyResponse && profile->conventionAmbiguous)
    {
        error = "Frequency-response correction requires an explicitly confirmed curve convention.";
        return false;
    }
    if (applySpl && ! effectiveSplOffsetDb().has_value())
    {
        error = "SPL correction requires file sensitivity or physical calibrator data.";
        return false;
    }
    error.clear();
    return true;
}

double MicrophoneCalibrationState::effectiveFrequencyCorrectionDbAt (double frequencyHz) const noexcept
{
    return applyFrequencyResponse && profile.has_value() ? profile->frequencyCorrectionDbAt (frequencyHz) : 0.0;
}

std::optional<double> MicrophoneCalibrationState::effectiveSplOffsetDb() const noexcept
{
    if (physicalCalibratorOffsetDb.has_value() && finite (*physicalCalibratorOffsetDb))
        return physicalCalibratorOffsetDb;
    if (profile.has_value())
        return profile->fileSplOffsetDb();
    return std::nullopt;
}

juce::String MicrophoneCalibrationState::describe() const
{
    juce::String result;
    if (profile.has_value())
        result = profile->describe();
    else
        result = "No microphone calibration file";
    if (physicalCalibratorOffsetDb.has_value())
        result << "; physical SPL calibrator " << juce::String (*physicalCalibratorOffsetDb, 2) << " dB"
               << " on " << calibratedInputDeviceName << " input " << (calibratedPhysicalInputChannel + 1);
    return result;
}

MicrophoneCalibrationLoadResult loadMicrophoneCalibrationFile (const juce::File& file)
{
    MicrophoneCalibrationLoadResult result;
    if (! file.existsAsFile())
    {
        result.error = ko ("파일을 찾을 수 없습니다.");
        return result;
    }
    if (file.getSize() > maximumCalibrationFileBytes)
    {
        result.error = ko ("파일이 4 MB보다 큽니다. 마이크 보정 파일인지 확인하세요.");
        return result;
    }
    const auto extension = file.getFileExtension().toLowerCase();
    if (extension != ".cal" && extension != ".txt" && extension != ".csv" && extension != ".frd")
    {
        result.error = ko (".cal, .txt, .csv, .frd 파일만 불러올 수 있습니다.");
        return result;
    }

    const auto text = file.loadFileAsString();
    if (text.trim().isEmpty())
    {
        result.error = ko ("파일이 비어 있습니다.");
        return result;
    }

    MicrophoneCalibrationProfile profile;
    profile.sourceName = file.getFileName();
    profile.sourceFormat = extension.substring (1).toUpperCase();
    profile.convention = MicrophoneCalibrationCurveConvention::responseToSubtract;
    profile.conventionAmbiguous = extension != ".cal";

    // Sensitivity and gain are informative only, so nothing in them may stop a readable curve.
    auto sensitivityConflict = false;
    juce::StringArray unusedLines;
    const auto unused = [&unusedLines] (int line) { unusedLines.addIfNotAlreadyThere (juce::String (line) + ko ("행")); };
    const auto readMetadata = [&] (int number, const juce::String& line)
    {
        const auto lower = line.toLowerCase();
        juce::String remainder;
        const auto store = [&] (std::optional<double> value, bool marked, MicrophoneSensitivityKind kind)
        {
            if (! value || ! marked || *value < minimumSensitivityDbfs || *value > maximumSensitivityDbfs)
                return unused (number);
            profile.conventionAmbiguous = false;
            if (profile.sensitivityDbfsAt94DbSpl && *profile.sensitivityDbfsAt94DbSpl != *value)
            {
                sensitivityConflict = true;
                return unused (number);
            }
            profile.sensitivityDbfsAt94DbSpl = value;
            profile.sensitivityKind = kind;
        };
        if (const auto at = lower.indexOf ("sens factor"); at >= 0)
        {
            // The label itself identifies a miniDSP file, whose curve is a response.
            profile.conventionAmbiguous = false;
            const auto value = readLabelledNumber (line.substring (at + 11), remainder);
            store (value, true, MicrophoneSensitivityKind::miniDspSensFactorDbfsAt94);
        }
        else if (const auto word = lower.indexOf ("sensitivity"); word >= 0)
        {
            auto rest = line.substring (word + 11);
            std::optional<double> value;
            auto marked = false;
            while (! marked)
            {
                value = readLabelledNumber (rest, remainder);
                if (! value) break;
                marked = remainder.trimStart().startsWithIgnoreCase ("dbfs");
                rest = remainder;
            }
            store (value, marked, MicrophoneSensitivityKind::rewSensitivityDbfsAt94);
        }
        if (const auto at = lower.indexOf ("again"); at >= 0
            && ! juce::CharacterFunctions::isLetterOrDigit (at > 0 ? lower[at - 1] : (juce::juce_wchar) ' ')
            && lower.substring (at + 5).trimStart().startsWithChar ('='))
        {
            const auto value = readLabelledNumber (line.substring (at + 5), remainder);
            if (value && std::abs (*value) <= maximumAbsoluteAnalogGainDb) profile.analogGainDb = value;
            else unused (number);
        }
        if (const auto at = lower.indexOf ("serno"); at >= 0)
            profile.serialNumber = line.substring (at + 5).trimCharactersAtStart (" \t:=")
                .upToFirstOccurrenceOf (",", false, false).trim().trimCharactersAtStart ("\"").trimCharactersAtEnd ("\"")
                .substring (0, maximumSerialNumberCharacters);
    };

    std::vector<CalibrationTextRow> rows;
    const auto lines = juce::StringArray::fromLines (text);
    for (int index = 0; index < lines.size(); ++index)
    {
        const auto number = index + 1;
        // Spreadsheets write a typographic minus and non-breaking blanks.
        const auto line = lines[index].replaceCharacter ((juce::juce_wchar) 0x2212, '-')
                              .replaceCharacter ((juce::juce_wchar) 0x00a0, ' ')
                              .replaceCharacter ((juce::juce_wchar) 0x202f, ' ').trim();
        if (line.isEmpty())
            continue;
        if (line.length() > maximumCalibrationLineCharacters)
        {
            unused (number);
            continue;
        }
        const auto start = line.trimCharactersAtStart ("\" ");
        const auto firstWord = start.initialSectionNotContaining (" \t,;\"");
        if (! startsLikeNumber (start) && ! namesNonFiniteNumber (firstWord))
        {
            readMetadata (number, line);
            continue;
        }
        auto row = splitCalibrationRow (number, line);
        if (row.fields.isEmpty())
            continue;
        if ((looksLikeDateOrTime (firstWord) && (rows.empty() || firstWord.containsAnyOf ("-/:")))
            || (rows.empty() && (row.fields.size() < 2 || isLeadingText (row))))
        {
            readMetadata (number, line);
            unused (number);
            continue;
        }
        rows.push_back (std::move (row));
    }

    auto filePoint = false, fileSpacedComma = false, fileQuotedComma = false, fileThreeColumns = false;
    for (const auto& row : rows)
    {
        filePoint |= row.hasPoint;
        fileSpacedComma |= row.commaSeparates && ! row.onlyCommas;
        fileQuotedComma |= row.quoted && row.commaIsDecimal;
        fileThreeColumns |= ! row.emptyTabCell && row.fields.size() >= 3;
    }

    const auto refuse = [&result] (const CalibrationTextRow& row, const char* reason)
    {
        const auto shown = row.text.length() > 60 ? row.text.substring (0, 60) + "..." : row.text;
        result.error = juce::String (row.line) + ko ("행 \"") + shown.replaceCharacter ('\t', ' ') + "\": " + ko (reason);
        return result;
    };
    constexpr auto notNumbers = "주파수와 레벨을 숫자로 읽을 수 없습니다. 이 줄을 고치거나 지우세요.";
    constexpr auto missingValue = "빈 값이 있습니다. 주파수와 레벨을 모두 적으세요.";
    constexpr auto unclearComma = "쉼표가 소수점인지 구분 기호인지 알 수 없습니다. 소수점은 점(.)으로 쓰고 값 사이는 탭으로 구분하세요.";
    constexpr auto mixedMarks = "소수점이나 구분 기호의 쓰임이 줄마다 다릅니다. 파일 전체에서 소수점을 점(.)으로 맞추세요.";

    auto sawPoint = false, sawSeparatorComma = false, sawDecimalComma = false;
    auto sawPhase = false, sawNoPhase = false, extraColumns = false;
    auto decimalCommaProven = false;
    const CalibrationTextRow* possibleThousands = nullptr;
    for (const auto& row : rows)
    {
        if (row.fields.size() < 2 || row.fields[1].isEmpty() || row.unclear
            || (row.emptyTabCell && fileThreeColumns))
            return refuse (row, missingValue);

        auto anySigned = [&row] (int index) { return row.fields[index].startsWithChar ('-') || row.fields[index].startsWithChar ('+'); };
        if (row.onlyCommas && row.fields.size() >= 3 && ! filePoint && ! fileSpacedComma && ! fileQuotedComma
            && ! (row.fields.size() == 3 && anySigned (1) && anySigned (2)))
            return refuse (row, unclearComma);

        // Quoting settles the comma for its own row only.
        const auto separatorComma = row.commaSeparates && ! fileQuotedComma;
        sawPoint |= row.hasPoint;
        sawSeparatorComma |= separatorComma;
        sawDecimalComma |= row.commaIsDecimal;
        if (sawDecimalComma && (sawPoint || sawSeparatorComma))
            return refuse (row, mixedMarks);

        std::array<double, 3> values {};
        std::array<bool, 3> readable {};
        for (int index = 0; index < juce::jmin (3, row.fields.size()); ++index)
        {
            auto field = row.fields[index];
            if (hasDecimalComma (field))
            {
                if (index == 0 && couldBeThousands (field)) possibleThousands = possibleThousands != nullptr ? possibleThousands : &row;
                else decimalCommaProven = true;
                field = field.replaceCharacter (',', '.');
            }
            readable[(size_t) index] = parseStrictNumber (field, values[(size_t) index]);
        }
        if (! readable[0] || ! readable[1])
            return refuse (row, notNumbers);
        // A space-grouped frequency such as "1 125 -2.0" is ambiguous
        // with a level and phase. Explicit tab/CSV columns have no such ambiguity.
        const auto& first = row.fields[0];
        const auto leadingDigits = first.substring (anySigned (0) ? 1 : 0);
        const auto& second = row.fields[1];
        const auto group = second.initialSectionNotContaining (".,");
        if (leadingDigits.length() <= 3 && leadingDigits.containsOnly ("0123456789")
            && group.length() == 3 && group.containsOnly ("0123456789")
            && (group[0] == '0' || readable[2])
            && row.text.startsWith (first + " ")
            && row.text.substring (first.length()).trimCharactersAtStart (" ").startsWith (second))
            return refuse (row, "천 단위를 나눈 빈칸이 있습니다. 숫자 안의 빈칸을 지우세요.");

        MicrophoneCalibrationPoint point;
        point.frequencyHz = values[0];
        point.levelDb = values[1];
        if (row.fields.size() >= 3 && row.fields[2].isNotEmpty())
        {
            if (readable[2]) point.phaseDegrees = values[2];
            else if (row.fields[2].containsAnyOf ("0123456789")) return refuse (row, "세 번째 값을 숫자로 읽을 수 없습니다. 이 줄을 고치거나 세 번째 열을 지우세요.");
            else extraColumns = true;
        }
        extraColumns |= row.fields.size() > 3;

        if (point.frequencyHz == 0.0 && profile.points.empty())
            continue; // DC row of an exported spectrum
        if (point.frequencyHz <= 0.0 || point.frequencyHz > maximumCalibratorFrequencyHz)
            return refuse (row, "주파수는 0보다 크고 200000 Hz 이하여야 합니다.");
        if (std::abs (point.levelDb) > maximumAbsoluteResponseDb)
            return refuse (row, "레벨이 허용 범위(-240 dB에서 +240 dB)를 벗어났습니다.");
        if (! profile.points.empty() && point.frequencyHz <= profile.points.back().frequencyHz)
            return refuse (row, possibleThousands == &row ? unclearComma
                                                          : "주파수가 앞줄보다 크지 않습니다. 낮은 주파수부터 한 번씩만 적으세요.");
        if (profile.points.size() >= (size_t) maximumCalibrationPoints)
            return refuse (row, "지점이 65536개를 넘습니다. 지점 수를 줄여 저장하세요.");
        sawPhase |= point.phaseDegrees.has_value();
        sawNoPhase |= ! point.phaseDegrees.has_value();
        profile.points.push_back (point);
    }
    if (possibleThousands != nullptr && ! decimalCommaProven)
        return refuse (*possibleThousands, unclearComma);
    if (profile.points.size() < 2)
    {
        result.error = ko ("주파수와 레벨이 적힌 줄이 2개 이상 필요합니다. 마이크 보정 파일인지 확인하세요.");
        return result;
    }

    if (sensitivityConflict) profile.sensitivityDbfsAt94DbSpl.reset();
    if (! profile.sensitivityDbfsAt94DbSpl) profile.sensitivityKind = MicrophoneSensitivityKind::none;
    profile.phaseAvailable = sawPhase;
    profile.phaseComplete = sawPhase && ! sawNoPhase;
    if (! unusedLines.isEmpty())
    {
        const auto more = unusedLines.size() - 3;
        unusedLines.removeRange (3, juce::jmax (0, more));
        result.warnings.add (ko ("쓰지 않은 글: ") + unusedLines.joinIntoString (", ")
                             + (more > 0 ? ko (" 외 ") + juce::String (more) + ko ("줄.") : juce::String (".")));
    }
    if (extraColumns)
        result.warnings.add (ko ("주파수, 레벨, 위상 외의 열은 쓰지 않습니다."));
    if (sawPhase && ! profile.phaseComplete)
        result.warnings.add (ko ("위상이 일부 줄에만 있어 쓰지 않습니다."));

    juce::String error;
    if (! profile.isValid (error))
    {
        result.error = error;
        return result;
    }
    result.profile = std::move (profile);
    return result;
}
} // namespace xtc::measurements
