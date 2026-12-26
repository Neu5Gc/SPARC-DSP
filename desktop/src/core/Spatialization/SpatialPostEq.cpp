#include "SpatialPostEq.h"
#include "FftPlanCache.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <limits>
#include <memory>

namespace xtc::spatial
{
namespace
{
constexpr double sampleRate = 48000.0;
constexpr size_t maximumIrSamples = 262144;
bool cancelled (const std::function<bool()>& c) { return c && c(); }
bool within (double x, double lo, double hi) { return std::isfinite (x) && x >= lo && x <= hi; }
bool numeric (const juce::var& v) { return v.isDouble() || v.isInt() || v.isInt64(); }
bool number (const juce::var& v, double lo, double hi)
{ return numeric (v) && within ((double) v, lo, hi); }
bool integer (const juce::var& v, int lo, int hi)
{ return number (v, lo, hi) && std::floor ((double) v) == (double) v; }
bool validBand (const PeqBandConfig& b)
{ return (int) b.type >= 0 && (int) b.type <= (int) PeqBandType::lowPass
    && within (b.frequencyHz, 10, 21600) && within (b.q, .1, 100) && within (b.gainDb, -120, 24); }
bool validSettings (const SpatialPostEqSettings& s, juce::String& error)
{
    for (const auto& bank : s.manual)
        if (! within (bank.gainDb, -120, 24) || bank.bands.size() > 32
            || std::any_of (bank.bands.begin(), bank.bands.end(), [] (const auto& b) { return ! validBand (b); }))
        { error = "Post EQ manual banks require finite gain, at most 32 stable PEQ bands, 10..21600 Hz and Q 0.1..100."; return false; }
    const auto& h = s.headphone;
    if (h.leftChannel < 0 || h.leftChannel > 63 || h.rightChannel < 0 || h.rightChannel > 63
        || ! within (h.lowHz, 10, 21600) || ! within (h.highHz, 10, 21600) || h.lowHz >= h.highHz
        || ! within (h.maximumBoostDb, 0, 12) || ! within (h.maximumCutDb, 0, 36)
        || ! within (h.smoothingOctaves, 1.0/48.0, 1.0) || h.maximumBands < 1 || h.maximumBands > 24
        || h.impulseFile.length() > 32768 || h.targetCurveFile.length() > 32768 || h.transferCurveFile.length() > 32768)
    { error = "Invalid headphone inverse range, smoothing, gain limits, file path or 1..24-band budget."; return false; }
    if (h.referenceIdentity.length() > 512 || h.referenceSite.length() > 2048
        || h.referenceSiteFile.length() > 32768 || h.personalReferenceFile.length() > 32768)
    { error = "Headphone reference identity, provenance or path is too long."; return false; }
    if (h.referencePairEnabled && (h.referenceIdentity.trim().isEmpty() || h.referenceSite.trim().isEmpty()
        || h.referenceSiteFile.isEmpty() || h.personalReferenceFile.isEmpty()))
    { error = "Personal reference conversion needs both measurements, the same reference headphone identity, and the shared site / measurement setup."; return false; }
    if (h.referencePairEnabled && (h.targetCurveFile.isNotEmpty() || h.transferCurveFile.isNotEmpty()))
    { error = "Personal reference conversion uses the personal ear-microphone flat target. Clear the site/legacy target and precomputed transfer first; these reference domains cannot be mixed."; return false; }
    if (h.frontalReference && !validateFrontalReference (*h.frontalReference, error)) return false;
    if ((h.frontalReferenceEnabled || h.ordinaryStereoInputConfirmed) && !h.frontalReference)
    { error = "Personal frontal correction requires both embedded reference measurements."; return false; }
    if (h.frontalReferenceEnabled && (s.linked || !h.ordinaryStereoInputConfirmed || h.referencePairEnabled
        || h.targetCurveFile.isNotEmpty() || h.transferCurveFile.isNotEmpty()))
    { error = "Personal frontal correction requires Separate L/R, an ordinary stereo input declaration, and no site-reference estimate, common target or legacy transfer."; return false; }
    return true;
}
PostEqBiquad coefficient (const PeqBandConfig& band)
{
    using C = juce::dsp::IIR::Coefficients<double>;
    C::Ptr c;
    const auto gain = std::pow (10.0, band.gainDb / 20.0);
    switch (band.type)
    {
        case PeqBandType::bell: c = C::makePeakFilter (sampleRate, band.frequencyHz, band.q, gain); break;
        case PeqBandType::lowShelf: c = C::makeLowShelf (sampleRate, band.frequencyHz, band.q, gain); break;
        case PeqBandType::highShelf: c = C::makeHighShelf (sampleRate, band.frequencyHz, band.q, gain); break;
        case PeqBandType::notch: c = C::makeNotch (sampleRate, band.frequencyHz, band.q); break;
        case PeqBandType::highPass: c = C::makeHighPass (sampleRate, band.frequencyHz, band.q); break;
        case PeqBandType::lowPass: c = C::makeLowPass (sampleRate, band.frequencyHz, band.q); break;
    }
    const auto* p = c->getRawCoefficients(); return { p[0], p[1], p[2], p[3], p[4] };
}
bool stable (const PostEqBiquad& c)
{
    for (auto x : { c.b0, c.b1, c.b2, c.a1, c.a2 }) if (! std::isfinite (x) || std::abs (x) > 1.e12) return false;
    const auto discriminant = std::sqrt (std::complex<double> (c.a1*c.a1 - 4*c.a2, 0));
    return std::abs ((-c.a1 + discriminant) * .5) < 1 - 1.e-12
        && std::abs ((-c.a1 - discriminant) * .5) < 1 - 1.e-12;
}
double responseDb (const PostEqBiquad& c, std::complex<double> z)
{
    const auto h = (c.b0 + c.b1*z + c.b2*z*z) / (1.0 + c.a1*z + c.a2*z*z);
    return 20 * std::log10 (std::max (1.e-30, std::abs (h)));
}
double bankDb (const std::vector<PostEqBiquad>& bank, double f)
{
    const auto z = std::polar (1.0, -juce::MathConstants<double>::twoPi * f / sampleRate);
    double result = 0; for (const auto& c : bank) result += responseDb (c, z); return result;
}
struct Curve { std::vector<double> hz, db; };
juce::StringArray curveFields (const juce::String& line)
{
    const bool csv = line.containsChar (',');
    auto parts = juce::StringArray::fromTokens (line, csv ? "," : " \t", "");
    if (csv) parts.trim(); // Empty fields still own a column, including before FRD phase.
    else parts.removeEmptyStrings();
    return parts;
}
bool readCurve (const juce::String& name, Curve& curve, juce::String& error)
{
    if (name.isEmpty()) return true;
    const juce::File file (name);
    if (! file.existsAsFile() || file.getSize() > 1024*1024)
    { error = "Target/transfer curve must be an existing text file of at most 1 MiB."; return false; }
    const auto lines = juce::StringArray::fromLines (file.loadFileAsString());
    int columns = 0;
    for (auto line : lines)
    {
        line = line.trim();
        if (line.isEmpty() || line.startsWithChar ('#') || line.startsWithChar (';') || line.startsWithChar ('*')) continue;
        for (const auto marker : { '#', ';' }) { const auto pos = line.indexOfChar (marker); if (pos >= 0) line = line.substring (0, pos); }
        const auto parts = curveFields (line);
        if ((parts.size() != 2 && !(parts.size() == 3 && file.hasFileExtension ("frd")))
            || (columns && columns != parts.size()))
        { error = juce::String::fromUTF8 ("Hz와 dB 두 열을 사용하세요. FRD는 세 번째 열에 위상을 쓸 수 있습니다."); return false; }
        columns = parts.size();
        const auto parse = [] (const juce::String& text, double& value)
        { const auto bytes = text.toStdString(); char* end = nullptr; value = std::strtod (bytes.c_str(), &end);
          return end != bytes.c_str() && *end == 0 && std::isfinite (value); };
        double hz = 0, db = 0, phase = 0;
        if (columns == 3 && ! parse (parts[2], phase))
        { error = juce::String::fromUTF8 ("FRD의 세 번째 열에 위상 숫자를 입력하세요."); return false; }
        if (! parse (parts[0], hz) || ! parse (parts[1], db) || ! within (hz, .01, 1000000) || ! within (db, -240, 240)
            || (! curve.hz.empty() && hz <= curve.hz.back()) || curve.hz.size() >= 16384)
        { error = "Target/transfer frequencies must increase strictly; dB and frequency values must be finite and bounded."; return false; }
        curve.hz.push_back (hz); curve.db.push_back (db);
    }
    if (curve.hz.size() < 2) { error = "Target/transfer curve needs at least two frequency/dB rows."; return false; }
    return true;
}
bool readHeadphoneMagnitude(const juce::File& file,std::array<Curve,2>& curves,juce::String& error,const std::function<bool()>& cancel)
{
    if(!file.existsAsFile()||file.getSize()>1024*1024){error="Headphone CSV/TXT must exist and be at most 1 MiB.";return false;}
    const auto parse=[](const juce::String& text,double& value){const auto bytes=text.toStdString();char* end=nullptr;value=std::strtod(bytes.c_str(),&end);return end!=bytes.c_str()&&*end==0&&std::isfinite(value);};
    int columns=0;bool header=false,phase=false;
    for(auto line:juce::StringArray::fromLines(file.loadFileAsString()))
    {
        if(cancelled(cancel)){error="Headphone CSV load cancelled.";return false;}
        line=line.trim();if(line.isEmpty())continue;
        const bool comment=line.startsWithChar('#')||line.startsWithChar(';')||line.startsWithChar('*');
        const auto labels=line.substring(comment?1:0).removeCharacters(" ,\t").toLowerCase();
        if(labels=="freq(hz)spl(db)phase(degrees)"||labels=="frequency(hz)spl(db)phase(degrees)")
        {
            if(header||!curves[0].hz.empty()){error=juce::String::fromUTF8("파일 맨 앞에 열 제목을 한 번만 지정하세요.");return false;}
            header=phase=true;columns=3;continue;
        }
        if(comment)continue;
        const auto parts=curveFields(line);
        for(const auto& part:parts)if(part.isEmpty()){error="Missing headphone CSV field.";return false;}

        const bool hasHeader=parts.size()>0&&(parts[0].equalsIgnoreCase("frequencyHz")||parts[0].equalsIgnoreCase("Hz"));
        if(hasHeader)
        {
            if(header||!curves[0].hz.empty()||(parts.size()!=2&&parts.size()!=3)||!parts[1].equalsIgnoreCase("leftDb")||(parts.size()==3&&!parts[2].equalsIgnoreCase("rightDb")))
            {error=juce::String::fromUTF8("열 제목을 frequencyHz,leftDb 또는 frequencyHz,leftDb,rightDb로 지정하세요.");return false;}
            header=true;columns=parts.size();continue;
        }
        if((parts.size()!=2&&parts.size()!=3)||(columns!=0&&parts.size()!=columns)||(parts.size()==3&&!header))
        {error=juce::String::fromUTF8("양귀는 frequencyHz,leftDb,rightDb 제목을 사용하세요. REW는 위상을 빼고 주파수와 음압 두 열로 저장하세요.");return false;}
        columns=parts.size();double hz=0,left=0,right=0;
        if(!parse(parts[0],hz)||!parse(parts[1],left)||(columns==3&&!parse(parts[2],right))||!within(hz,.01,24000)||!within(left,-240,240)||(!phase&&!within(right,-240,240))||(!curves[0].hz.empty()&&hz<=curves[0].hz.back())||curves[0].hz.size()>=16384)
        {error="Headphone magnitude requires strictly increasing finite Hz and finite dB (no duplicate rows).";return false;}
        if(columns==2||phase)right=left;
        curves[0].hz.push_back(hz);curves[1].hz.push_back(hz);curves[0].db.push_back(left);curves[1].db.push_back(right);
    }
    if(curves[0].hz.size()<2){error="Headphone magnitude requires at least two rows.";return false;}
    return true;
}

// New reference imports accept an explicit mono/stereo personal measurement.
// Multichannel files require export of the intended ear pair; no channel guessing.
bool readPersonalReference(const juce::File& file, std::array<Curve,2>& curves,
    const std::vector<double>& grid, juce::String& error, const std::function<bool()>& cancel)
{
    if(file.hasFileExtension("csv;txt"))return readHeadphoneMagnitude(file,curves,error,cancel);
    juce::AudioFormatManager manager;manager.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(manager.createReaderFor(file));
    if(!reader||reader->sampleRate!=sampleRate||reader->numChannels<1||reader->numChannels>2
        ||reader->lengthInSamples<1||reader->lengthInSamples>(juce::int64)maximumIrSamples)
    {error="Personal reference must be a 48 kHz mono/stereo WAV or Hz,leftDb[,rightDb] CSV. Export the intended ear pair from multichannel WAV first.";return false;}
    juce::AudioBuffer<float> audio(2,(int)reader->lengthInSamples);
    if(!reader->read(&audio,0,audio.getNumSamples(),0,true,reader->numChannels==2))
    {error="Could not read the personal reference measurement.";return false;}
    if(reader->numChannels==1)audio.copyFrom(1,0,audio,0,0,audio.getNumSamples());
    int size=65536,order=16;while(size<audio.getNumSamples()*2){size*=2;++order;}
    const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();std::vector<std::complex<float>> time((size_t)size),bins((size_t)size);
    for(int ear=0;ear<2;++ear)
    {
        if(cancelled(cancel)){error="Personal reference load cancelled.";return false;}
        std::fill(time.begin(),time.end(),std::complex<float>{});double energy=0;
        for(int n=0;n<audio.getNumSamples();++n)
        {const float v=audio.getSample(ear,n);if(!std::isfinite(v)){error="Nonfinite personal reference.";return false;}time[(size_t)n]={v,0};energy+=(double)v*v;}
        if(energy<=0){error="Silent personal reference cannot define a conversion.";return false;}
        fft.perform(time.data(),bins.data(),false);curves[(size_t)ear].hz=grid;
        for(double f:grid)
        {const double bin=f*size/sampleRate;const size_t n=(size_t)bin;const double a=bin-n;
            const auto lo=(double)std::abs(bins[n]),hi=(double)std::abs(bins[n+1]);
            if(!std::isfinite(lo)||!std::isfinite(hi)){error="Nonfinite personal reference spectrum.";return false;}
            curves[(size_t)ear].db.push_back((1-a)*20*std::log10(std::max(1.e-30,lo))
                +a*20*std::log10(std::max(1.e-30,hi)));}
    }
    return true;
}
double curveAt (const Curve& curve, double f)
{
    if (curve.hz.empty()) return 0;
    const auto it = std::lower_bound (curve.hz.begin(), curve.hz.end(), f);
    if (it == curve.hz.begin()) return curve.db.front();
    if (it == curve.hz.end()) return curve.db.back();
    const auto i = (size_t) (it - curve.hz.begin());
    const auto t = std::log (f / curve.hz[i - 1]) / std::log (curve.hz[i] / curve.hz[i - 1]);
    return curve.db[i - 1]*(1-t) + curve.db[i]*t;
}
std::vector<double> smooth (const std::vector<double>& frequency, const std::vector<double>& db, double octaves,
                           double trebleOctaves = 0)
{
    auto result = db;
    for (size_t i = 0; i < frequency.size(); ++i)
    {
        // Broaden the estimate across 4..8 kHz without reducing inverse strength.
        const auto t = std::clamp (std::log2 (frequency[i] / 4000.0), 0.0, 1.0);
        const auto width = octaves + t*t*(3-2*t)*(std::max (octaves, trebleOctaves)-octaves);
        const auto sigma = width / 2.3548200450309493;
        double sum = 0, weights = 0;
        for (size_t j = 0; j < frequency.size(); ++j)
        {
            const auto u = std::log2 (frequency[j] / frequency[i]) / sigma;
            if (std::abs (u) > 3) continue;
            const auto w = std::exp (-.5*u*u); sum += w*db[j]; weights += w;
        }
        result[i] = sum / weights;
    }
    return result;
}
double curtain (double f, double low, double high)
{
    if (f <= low*.5 || f >= high*2) return 0;
    if (f >= low && f <= high) return 1;
    const auto x = f < low ? std::log2 (f/(low*.5)) : std::log2 (high*2/f);
    return x*x*(3-2*x);
}
std::vector<PeqBandConfig> fit (const std::vector<double>& frequency, const std::vector<double>& desired,
    const HeadphoneInverseSettings& settings, const std::function<bool()>& cancel)
{
    std::vector<PeqBandConfig> bands;
    std::vector<double> current (frequency.size(), 0), trial (frequency.size());
    std::vector<std::complex<double>> z;
    for (auto f : frequency) z.push_back (std::polar (1.0, -juce::MathConstants<double>::twoPi*f/sampleRate));
    double score = 0; for (auto d : desired) score += d*d;
    for (int iteration = 0; iteration < settings.maximumBands; ++iteration)
    {
        if (cancelled (cancel)) return {};
        std::vector<size_t> order (frequency.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort (order.begin(), order.end(), [&] (size_t a, size_t b)
        { return std::abs (desired[a]-current[a]) > std::abs (desired[b]-current[b]); });
        std::vector<size_t> centres;
        for (auto i : order)
        {
            if (frequency[i] < settings.lowHz || frequency[i] > settings.highHz || std::abs (desired[i]-current[i]) < .15) continue;
            bool close = false;
            for (auto old : centres) close |= std::abs (std::log2 (frequency[i]/frequency[old])) < 1.0/6.0;
            if (! close) centres.push_back (i);
            if (centres.size() == 4) break;
        }
        PeqBandConfig best; bool found = false; auto bestScore = score;
        for (auto center : centres) for (const auto offset : { -1.0/24.0, 0.0, 1.0/24.0 })
            for (const auto q : { .35, .5, .70710678, 1.0, 1.41421356, 2.0, 4.0, 8.0 })
                for (const auto amount : { .5, .75, 1.0 })
                {
                    if (cancelled (cancel)) return {};
                    PeqBandConfig candidate; candidate.enabled = true; candidate.type = PeqBandType::bell;
                    candidate.frequencyHz = std::clamp (frequency[center]*std::exp2 (offset), settings.lowHz, settings.highHz);
                    candidate.q = q; candidate.gainDb = std::clamp ((desired[center]-current[center])*amount,
                        -settings.maximumCutDb, settings.maximumBoostDb);
                    if (candidate.gainDb > 0 && q > 2.0) continue; // No narrow null boosts.
                    if (std::abs (candidate.gainDb) < .1) continue;
                    const auto c = coefficient (candidate); if (! stable (c)) continue;
                    double candidateScore = 0; bool allowed = true;
                    for (size_t i = 0; i < frequency.size(); ++i)
                    {
                        trial[i] = current[i] + responseDb (c, z[i]);
                        if (trial[i] > settings.maximumBoostDb + .005 || trial[i] < -settings.maximumCutDb - .005)
                        { allowed = false; break; }
                        const auto error = desired[i]-trial[i]; candidateScore += error*error;
                    }
                    if (allowed && candidateScore < bestScore)
                    { best = candidate; bestScore = candidateScore; found = true; }
                }
        if (! found || score-bestScore < std::max (.001, score*.0001)) break;
        bands.push_back (best); const auto c = coefficient (best);
        for (size_t i = 0; i < frequency.size(); ++i) current[i] += responseDb (c, z[i]);
        score = bestScore;
    }
    return bands;
}
}

juce::var serialisePostEq (const SpatialPostEqSettings& settings)
{
    auto* root = new juce::DynamicObject(); juce::var result (root);
    root->setProperty ("version", 1); root->setProperty ("enabled", settings.enabled); root->setProperty ("linked", settings.linked);
    juce::Array<juce::var> banks;
    for (const auto& bank : settings.manual)
    {
        auto* item = new juce::DynamicObject(); item->setProperty ("gainDb", bank.gainDb); juce::Array<juce::var> bands;
        for (const auto& band : bank.bands)
        {
            auto* b = new juce::DynamicObject(); b->setProperty ("enabled", band.enabled); b->setProperty ("type", (int) band.type);
            b->setProperty ("frequencyHz", band.frequencyHz); b->setProperty ("gainDb", band.gainDb); b->setProperty ("q", band.q); bands.add (juce::var (b));
        }
        item->setProperty ("bands", bands); banks.add (juce::var (item));
    }
    root->setProperty ("manual", banks); const auto& h = settings.headphone;
    auto* item = new juce::DynamicObject(); item->setProperty ("enabled", h.enabled);
    item->setProperty ("impulseFile", h.impulseFile); item->setProperty ("targetCurveFile", h.targetCurveFile); item->setProperty ("transferCurveFile", h.transferCurveFile);
    item->setProperty ("leftChannel", h.leftChannel); item->setProperty ("rightChannel", h.rightChannel);
    item->setProperty ("lowHz", h.lowHz); item->setProperty ("highHz", h.highHz);
    item->setProperty ("maximumBoostDb", h.maximumBoostDb); item->setProperty ("maximumCutDb", h.maximumCutDb);
    item->setProperty ("smoothingOctaves", h.smoothingOctaves); item->setProperty ("maximumBands", h.maximumBands);
    if(h.managedPolicy){item->setProperty("managedPolicy",true);item->setProperty("conservativeTreble",h.conservativeTreble);}
    if(h.referencePairEnabled||h.referenceIdentity.isNotEmpty()||h.referenceSite.isNotEmpty()
        ||h.referenceSiteFile.isNotEmpty()||h.personalReferenceFile.isNotEmpty())
    {
        auto* pair=new juce::DynamicObject;pair->setProperty("enabled",h.referencePairEnabled);
        pair->setProperty("identity",h.referenceIdentity);pair->setProperty("site",h.referenceSite);
        pair->setProperty("siteFile",h.referenceSiteFile);pair->setProperty("personalFile",h.personalReferenceFile);
        item->setProperty("referencePair",pair);
    }
    if(h.frontalReference || h.frontalReferenceEnabled || h.ordinaryStereoInputConfirmed)
    {
        auto* frontal=new juce::DynamicObject;
        frontal->setProperty("enabled",h.frontalReferenceEnabled);
        frontal->setProperty("ordinaryStereoInputConfirmed",h.ordinaryStereoInputConfirmed);
        frontal->setProperty("data",h.frontalReference?serialiseFrontalReference(*h.frontalReference):juce::var{});
        item->setProperty("frontalReference",frontal);
    }
    root->setProperty ("headphone", juce::var (item)); return result;
}
bool deserialisePostEq (const juce::var& value, SpatialPostEqSettings& result, juce::String& error)
{
    error.clear(); SpatialPostEqSettings candidate;
    if (value.isVoid() || value.isUndefined()) { result = candidate; return true; } // Absent field in old state.
    const auto reject = [&] { error = "Invalid or unsupported post-EQ settings; existing settings were preserved."; return false; };
    if (! value.isObject() || ! integer (value["version"], 1, 1) || ! value["enabled"].isBool() || ! value["linked"].isBool()) return reject();
    candidate.enabled = (bool) value["enabled"]; candidate.linked = (bool) value["linked"];
    const auto* banks = value["manual"].getArray(); if (banks == nullptr || banks->size() != 3) return reject();
    for (int i = 0; i < 3; ++i)
    {
        const auto& bank = (*banks)[i]; const auto* bands = bank["bands"].getArray();
        if (! bank.isObject() || ! number (bank["gainDb"], -120, 24) || ! bands || bands->size() > 32) return reject();
        auto& target = candidate.manual[(size_t) i]; target.gainDb = (double) bank["gainDb"];
        for (const auto& b : *bands)
        {
            if (! b.isObject() || ! b["enabled"].isBool() || ! integer (b["type"], 0, (int) PeqBandType::lowPass)
                || ! number (b["frequencyHz"], 10, 21600) || ! number (b["gainDb"], -120, 24) || ! number (b["q"], .1, 100)) return reject();
            target.bands.push_back ({ (bool) b["enabled"], (PeqBandType) (int) b["type"], (double) b["frequencyHz"], (double) b["gainDb"], (double) b["q"] });
        }
    }
    const auto& h = value["headphone"]; auto& target = candidate.headphone;
    if (! h.isObject() || ! h["enabled"].isBool() || ! h["impulseFile"].isString() || ! h["targetCurveFile"].isString() || ! h["transferCurveFile"].isString()
        || ! integer (h["leftChannel"], 0, 63) || ! integer (h["rightChannel"], 0, 63)
        || ! number (h["lowHz"], 10, 21600) || ! number (h["highHz"], 10, 21600)
        || ! number (h["maximumBoostDb"], 0, 12) || ! number (h["maximumCutDb"], 0, 36)
        || ! number (h["smoothingOctaves"], 1.0/48, 1) || ! integer (h["maximumBands"], 1, 24)) return reject();
    target.enabled = (bool) h["enabled"]; target.impulseFile = h["impulseFile"].toString(); target.targetCurveFile = h["targetCurveFile"].toString(); target.transferCurveFile = h["transferCurveFile"].toString();
    target.leftChannel = (int) h["leftChannel"]; target.rightChannel = (int) h["rightChannel"];
    target.lowHz = (double) h["lowHz"]; target.highHz = (double) h["highHz"];
    target.maximumBoostDb = (double) h["maximumBoostDb"]; target.maximumCutDb = (double) h["maximumCutDb"];
    target.smoothingOctaves = (double) h["smoothingOctaves"]; target.maximumBands = (int) h["maximumBands"];
    if(h.hasProperty("managedPolicy"))
    {
        if(!h["managedPolicy"].isBool()||!(bool)h["managedPolicy"]||!h["conservativeTreble"].isBool())return reject();
        target.managedPolicy=true;target.conservativeTreble=(bool)h["conservativeTreble"];
    }
    else if(h.hasProperty("conservativeTreble"))return reject();
    if(h.hasProperty("referencePair"))
    {
        const auto pair=h["referencePair"];
        if(pair.getDynamicObject()==nullptr||pair.getDynamicObject()->getProperties().size()!=5||!pair["enabled"].isBool()
            ||!pair["identity"].isString()||!pair["site"].isString()||!pair["siteFile"].isString()||!pair["personalFile"].isString())return reject();
        target.referencePairEnabled=(bool)pair["enabled"];target.referenceIdentity=pair["identity"].toString();
        target.referenceSite=pair["site"].toString();target.referenceSiteFile=pair["siteFile"].toString();target.personalReferenceFile=pair["personalFile"].toString();
    }
    if(h.hasProperty("frontalReference"))
    {
        const auto frontal=h["frontalReference"];
        if(frontal.getDynamicObject()==nullptr||frontal.getDynamicObject()->getProperties().size()!=3
            ||!frontal["enabled"].isBool()||!frontal["ordinaryStereoInputConfirmed"].isBool())return reject();
        FrontalHeadphoneReference data;
        if(!deserialiseFrontalReference(frontal["data"],data,error))return false;
        target.frontalReference=std::move(data);target.frontalReferenceEnabled=(bool)frontal["enabled"];
        target.ordinaryStereoInputConfirmed=(bool)frontal["ordinaryStereoInputConfirmed"];
    }
    if (! validSettings (candidate, error)) return false;
    result = std::move (candidate); return true;
}
bool validatePostEqFilters (const std::array<std::vector<PostEqBiquad>,3>& banks, juce::String& error)
{
    error.clear();
    for (const auto& bank : banks)
    {
        if (bank.size() > 64) { error = "Post-EQ bank exceeds 64 prepared biquad stages."; return false; }
        for (const auto& c : bank) if (! stable (c)) { error = "Post-EQ coefficients are nonfinite, unbounded or have an unstable pole."; return false; }
    }
    return true;
}

bool validatePostEqSourceContext (const SpatialPostEqSettings& settings, PostEqSourceContext context, juce::String& error)
{
    error.clear();
    if(!settings.enabled||!settings.headphone.enabled||!settings.headphone.frontalReferenceEnabled)return true;
    if(!validSettings(settings,error))return false;
    if(!settings.headphone.ordinaryStereoInputConfirmed
        ||(context!=PostEqSourceContext::offlineFrontalStereoAuthoring&&context!=PostEqSourceContext::dryStereoHeadphones))
    {error="Personal frontal correction supports declared ordinary stereo through Spatial Bypass only. BRIR/HRTF/processed or unknown input references are not supported; the previous correction is retained.";return false;}
    return true;
}
SpatialPostEqDesign designSpatialPostEq (const SpatialPostEqSettings& settings, bool headphones,
    const std::function<bool()>& shouldCancel, PostEqSourceContext sourceContext)
{
    SpatialPostEqDesign result;
    const auto fail = [&] (const juce::String& message)
    { result.error = message; for (auto& bank : result.filters) bank.clear(); return result; };
    if (! validSettings (settings, result.error)) return result;
    if (headphones && !validatePostEqSourceContext(settings,sourceContext,result.error)) return result;
    if (cancelled (shouldCancel)) return fail ("Post-EQ design cancelled.");
    if (! settings.enabled) { result.report = "Post EQ disabled: identity; saved banks and headphone profile retained."; return result; }
    for (int i = 0; ; ++i)
    { const auto f = 10.0*std::exp2 (i/96.0); if (f >= 21600) break; result.frequencyHz.push_back (f); }
    result.frequencyHz.push_back (21600);
    const auto size = result.frequencyHz.size();
    for (size_t bank = 0; bank < 3; ++bank)
    { result.measuredDb[bank].assign (size, 0); result.targetDb[bank].assign (size, 0); result.predictedDb[bank].assign (size, 0); }
    const bool autoEnabled = headphones && settings.headphone.enabled;
    double reference = 0;
    if (autoEnabled)
    {
        auto h = settings.headphone;
        if(h.managedPolicy){h.lowHz=20;h.highHz=20000;h.maximumBoostDb=6;h.maximumCutDb=18;h.maximumBands=24;}
        const double trebleOctaves = h.managedPolicy ? (h.conservativeTreble ? 2.0/3.0 : 1.0/3.0) : 0;
        double coverageLow=0,coverageHigh=24000,frontalTargetReference=0;
        Curve target, transfer;
        if (!h.frontalReferenceEnabled && (! readCurve (h.targetCurveFile, target, result.error) || ! readCurve (h.transferCurveFile, transfer, result.error))) return result;
        const juce::File profile(h.impulseFile);
        const bool magnitudeFile=profile.hasFileExtension("csv;txt");
        if(h.frontalReferenceEnabled)
        {
            FrontalReferenceBanks banks;
            if(!sampleFrontalReference(*h.frontalReference,result.frequencyHz,h.lowHz,h.highHz,banks,result.error,shouldCancel))return result;
            coverageLow=banks.coverageLowHz;coverageHigh=banks.coverageHighHz;
            h.lowHz=std::max(h.lowHz,coverageLow);h.highHz=std::min(h.highHz,coverageHigh);
            for(size_t ear=1;ear<3;++ear)
            {
                banks.measuredDb[ear]=smooth(result.frequencyHz,banks.measuredDb[ear],h.smoothingOctaves,trebleOctaves);
                banks.targetDb[ear]=smooth(result.frequencyHz,banks.targetDb[ear],h.smoothingOctaves,trebleOctaves);
            }
            if(!normaliseFrontalReferenceBanks(banks,result.frequencyHz,h.lowHz,h.highHz,reference,frontalTargetReference,result.error))return result;
            result.measuredDb=std::move(banks.measuredDb);result.targetDb=std::move(banks.targetDb);
        }
        else if(h.referencePairEnabled)
        {
            if(!magnitudeFile)return fail("The site target response must be a magnitude CSV/TXT; a personal WAV is not a site measurement.");
            std::array<Curve,2> siteTarget,siteReference,personal;
            if(!readHeadphoneMagnitude(profile,siteTarget,result.error,shouldCancel)
                ||!readHeadphoneMagnitude(juce::File(h.referenceSiteFile),siteReference,result.error,shouldCancel)
                ||!readPersonalReference(juce::File(h.personalReferenceFile),personal,result.frequencyHz,result.error,shouldCancel))return result;
            for(const auto* pair:{&siteTarget,&siteReference,&personal})for(const auto& curve:*pair)
            {coverageLow=std::max(coverageLow,curve.hz.front());coverageHigh=std::min(coverageHigh,curve.hz.back());}
            h.lowHz=std::max(h.lowHz,coverageLow);h.highHz=std::min(h.highHz,coverageHigh);
            if(h.lowHz>=h.highHz||h.highHz/h.lowHz<2)return fail("Reference measurements need a shared frequency range of at least one octave inside the correction range.");
            for(size_t ear=0;ear<2;++ear)
            {
                for(size_t i=0;i<size;++i)
                {const auto f=result.frequencyHz[i];result.measuredDb[ear+1][i]=curveAt(siteTarget[ear],f)+curveAt(personal[ear],f)-curveAt(siteReference[ear],f);}
                result.measuredDb[ear+1]=smooth(result.frequencyHz,result.measuredDb[ear+1],h.smoothingOctaves,trebleOctaves);
            }
        }
        else if(magnitudeFile)
        {
            std::array<Curve,2> measured;
            if(!readHeadphoneMagnitude(profile,measured,result.error,shouldCancel))return result;
            for(size_t ear=0;ear<2;++ear)
            {
                for(size_t i=0;i<size;++i)result.measuredDb[ear+1][i]=curveAt(measured[ear],result.frequencyHz[i])+curveAt(transfer,result.frequencyHz[i]);
                result.measuredDb[ear+1]=smooth(result.frequencyHz,result.measuredDb[ear+1],h.smoothingOctaves,trebleOctaves);
            }
        }
        else
        {
        juce::AudioFormatManager manager; manager.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (manager.createReaderFor (juce::File (h.impulseFile)));
        if (! reader || reader->sampleRate != sampleRate || reader->lengthInSamples < 1 || reader->lengthInSamples > (juce::int64) maximumIrSamples
            || reader->numChannels > 64 || (unsigned) h.leftChannel >= reader->numChannels || (unsigned) h.rightChannel >= reader->numChannels)
            return fail ("Headphone profile requires an explicit 48 kHz IR file, valid ear channels and at most 262144 samples per channel.");
        // Read only selected channel pointers, avoiding a full 64-channel IR allocation.
        juce::AudioBuffer<float> ears (2, (int) reader->lengthInSamples); std::vector<float*> pointers (reader->numChannels, nullptr);
        pointers[(size_t) h.leftChannel] = ears.getWritePointer (0);
        pointers[(size_t) h.rightChannel] = ears.getWritePointer (h.leftChannel == h.rightChannel ? 0 : 1);
        if (! reader->read (pointers.data(), (int) pointers.size(), 0, ears.getNumSamples())) return fail ("Could not read headphone IR channels.");
        if (h.leftChannel == h.rightChannel) ears.copyFrom (1, 0, ears, 0, 0, ears.getNumSamples());
        int fftSize = 65536, fftOrder = 16; while (fftSize < ears.getNumSamples()*2) { fftSize *= 2; ++fftOrder; }
        const FftPlanCache::Lease fftPlan(fftOrder);const auto& fft=fftPlan.fft(); std::vector<std::complex<float>> time ((size_t) fftSize), spectrum ((size_t) fftSize);
        for (size_t ear = 0; ear < 2; ++ear)
        {
            if (cancelled (shouldCancel)) return fail ("Post-EQ design cancelled.");
            std::fill (time.begin(), time.end(), std::complex<float> {}); double energy = 0;
            for (int n = 0; n < ears.getNumSamples(); ++n)
            {
                const auto sample = ears.getSample ((int) ear, n);
                if (! std::isfinite (sample)) return fail ("Headphone IR contains nonfinite samples.");
                time[(size_t) n] = { sample, 0 }; energy += (double) sample*sample;
            }
            if (energy <= 0) return fail ("A silent headphone IR cannot define an inverse.");
            fft.perform (time.data(), spectrum.data(), false);
            for (size_t i = 0; i < size; ++i)
            {
                const auto bin = result.frequencyHz[i]*fftSize/sampleRate; const auto left = (size_t) bin;
                const auto alpha = bin-left;
                const auto a = (double) std::abs (spectrum[left]), b = (double) std::abs (spectrum[left+1]);
                if (! std::isfinite (a) || ! std::isfinite (b)) return fail ("Headphone IR spectrum became nonfinite.");
                result.measuredDb[ear+1][i] = (1-alpha)*20*std::log10 (std::max (1.e-30, a))
                    + alpha*20*std::log10 (std::max (1.e-30, b)) + curveAt (transfer, result.frequencyHz[i]);
            }
            result.measuredDb[ear+1] = smooth (result.frequencyHz, result.measuredDb[ear+1], h.smoothingOctaves, trebleOctaves);
        }
        }
        std::vector<double> levels;
        for (size_t i = 0; i < size; ++i)
        {
            result.measuredDb[0][i] = .5*(result.measuredDb[1][i]+result.measuredDb[2][i]);
            if (result.frequencyHz[i] >= h.lowHz && result.frequencyHz[i] <= h.highHz) levels.push_back (result.measuredDb[0][i]);
        }
        if (levels.empty()) return fail ("Headphone correction range contains no design samples.");
        if(!h.frontalReferenceEnabled){std::sort (levels.begin(), levels.end()); reference = .5*(levels[(levels.size()-1)/2]+levels[levels.size()/2]);}
        for (size_t bank = 0; bank < 3; ++bank)
        {
            if(!h.frontalReferenceEnabled)for (auto& value : result.measuredDb[bank]) value -= reference; // One reference for ALL banks/ears.
            const auto broad = smooth (result.frequencyHz, result.measuredDb[bank], std::max (1.0/3.0, h.smoothingOctaves));
            std::vector<double> desired (size);
            for (size_t i = 0; i < size; ++i)
            {
                if(!h.frontalReferenceEnabled)result.targetDb[bank][i] = curveAt (target, result.frequencyHz[i]);
                auto d = std::clamp (result.targetDb[bank][i]-result.measuredDb[bank][i], -h.maximumCutDb, h.maximumBoostDb);
                if (d > 0) d *= std::clamp ((12.0-(broad[i]-result.measuredDb[bank][i]))/6.0, 0.0, 1.0);
                desired[i] = d*curtain (result.frequencyHz[i], h.lowHz, h.highHz);
                if((h.referencePairEnabled||h.frontalReferenceEnabled)&&(result.frequencyHz[i]<coverageLow||result.frequencyHz[i]>coverageHigh))desired[i]=0;
            }
            result.automaticBands[bank] = fit (result.frequencyHz, desired, h, shouldCancel);
            if (cancelled (shouldCancel)) return fail ("Post-EQ design cancelled.");
            for (const auto& b : result.automaticBands[bank]) result.filters[bank].push_back (coefficient (b));
            // Dense actual-cascade validation, including the full Nyquist range.
            // Reject instead of silently scaling a filter that exceeds its policy.
            for (int i = 0; i <= 32768; ++i)
            {
                if ((i & 1023) == 0 && cancelled (shouldCancel)) return fail ("Post-EQ design cancelled.");
                const auto db = bankDb (result.filters[bank], sampleRate*.5*i/32768.0);
                const double f=sampleRate*.5*i/32768.0;
                if((h.referencePairEnabled||h.frontalReferenceEnabled)&&(f<coverageLow||f>coverageHigh)&&db>.05)
                    return fail("The reference-derived correction would boost outside measured frequency coverage. Use broader reference measurements or a narrower correction range.");
                if (! std::isfinite (db) || db > h.maximumBoostDb+.05 || db < -h.maximumCutDb-.05)
                    return fail ("The fitted headphone cascade exceeds the requested boost/cut bound; reduce the profile range or filter budget.");
            }
        }
        result.report = "Headphone inverse: measured L/R magnitudes, log-frequency Gaussian smoothing "
            +juce::String (h.smoothingOctaves, 4)+" octave; at most "+juce::String (h.maximumBands)+" bell filters per bank.\n"
            +"ONE measured-pair reference: "+juce::String (reference, 3)+" dB (including the supplied transfer curve). No per-ear normalisation or playback trim.\n"
            +"Profile: "+h.impulseFile+(magnitudeFile?" | magnitude CSV: Hz, leftDb[, rightDb]; two-column mono duplicated; log interpolation and endpoint hold.\n": " | WAV ears "+juce::String (h.leftChannel+1)+" / "+juce::String (h.rightChannel+1)+".\n")
            +"Target dB values are relative to that common reference; transfer dB is added to the measured response before inversion.\n"
            +"Default flat target is same-ear-microphone-reference compensation, not a universal coupler/5128 conversion. Supply a matched target/transfer for other measurement references.\n";
        if(h.referencePairEnabled)result.report+="Personal reference estimate: site target + personal reference - site reference. Same reference headphone: "+h.referenceIdentity
            +"; declared shared site / measurement setup: "+h.referenceSite+". Common coverage "+juce::String(coverageLow,1)+".."+juce::String(coverageHigh,1)+" Hz; no unsupported-frequency boost above 0.05 dB fitting tolerance. This is a reference-based estimate, not a direct measurement of this IEM in your ear.\n";
        if(h.managedPolicy)result.report+="Managed correction: 20 Hz..20 kHz (limited by shared reference coverage when used); no upper-treble strength fade. Gaussian smoothing widens across 4..8 kHz to at least "
            +juce::String(trebleOctaves,4)+" octave; selected wider smoothing is retained. Bounded +6/-18 dB automatic filters.\n";
        if(h.frontalReferenceEnabled)
        {
            const auto& pair=*h.frontalReference;
            result.report="Personal frontal magnitude correction for ordinary stereo / Spatial Bypass only. "
                +juce::String(sourceContext==PostEqSourceContext::offlineFrontalStereoAuthoring?"Offline draft; installation still requires the supported playback path.\n":"Supported dry headphone playback path.\n")
                +"LEFT/RIGHT targets retained. Common headphone level "+juce::String(reference,3)+" dB; common frontal level "+juce::String(frontalTargetReference,3)
                +" dB. Relative magnitude shape, not absolute SPL calibration or phase/ITD reproduction. Manual banks remain added.\n"
                +"Listener: "+pair.frontal.listenerId+" | evidence: "+pair.frontal.evidence+" | frontal: "+pair.frontal.measurementId+" | headphone: "+pair.headphone.measurementId
                +". Probe/microphone/gain and ordinary-stereo provenance are declared, not physically verified.\n"
                +"Shared coverage "+juce::String(coverageLow,1)+".."+juce::String(coverageHigh,1)+" Hz; actual automatic cascade bounded by +"
                +juce::String(h.maximumBoostDb,2)+"/-"+juce::String(h.maximumCutDb,2)+" dB and no outside-coverage boost above 0.05 dB tolerance."
                +" Existing treble smoothing and narrow-null protection remain active. Personal perceptual benefit is unconfirmed.\n";
        }
    }
    else result.report = settings.headphone.enabled ? "Speaker mode: headphone inverse retained but inactive; manual post EQ remains active.\n" : "Manual post EQ; headphone inverse disabled.\n";
    for (size_t bank = 0; bank < 3; ++bank)
    {
        const auto& manual = settings.manual[bank];
        if (manual.gainDb != 0) result.filters[bank].push_back ({ std::pow (10.0, manual.gainDb/20.0), 0, 0, 0, 0 });
        for (const auto& b : manual.bands) if (b.enabled) result.filters[bank].push_back (coefficient (b));
        double squared = 0;
        for (size_t i = 0; i < size; ++i)
        {
            result.predictedDb[bank][i] = result.measuredDb[bank][i]+bankDb (result.filters[bank], result.frequencyHz[i]);
            const auto d = result.predictedDb[bank][i]-result.targetDb[bank][i]; squared += d*d;
        }
        double maximum = -600;
        for (int i = 0; i <= 32768; ++i)
        {
            if ((i & 1023) == 0 && cancelled (shouldCancel)) return fail ("Post-EQ design cancelled.");
            const auto value = bankDb (result.filters[bank], sampleRate*.5*i/32768.0);
            if (! std::isfinite (value)) return fail ("Actual post-EQ cascade response became nonfinite.");
            maximum = std::max (maximum, value);
        }
        // Supplement the linear full-band grid for narrow low-frequency manual EQ.
        // This is a sampled peak estimate (not a certified continuum bound).
        int logIndex = 0;
        for (double f = 10; f < 21600; f *= std::exp2 (1.0/1536.0), ++logIndex)
        {
            if ((logIndex & 1023) == 0 && cancelled (shouldCancel)) return fail ("Post-EQ design cancelled.");
            const auto value = bankDb (result.filters[bank], f);
            if (! std::isfinite (value)) return fail ("Actual post-EQ cascade response became nonfinite.");
            maximum = std::max (maximum, value);
        }
        result.report += juce::String (bank == 0 ? "Common" : bank == 1 ? "Left" : "Right")
            +" | automatic/manual SOS "+juce::String ((int) result.automaticBands[bank].size())+" / "
            +juce::String ((int) result.filters[bank].size()-(int) result.automaticBands[bank].size())
            +" | measured cascade peak gain "+juce::String (maximum, 2)+" dB | target RMS error "+juce::String (std::sqrt (squared/size), 2)+" dB.\n";
    }
    if (! validatePostEqFilters (result.filters, result.error)) return result;
    result.report += settings.linked ? "Linked: common bank is used for both ears. " : "Independent: left/right banks are alternatives to the common bank. ";
    result.report += "Manual adjustments are additional to automatic correction; provide playback headroom for the reported gain. No automatic output attenuation is applied.";
    return result;
}

bool SpatialEqCascade::prepare (const std::vector<PostEqBiquad>& source, juce::String& error)
{
    std::array<std::vector<PostEqBiquad>,3> candidate; candidate[0] = source;
    if (! validatePostEqFilters (candidate, error)) return false;
    std::copy (source.begin(), source.end(), coefficients.begin()); count = source.size(); reset(); return true;
}
void SpatialEqCascade::reset() noexcept
{ for (auto& value : state) value = {}; }
bool SpatialEqCascade::process (float* samples, int length) noexcept
{
    if (length < 0 || (length > 0 && samples == nullptr)) return false;
    for (int sample = 0; sample < length; ++sample)
    {
        double value = samples[sample];
        for (size_t i = 0; i < count; ++i)
        {
            const auto& c = coefficients[i]; const auto output = c.b0*value+state[i][0];
            state[i][0] = c.b1*value-c.a1*output+state[i][1]; state[i][1] = c.b2*value-c.a2*output; value = output;
            if (! std::isfinite (state[i][0]) || ! std::isfinite (state[i][1]) || ! std::isfinite (value))
            { std::fill_n (samples, length, 0.0f); reset(); return false; }
        }
        if (! std::isfinite (value) || std::abs (value) > std::numeric_limits<float>::max())
        { std::fill_n (samples, length, 0.0f); reset(); return false; }
        samples[sample] = (float) value;
    }
    return true;
}
} // namespace xtc::spatial
