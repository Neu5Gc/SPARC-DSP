#include "FrontalHeadphoneReference.h"
#include <algorithm>
#include <cmath>

namespace xtc::spatial
{
namespace
{
constexpr size_t maximumPoints = 2048;
bool stop (const std::function<bool()>& cancelled) { return cancelled && cancelled(); }
bool boundedJson (const juce::String& json, const std::function<bool()>& cancelled, juce::String& error)
{
    // Scan the same decoded text as JUCE's recursive parser. Brackets inside
    // quoted strings (including escaped quotes/backslashes) do not add depth.
    char stack[32] {}; int depth = 0; juce::juce_wchar quote = 0; bool escaped = false;
    auto cursor = json.getCharPointer(); size_t characters = 0;
    while (!cursor.isEmpty())
    {
        if ((characters++ % 1024) == 0 && stop (cancelled))
        { error = "Personal reference import cancelled."; return false; }
        const auto c = cursor.getAndAdvance();
        if (quote != 0)
        {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') { quote = c; continue; }
        if (c == '{' || c == '[')
        {
            if (depth == 32)
            { error = "Personal reference JSON exceeds the maximum nesting depth of 32."; return false; }
            stack[depth++] = (char) c;
        }
        else if (c == '}' || c == ']')
        {
            if (depth == 0 || stack[--depth] != (c == '}' ? '{' : '['))
            { error = "Personal reference measurement contains malformed JSON."; return false; }
        }
    }
    if (quote != 0 || depth != 0)
    { error = "Personal reference measurement contains malformed JSON."; return false; }
    if (stop (cancelled)) { error = "Personal reference import cancelled."; return false; }
    return true;
}
bool number (const juce::var& v, double low, double high)
{
    return (v.isDouble() || v.isInt() || v.isInt64()) && std::isfinite ((double) v)
        && (double) v >= low && (double) v <= high;
}
bool text (const juce::var& v)
{ return v.isString() && v.toString().trim().isNotEmpty() && v.toString().length() <= 512; }
bool shape (const juce::var& v, int properties)
{
    // JUCE arrays also report isObject(), but have no DynamicObject.
    const auto* object = v.getDynamicObject();
    return object != nullptr && object->getProperties().size() == properties;
}
bool validMeasurement (const FrontalReferenceMeasurement& m, juce::String& error)
{
    for (const auto* value : {&m.measurementId, &m.listenerId, &m.referenceId, &m.microphoneChainId,
                              &m.gainReferenceId, &m.sourceDescription})
        if (value->trim().isEmpty() || value->length() > 512)
        { error = "Personal reference needs explicit measurement, listener, probe placement, microphone/gain identities and source description."; return false; }
    if ((m.role != "frontal-flat-direct" && m.role != "worn-headphone")
        || (m.evidence != "measured" && m.evidence != "synthetic"))
    { error = "Reference role/evidence must identify frontal-flat-direct or worn-headphone and measured or synthetic data."; return false; }
    for (const auto& ear : m.ears)
    {
        if (ear.frequencyHz.size() < 2 || ear.frequencyHz.size() > maximumPoints || ear.db.size() != ear.frequencyHz.size())
        { error = "Each explicit ear needs 2..2048 acoustic frequency/dB points."; return false; }
        for (size_t i = 0; i < ear.frequencyHz.size(); ++i)
            if (!std::isfinite (ear.frequencyHz[i]) || ear.frequencyHz[i] < .01 || ear.frequencyHz[i] > 24000
                || (i && ear.frequencyHz[i] <= ear.frequencyHz[i-1]) || !std::isfinite (ear.db[i])
                || ear.db[i] <= -200 || ear.db[i] > 200)
            { error = "Reference points need increasing 0.01..24000 Hz and finite dB above the -200 dB numeric placeholder floor. Export only reliable measured coverage."; return false; }
    }
    return true;
}
double at (const FrontalReferenceCurve& curve, double frequency)
{
    const auto it = std::lower_bound (curve.frequencyHz.begin(), curve.frequencyHz.end(), frequency);
    if (it == curve.frequencyHz.begin()) return curve.db.front();
    if (it == curve.frequencyHz.end()) return curve.db.back();
    const auto i = (size_t) (it - curve.frequencyHz.begin());
    const double t = std::log (frequency / curve.frequencyHz[i-1]) / std::log (curve.frequencyHz[i] / curve.frequencyHz[i-1]);
    return curve.db[i-1] * (1-t) + curve.db[i] * t;
}
}

juce::var serialiseFrontalMeasurement (const FrontalReferenceMeasurement& m)
{
    juce::String error;
    if (!validMeasurement (m, error)) return {}; // Invalid typed input must not be repaired by persistence.
    auto* object = new juce::DynamicObject;
    object->setProperty ("schema", "sparc.frontal-headphone-measurement");
    object->setProperty ("version", 1);
    object->setProperty ("domain", "fixed-ear-canal-probe");
    object->setProperty ("measurementId", m.measurementId);
    object->setProperty ("listenerId", m.listenerId);
    object->setProperty ("referenceId", m.referenceId);
    object->setProperty ("microphoneChainId", m.microphoneChainId);
    object->setProperty ("gainReferenceId", m.gainReferenceId);
    object->setProperty ("role", m.role);
    object->setProperty ("evidence", m.evidence);
    object->setProperty ("sourceDescription", m.sourceDescription);
    juce::Array<juce::var> ears;
    for (size_t e = 0; e < 2; ++e)
    {
        auto* ear = new juce::DynamicObject;
        ear->setProperty ("ear", e == 0 ? "left" : "right");
        juce::Array<juce::var> points;
        for (size_t i = 0; i < m.ears[e].frequencyHz.size(); ++i)
        {
            juce::Array<juce::var> point; point.add (m.ears[e].frequencyHz[i]); point.add (m.ears[e].db[i]);
            points.add (juce::var (point));
        }
        ear->setProperty ("points", points); ears.add (juce::var (ear));
    }
    object->setProperty ("ears", ears);
    return juce::var (object);
}
bool deserialiseFrontalMeasurement (const juce::var& v, FrontalReferenceMeasurement& output, juce::String& error)
{
    error.clear();
    const auto reject = [&] { error = "Invalid personal measurement: use v1 acoustic fixed-ear-canal-probe data with explicit LEFT then RIGHT ears; blocked-ear, coupler and equal-loudness data are different references."; return false; };
    if (!shape (v, 12) || v["schema"].toString() != "sparc.frontal-headphone-measurement"
        || !number (v["version"], 1, 1) || v["domain"].toString() != "fixed-ear-canal-probe") return reject();
    for (const auto* name : {"measurementId", "listenerId", "referenceId", "microphoneChainId", "gainReferenceId", "role", "evidence", "sourceDescription"})
        if (!text (v[name])) return reject();
    FrontalReferenceMeasurement m;
    m.measurementId = v["measurementId"].toString(); m.listenerId = v["listenerId"].toString();
    m.referenceId = v["referenceId"].toString(); m.microphoneChainId = v["microphoneChainId"].toString();
    m.gainReferenceId = v["gainReferenceId"].toString(); m.role = v["role"].toString();
    m.evidence = v["evidence"].toString(); m.sourceDescription = v["sourceDescription"].toString();
    const auto* ears = v["ears"].getArray();
    if (!ears || ears->size() != 2) return reject();
    for (int e = 0; e < 2; ++e)
    {
        const auto& ear = (*ears)[e]; const auto* points = ear["points"].getArray();
        if (!shape (ear, 2) || ear["ear"].toString() != (e == 0 ? "left" : "right")
            || !points || points->size() < 2 || points->size() > (int) maximumPoints) return reject();
        for (const auto& row : *points)
        {
            const auto* p = row.getArray();
            if (!p || p->size() != 2 || !number ((*p)[0], .01, 24000) || !number ((*p)[1], -200, 200)) return reject();
            m.ears[(size_t)e].frequencyHz.push_back ((double) (*p)[0]); m.ears[(size_t)e].db.push_back ((double) (*p)[1]);
        }
    }
    if (!validMeasurement (m, error)) return false;
    output = std::move (m); return true;
}
bool readFrontalMeasurement (const juce::File& file, FrontalReferenceMeasurement& output, juce::String& error,
                            const std::function<bool()>& cancelled)
{
    error.clear();
    if (stop (cancelled)) { error = "Personal reference import cancelled."; return false; }
    juce::FileInputStream stream (file);
    if (!stream.openedOk())
    { error = "Personal reference measurement must be an existing JSON file of at most 1 MiB."; return false; }
    // Read one bounded byte snapshot from this handle. A growing/replaced path
    // must not turn a prior size check into an unbounded loadFileAsString().
    constexpr int maximumBytes = 1024*1024;
    juce::MemoryBlock snapshot;
    stream.readIntoMemoryBlock (snapshot, maximumBytes+1);
    if (stream.getStatus().failed() || snapshot.getSize() == 0 || snapshot.getSize() > (size_t) maximumBytes)
    { error = "Personal reference import failed or exceeds the 1 MiB snapshot limit."; return false; }
    if (stop (cancelled)) { error = "Personal reference import cancelled."; return false; }
    const auto json = juce::String::createStringFromData (snapshot.getData(), (int) snapshot.getSize());
    if (!boundedJson (json, cancelled, error)) return false;
    juce::var value;
    if (juce::JSON::parse (json, value).failed())
    { error = "Personal reference measurement contains malformed JSON."; return false; }
    FrontalReferenceMeasurement candidate;
    if (!deserialiseFrontalMeasurement (value, candidate, error)) return false;
    if (stop (cancelled)) { error = "Personal reference import cancelled."; return false; }
    output = std::move (candidate); return true;
}
juce::var serialiseFrontalReference (const FrontalHeadphoneReference& pair)
{
    juce::String error;
    if (!validateFrontalReference (pair, error)) return {};
    auto* object = new juce::DynamicObject;
    object->setProperty ("schema", "sparc.frontal-headphone-reference"); object->setProperty ("version", 1);
    object->setProperty ("frontal", serialiseFrontalMeasurement (pair.frontal));
    object->setProperty ("headphone", serialiseFrontalMeasurement (pair.headphone));
    return juce::var (object);
}
bool deserialiseFrontalReference (const juce::var& v, FrontalHeadphoneReference& output, juce::String& error)
{
    error.clear(); FrontalHeadphoneReference candidate;
    if (!shape (v, 4) || v["schema"].toString() != "sparc.frontal-headphone-reference" || !number (v["version"], 1, 1))
    { error = "Unsupported personal frontal reference schema."; return false; }
    if (!deserialiseFrontalMeasurement (v["frontal"], candidate.frontal, error)
        || !deserialiseFrontalMeasurement (v["headphone"], candidate.headphone, error)
        || !validateFrontalReference (candidate, error)) return false;
    output = std::move (candidate); return true;
}
bool validateFrontalReference (const FrontalHeadphoneReference& pair, juce::String& error)
{
    error.clear(); const auto& f = pair.frontal; const auto& h = pair.headphone;
    if (!validMeasurement (f, error) || !validMeasurement (h, error)) return false;
    if (f.role != "frontal-flat-direct" || h.role != "worn-headphone" || f.measurementId == h.measurementId)
    { error = "Select distinct frontal-flat-direct and worn-headphone measurements in the correct roles."; return false; }
    if (f.listenerId != h.listenerId || f.referenceId != h.referenceId || f.microphoneChainId != h.microphoneChainId
        || f.gainReferenceId != h.gainReferenceId || f.evidence != h.evidence)
    { error = "Frontal/headphone measurements must match listener, fixed probe placement, microphone chain, gain reference and evidence type."; return false; }
    double low = .01, high = 24000;
    for (const auto* m : {&f, &h}) for (const auto& ear : m->ears)
    { low = std::max (low, ear.frequencyHz.front()); high = std::min (high, ear.frequencyHz.back()); }
    if (high < 2*low) { error = "All four ear responses need at least one octave of common measured coverage."; return false; }
    return true;
}
bool sampleFrontalReference (const FrontalHeadphoneReference& pair, const std::vector<double>& grid,
                            double low, double high, FrontalReferenceBanks& output, juce::String& error,
                            const std::function<bool()>& cancelled)
{
    error.clear();
    if (stop (cancelled)) { error = "Personal reference design cancelled."; return false; }
    if (!validateFrontalReference (pair, error)) return false;
    FrontalReferenceBanks result; result.coverageLowHz = .01; result.coverageHighHz = 24000;
    for (const auto* m : {&pair.frontal, &pair.headphone}) for (const auto& ear : m->ears)
    { result.coverageLowHz = std::max (result.coverageLowHz, ear.frequencyHz.front()); result.coverageHighHz = std::min (result.coverageHighHz, ear.frequencyHz.back()); }
    if (!std::isfinite (low) || !std::isfinite (high) || low <= 0 || std::min (high, result.coverageHighHz) < 2*std::max (low, result.coverageLowHz) || grid.size() < 2)
    { error = "Personal reference and correction range need at least one octave of common coverage."; return false; }
    for (size_t i = 0; i < grid.size(); ++i)
    {
        if (stop (cancelled)) { error = "Personal reference design cancelled."; return false; }
        if (!std::isfinite (grid[i]) || grid[i] <= 0 || (i && grid[i] <= grid[i-1]))
        { error = "Personal reference design needs an increasing finite frequency grid."; return false; }
        for (size_t ear = 0; ear < 2; ++ear)
        { result.measuredDb[ear+1].push_back (at (pair.headphone.ears[ear], grid[i])); result.targetDb[ear+1].push_back (at (pair.frontal.ears[ear], grid[i])); }
        result.measuredDb[0].push_back (.5*(result.measuredDb[1].back()+result.measuredDb[2].back()));
        result.targetDb[0].push_back (.5*(result.targetDb[1].back()+result.targetDb[2].back()));
    }
    output = std::move (result); return true;
}
bool normaliseFrontalReferenceBanks (FrontalReferenceBanks& banks, const std::vector<double>& grid,
                                    double low, double high, double& measured, double& target, juce::String& error)
{
    error.clear(); std::vector<double> m, t;
    if (!std::isfinite (low) || !std::isfinite (high) || low <= 0 || high <= low
        || !std::isfinite (banks.coverageLowHz) || !std::isfinite (banks.coverageHighHz)
        || banks.coverageLowHz <= 0 || std::min (high, banks.coverageHighHz) < 2*std::max (low, banks.coverageLowHz) || grid.size() < 2)
    { error = "Invalid personal reference normalization range or coverage."; return false; }
    for (size_t i = 0; i < grid.size(); ++i)
        if (!std::isfinite (grid[i]) || grid[i] <= 0 || (i && grid[i] <= grid[i-1]))
        { error = "Invalid personal reference normalization frequency grid."; return false; }
    for (const auto* values : {&banks.measuredDb, &banks.targetDb}) for (const auto& bank : *values)
        if (bank.size() != grid.size() || std::any_of (bank.begin(), bank.end(), [] (double d) { return !std::isfinite (d) || d <= -200 || d > 200; }))
        { error = "Invalid personal reference bank sizes or values."; return false; }
    for (size_t i = 0; i < grid.size(); ++i)
        if (grid[i] >= std::max (low, banks.coverageLowHz) && grid[i] <= std::min (high, banks.coverageHighHz))
        { m.push_back (.5*(banks.measuredDb[1][i]+banks.measuredDb[2][i])); t.push_back (.5*(banks.targetDb[1][i]+banks.targetDb[2][i])); }
    if (m.empty()) { error = "No personal reference samples inside measured correction coverage."; return false; }
    const auto median = [] (std::vector<double>& v) { std::sort (v.begin(), v.end()); return .5*(v[(v.size()-1)/2]+v[v.size()/2]); };
    measured = median (m); target = median (t);
    for (size_t ear = 1; ear < 3; ++ear)
        for (size_t i = 0; i < grid.size(); ++i)
        { banks.measuredDb[ear][i] -= measured; banks.targetDb[ear][i] -= target; }
    for (size_t i = 0; i < grid.size(); ++i)
    { banks.measuredDb[0][i] = .5*(banks.measuredDb[1][i]+banks.measuredDb[2][i]); banks.targetDb[0][i] = .5*(banks.targetDb[1][i]+banks.targetDb[2][i]); }
    return true;
}
}
