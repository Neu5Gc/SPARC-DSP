#pragma once
// Control/worker path only. No audio or message-thread networking.
#include "JuceIncludes.h"
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <regex>

namespace xtc::spatial::squig
{
using Cancel = std::function<bool()>;
struct Download { juce::String text, error; int status = 0; };
using Reader = std::function<Download (const juce::String&, const Cancel&)>;
struct Item { juce::String name; bool target = false; };
struct Catalog
{
    juce::String sourceUrl, root, dataDirectory = "data/", error;
    std::vector<Item> items;
    explicit operator bool() const { return error.isEmpty() && ! items.empty(); }
};
struct Result
{
    juce::String csv, error, report;
    bool target = false;
    explicit operator bool() const { return error.isEmpty() && csv.isNotEmpty(); }
};
inline bool stopped (const Cancel& cancel) { return cancel && cancel(); }
inline juce::String decodeText (const void* data, size_t size, bool curve, juce::String& error)
{
    if (size == 0) return {};
    const auto* raw = static_cast<const char*> (data);
    if (std::find (raw, raw + size, '\0') != raw + size)
    { error = "Unsupported binary / UTF-16 Squiglink data."; return {}; }
    if (juce::CharPointer_UTF8::isValidString (raw, (int) size))
        return juce::String::createStringFromData (data, (int) size);
    if (! curve) { error = "Squiglink list / configuration is not valid UTF-8."; return {}; }
    // REW exports can contain local-codepage paths in comment headers. Ignore
    // those byte lines before UTF-8 decoding; numeric rows must remain ASCII.
    std::string numbers;
    size_t start = 0;
    while (start < size)
    {
        size_t end = start;
        while (end < size && raw[end] != '\r' && raw[end] != '\n') ++end;
        size_t first = start;
        while (first < end && (raw[first] == ' ' || raw[first] == '\t')) ++first;
        if (first < end && raw[first] != '*' && raw[first] != '#' && raw[first] != ';')
        {
            if (std::any_of (raw + start, raw + end, [] (char c) { return (unsigned char) c >= 128; }))
            { error = "Non-ASCII bytes in Squiglink numeric data."; return {}; }
            numbers.append (raw + start, end - start); numbers += '\n';
        }
        start = end + 1;
    }
    return juce::String (numbers);
}
inline Download download (const juce::String& address, const Cancel& cancel)
{
    Download result;
    if (stopped (cancel)) { result.error = "Import cancelled."; return result; }
    auto stream = juce::URL (address).createInputStream (
        juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
            .withConnectionTimeoutMs (10000).withNumRedirectsToFollow (0).withStatusCode (&result.status));
    if (result.status == 404) return result;
    if (! stream || result.status != 200)
    { result.error = "Unable to download Squiglink data (HTTP " + juce::String (result.status) + ")."; return result; }
    const auto expectedBytes = stream->getTotalLength();
    if (expectedBytes > 2 * 1024 * 1024) { result.error = "Squiglink file exceeds the 2 MiB import limit."; return result; }
    juce::MemoryOutputStream bytes;
    const auto started = juce::Time::getMillisecondCounterHiRes();
    char buffer[8192];
    while (! stream->isExhausted())
    {
        if (stopped (cancel)) { result.error = "Import cancelled."; return result; }
        if (juce::Time::getMillisecondCounterHiRes() - started > 20000)
        { result.error = "Squiglink download timed out."; return result; }
        const auto count = stream->read (buffer, sizeof (buffer));
        if (count < 0) { result.error = "Squiglink download interrupted."; return result; }
        if (count == 0) break;
        if (bytes.getDataSize() + (size_t) count > 2 * 1024 * 1024)
        { result.error = "Squiglink file exceeds the 2 MiB import limit."; return result; }
        bytes.write (buffer, (size_t) count);
    }
    if (expectedBytes > 0 && (juce::int64) bytes.getDataSize() != expectedBytes)
    { result.error = "Squiglink download was incomplete."; return result; }
    result.text = decodeText (bytes.getData(), bytes.getDataSize(), address.endsWith (".txt"), result.error);
    if (result.error.isEmpty() && result.text.isEmpty()) result.error = "Squiglink returned an empty file.";
    return result;
}
inline bool safeRelativePath (const juce::String& text)
{
    return text.isNotEmpty() && ! text.startsWithChar ('/') && ! text.contains ("..")
        && text.containsOnly ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-./");
}
// Resolve a declared configuration script without executing remote JavaScript.
// Parent-relative paths are common on headphone subpages. Only the original
// HTTPS origin and plain, normalized path segments are accepted.
inline juce::String configurationScript(const juce::String& root, juce::String path)
{
    path=path.upToFirstOccurrenceOf("?",false,false).upToFirstOccurrenceOf("#",false,false);
    const juce::URL base(root);
    if(path.startsWith("https://"))
    {
        const auto authority=path.substring(8).upToFirstOccurrenceOf("/",false,false);
        if(authority!=base.getDomain()&&authority!=base.getDomain()+":443")return {};
        path="/"+juce::URL(path).getSubPath().trimCharactersAtStart("/");
    }
    if(path.isEmpty()||path.startsWith("//")||!path.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-./"))return {};
    auto parts=juce::StringArray::fromTokens(path.startsWithChar('/')?path:base.getSubPath()+path,"/","");
    juce::StringArray normalized;
    for(const auto& part:parts)
    {
        if(part.isEmpty()||part==".")continue;
        if(part==".."){if(normalized.isEmpty())return {};normalized.remove(normalized.size()-1);}
        else normalized.add(part);
    }
    return normalized.isEmpty()?juce::String{}:"https://"+base.getDomain()+"/"+normalized.joinIntoString("/");
}
inline std::string withoutJsComments(const std::string& source)
{
    std::string out;out.reserve(source.size());char quote=0;bool escape=false;
    for(size_t i=0;i<source.size();++i)
    {
        const char c=source[i];
        if(quote){out+=c;if(escape)escape=false;else if(c=='\\')escape=true;else if(c==quote)quote=0;continue;}
        if(c=='\''||c=='"'||c=='`'){quote=c;out+=c;continue;}
        if(c=='/'&&i+1<source.size()&&source[i+1]=='/')
        {while(i<source.size()&&source[i]!='\n')++i;out+='\n';continue;}
        if(c=='/'&&i+1<source.size()&&source[i+1]=='*')
        {i+=2;while(i+1<source.size()&&!(source[i]=='*'&&source[i+1]=='/'))++i;++i;out+=' ';continue;}
        out+=c;
    }
    return out;
}
inline std::vector<juce::String> declaredScripts(juce::String page)
{
    for(;;)
    {
        const int start=page.indexOf("<!--");if(start<0)break;
        const int end=page.indexOf(start+4,"-->");
        page=end<0?page.substring(0,start):page.substring(0,start)+page.substring(end+3);
    }
    const auto html=page.toStdString(),lower=page.toLowerCase().toStdString();
    const std::regex opening("<script\\b([^>]*)>",std::regex::icase),source("\\bsrc\\s*=\\s*[\"']([^\"']+)[\"']",std::regex::icase);
    std::vector<juce::String> paths;std::smatch tag,attribute;size_t offset=0;
    while(offset<html.size())
    {
        const auto tail=html.substr(offset);if(!std::regex_search(tail,tag,opening))break;
        const auto attrs=tag[1].str();
        if(std::regex_search(attrs,attribute,source))paths.emplace_back(attribute[1].str());
        const auto body=offset+size_t(tag.position()+tag.length());
        const auto close=lower.find("</script",body);
        if(close==std::string::npos)break;
        const auto end=lower.find('>',close);if(end==std::string::npos)break;offset=end+1;
    }
    return paths;
}
inline Catalog catalogue (const juce::String& link, const Cancel& cancel = {}, const Reader& read = download)
{
    Catalog result; result.sourceUrl = link.trim();
    const juce::URL url (result.sourceUrl);
    const auto domain = url.getDomain().toLowerCase();
    const auto authority = result.sourceUrl.fromFirstOccurrenceOf ("://", false, false).upToFirstOccurrenceOf ("/", false, false)
        .upToFirstOccurrenceOf ("?", false, false).upToFirstOccurrenceOf ("#", false, false).toLowerCase();
    const bool allowedDomain = domain == "squig.link" || (domain.endsWith (".squig.link")
        && domain.dropLastCharacters (11).containsOnly ("abcdefghijklmnopqrstuvwxyz0123456789-")
        && domain.dropLastCharacters (11).isNotEmpty());
    if (url.getScheme().toLowerCase() != "https" || ! allowedDomain || (authority != domain && authority != domain + ":443"))
    { result.error = "Paste an HTTPS share link from a *.squig.link measurement site."; return result; }
    auto subpath = url.getSubPath();
    if (subpath.startsWithChar ('/')) subpath = subpath.substring (1);
    if (subpath.isNotEmpty() && ! safeRelativePath (subpath))
    { result.error = "Unsupported Squiglink page path."; return result; }
    const auto document=subpath.endsWithIgnoreCase(".html")?"https://"+domain+"/"+subpath:juce::String{};
    if (subpath.endsWithIgnoreCase (".html")) subpath = subpath.substring (0, subpath.lastIndexOfChar ('/') + 1);
    if (subpath.isNotEmpty() && ! subpath.endsWithChar ('/')) subpath += "/";
    result.root = "https://" + domain + "/" + subpath;
    const auto index = url.getParameterNames().indexOf ("share");
    if (index < 0) { result.error = "The link needs a share= list of measurements."; return result; }
    auto names = juce::StringArray::fromTokens (url.getParameterValues()[index], ",", "");
    names.trim(); names.removeEmptyStrings(); names.removeDuplicates (false);
    if (names.isEmpty() || names.size() > 16)
    { result.error = "A Squiglink import needs 1 to 16 shared curves."; return result; }
    juce::String configUrl;
    const auto page=read(document.isNotEmpty()?document:result.root,cancel);
    if(stopped(cancel)){result.error="Import cancelled.";return result;}
    if(page.status!=200&&page.status!=404)
    {result.error=page.error.isNotEmpty()?page.error:"Unable to read Squiglink page (HTTP "+juce::String(page.status)+").";return result;}
    if(page.status==200)
    {
        for(const auto& declared:declaredScripts(page.text))
        {
            const auto filename=declared.upToFirstOccurrenceOf("?",false,false).upToFirstOccurrenceOf("#",false,false).fromLastOccurrenceOf("/",false,false);
            if(!filename.startsWithIgnoreCase("config")||!filename.endsWithIgnoreCase(".js"))continue;
            configUrl=configurationScript(result.root,declared);
            if(configUrl.isEmpty()){result.error="The page's configuration script is outside its supported HTTPS origin/path.";return result;}
            break;
        }
    }
    Download config;
    if(configUrl.isNotEmpty())config=read(configUrl,cancel);
    else
    {
        config=read(result.root+"assets/js/config.js",cancel);
        if(config.status==404&&!stopped(cancel))config=read(result.root+"config.js",cancel);
    }
    if (stopped (cancel)) { result.error = "Import cancelled."; return result; }
    if (config.error.isNotEmpty() || config.status != 200)
    { result.error = config.error.isNotEmpty() ? config.error : "Squiglink configuration was not found."; return result; }
    const auto code = withoutJsComments(config.text.toStdString());
    std::smatch match;
    const auto stringOption = [&] (const char* key, juce::String fallback)
    {
        if (std::regex_search (code, match, std::regex (std::string ("\\b") + key + "\\s*=\\s*[\"']([^\"']+)[\"']\\s*[;,\\r\\n]")))
            return juce::String (match[1].str());
        if(std::regex_search(code,std::regex(std::string("\\b")+key+"\\s*=")))
        {result.error="This Squiglink uses a computed "+juce::String(key)+" path; only literal data paths are supported.";return juce::String{};}
        return fallback;
    };
    result.dataDirectory = stringOption ("DIR", "data/");
    if (! result.dataDirectory.endsWithChar ('/')) result.dataDirectory += "/";
    const auto bookPath = stringOption ("PHONE_BOOK", result.dataDirectory + "phone_book.json");
    if(result.error.isNotEmpty())return result;
    if (! safeRelativePath (result.dataDirectory) || ! safeRelativePath (bookPath))
    { result.error = "This Squiglink uses unsupported data paths."; return result; }
    const auto book = read (result.root + bookPath, cancel);
    if (stopped (cancel)) { result.error = "Import cancelled."; return result; }
    if (book.error.isNotEmpty() || book.status != 200)
    { result.error = book.error.isNotEmpty() ? book.error : "Squiglink measurement list was not found."; return result; }
    const auto json = juce::JSON::parse (book.text);
    if (! json.isArray()) { result.error = "Unsupported Squiglink measurement list."; return result; }
    std::vector<Item> available;
    const auto appendFile = [&] (const juce::var& value)
    { if (value.isString() && value.toString().isNotEmpty()) available.push_back ({ value.toString(), false }); };
    for (const auto& brand : *json.getArray())
    {
        const auto phoneList = brand.getProperty ("phones", {});
        if (const auto* phones = phoneList.getArray())
            for (const auto& phone : *phones)
            {
                const auto file = phone.getProperty ("file", {});
                if (const auto* files = file.getArray()) for (const auto& f : *files) appendFile (f);
                else appendFile (file);
            }
    }
    // Read literal target names from configuration; never evaluate remote JavaScript.
    const std::regex fileLists ("files\\s*:\\s*\\[([^\\]]*)\\]");
    const std::regex quoted ("[\"']([^\"']+)[\"']");
    for (auto it = std::sregex_iterator (code.begin(), code.end(), fileLists); it != std::sregex_iterator(); ++it)
    {
        const auto list = (*it)[1].str();
        for (auto t = std::sregex_iterator (list.begin(), list.end(), quoted); t != std::sregex_iterator(); ++t)
            available.push_back ({ juce::String ((*t)[1].str()), true });
    }
    for (const auto& name : names)
    {
        if (name.length() > 512) { result.error = "Squiglink curve name is too long."; return result; }
        const auto found = std::find_if (available.begin(), available.end(), [&] (const Item& item)
        { return (item.name + (item.target ? " Target" : "")).replaceCharacter (' ', '_') == name
              || item.name + (item.target ? " Target" : "") == name; });
        if (found == available.end())
        { result.error = "Shared curve was not found in this site's list: " + name; result.items.clear(); return result; }
        result.items.push_back (*found);
    }
    return result;
}
struct Point { double hz = 0, db = 0; };
inline bool parseCurve (const juce::String& text, std::vector<Point>& points, juce::String& error)
{
    const auto parse = [] (const juce::String& token, double& value)
    { const auto bytes = token.toStdString(); char* end = nullptr; value = std::strtod (bytes.c_str(), &end);
      return end != bytes.c_str() && *end == 0 && std::isfinite (value); };
    for (auto line : juce::StringArray::fromLines (text))
    {
        line = line.trim();
        if (line.isEmpty() || line.startsWithChar ('*') || line.startsWithChar ('#') || line.startsWithChar (';')) continue;
        auto fields = line.containsChar (',') ? juce::StringArray::fromTokens (line, ",", "")
                                              : juce::StringArray::fromTokens (line, " \t", "");
        if (! line.containsChar (',')) fields.removeEmptyStrings();
        for (auto& field : fields) field = field.trim();
        Point p;
        if ((fields.size() != 2 && fields.size() != 3) || ! parse (fields[0], p.hz) || ! parse (fields[1], p.db)
            || p.hz < .01 || p.hz > 24000 || std::abs (p.db) > 240 || points.size() >= 16384
            || (! points.empty() && p.hz <= points.back().hz))
        { error = "Squiglink data must contain ascending Hz and finite dB; unsupported or malformed data."; return false; }
        if (fields.size() == 3) { double phase = 0; if (! parse (fields[2], phase)) { error = "Invalid source phase column."; return false; } }
        points.push_back (p);
    }
    if (points.size() < 2) { error = "Squiglink data needs at least two frequency rows."; return false; }
    return true;
}
inline Result response (const Catalog& catalog, const Item& item, const Cancel& cancel = {}, const Reader& read = download,
                        double targetLowHz = 20, double targetHighHz = 20000)
{
    Result result; result.target = item.target;
    if (! catalog || std::none_of (catalog.items.begin(), catalog.items.end(), [&] (const Item& i) { return i.name == item.name && i.target == item.target; }))
    { result.error = "Select a curve from the imported link."; return result; }
    const auto prefix = catalog.root + catalog.dataDirectory;
    std::array<std::vector<Point>, 2> curves;
    int channels = 0;
    for (int channel = 0; channel < (item.target ? 1 : 2); ++channel)
    {
        const auto filename = item.target ? "targets/" + juce::URL::addEscapeChars (item.name + " Target", false)
                                         : juce::URL::addEscapeChars (item.name + (channel == 0 ? " L" : " R"), false);
        const auto data = read (prefix + filename + ".txt", cancel);
        if (stopped (cancel)) { result.error = "Import cancelled."; return result; }
        if (data.status == 404 && ! item.target) continue;
        if (data.error.isNotEmpty() || data.status != 200)
        { result.error = data.error.isNotEmpty() ? data.error : "Squiglink curve file was not found."; return result; }
        if (! parseCurve (data.text, curves[(size_t)channel], result.error)) return result;
        ++channels;
    }
    if (channels == 0) { result.error = "Neither left nor right measurement data was found."; return result; }
    if (curves[0].empty()) curves[0] = curves[1];
    if (channels == 2)
    {
        if (curves[0].size() != curves[1].size()) { result.error = "Left/right frequency grids differ; export matching grids from Squiglink."; return result; }
        for (size_t i = 0; i < curves[0].size(); ++i)
            if (curves[0][i].hz != curves[1][i].hz) { result.error = "Left/right frequency grids differ; export matching grids from Squiglink."; return result; }
    }
    double targetReference = 0;
    if (item.target)
    {
        std::vector<double> levels;
        for (const auto& point : curves[0]) if (point.hz >= targetLowHz && point.hz <= targetHighHz) levels.push_back (point.db);
        if (levels.empty()) { result.error = "Target has no points inside the correction range."; return result; }
        std::sort (levels.begin(), levels.end());
        targetReference = .5 * (levels[(levels.size() - 1) / 2] + levels[levels.size() / 2]);
        for (auto& point : curves[0])
        {
            point.db -= targetReference;
            if (std::abs (point.db) > 240) { result.error = "Relative target exceeds the supported dB range."; return result; }
        }
    }
    result.csv = item.target ? "# Frequency Hz, target dB\n" : channels == 2 ? "frequencyHz,leftDb,rightDb\n" : "frequencyHz,leftDb\n";
    for (size_t i = 0; i < curves[0].size(); ++i)
    {
        const auto numeric = [] (double value) { return juce::String (value, 12); };
        result.csv += numeric (curves[0][i].hz) + "," + numeric (curves[0][i].db);
        if (channels == 2) result.csv += "," + numeric (curves[1][i].db);
        result.csv += "\n";
    }
    result.report = item.name + " | " + juce::String ((int) curves[0].size()) + " points | "
        + (item.target ? "target" : channels == 2 ? "L / R" : "single channel shared by both ears")
        + (item.target ? ". Relative target: subtracted " + juce::String (targetReference, 3)
            + " dB (median in " + juce::String (targetLowHz, 0) + ".." + juce::String (targetHighHz, 0) + " Hz)."
                       : ". Source dB retained; no normalization.")
        + " No display tilt, compensation or extra smoothing. Source phase, if present, is omitted.";
    return result;
}
inline juce::File save (const Catalog& catalog, const Item& item, const Result& result, const juce::File& directory,
                       juce::String& error, const Cancel& cancel = {})
{
    if (! result || stopped (cancel)) { error = "Import cancelled or invalid."; return {}; }
    if (directory.createDirectory().failed()) { error = "Unable to create the Squiglink download folder."; return {}; }
    const auto digest = juce::SHA256 (result.csv.toRawUTF8(), result.csv.getNumBytesAsUTF8()).toHexString();
    const auto file = directory.getChildFile (juce::File::createLegalFileName (item.name).substring (0, 100)
        + (item.target ? "-target-" : "-response-") + digest.substring (0, 16) + ".csv");
    juce::TemporaryFile pending (file);
    if (! pending.getFile().replaceWithText (result.csv) || stopped (cancel) || ! pending.overwriteTargetFileWithTemporary())
    { error = "Squiglink CSV could not be saved or import was cancelled."; return {}; }
    juce::DynamicObject::Ptr metadata (new juce::DynamicObject());
    metadata->setProperty ("sourceUrl", catalog.sourceUrl); metadata->setProperty ("curve", item.name);
    metadata->setProperty ("report", result.report); metadata->setProperty ("csvSha256", digest);
    juce::TemporaryFile provenance (file.withFileExtension ("json"));
    if (! provenance.getFile().replaceWithText (juce::JSON::toString (juce::var (metadata.get())))
        || ! provenance.overwriteTargetFileWithTemporary())
    { error = "Squiglink source metadata could not be saved."; return {}; }
    return file;
}
} // namespace xtc::spatial::squig
