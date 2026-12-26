#include "SpatialBrirExport.h"
#include "FftPlanCache.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <cstdint>
#include <limits>
#include <set>

namespace xtc::spatial
{
namespace
{
constexpr double rate = 48000.0;
constexpr size_t maximumSamples = 1u << 22;
bool cancelled (const std::function<bool()>& cancel) { return cancel && cancel(); }
bool reject (juce::String& error, const juce::String& message) { error = message; return false; }
bool finite (const std::vector<float>& values)
{ return ! values.empty() && values.size() <= maximumSamples && std::all_of (values.begin(), values.end(), [] (float x) { return std::isfinite (x); }); }

bool validData (const SpatialBrirExportData& data, juce::String& error)
{
    if (! data.prepared || data.prepared.responses.size() > 128)
        return reject (error, "No valid prepared BRIR set, or too many channels (maximum 128).");
    std::set<juce::String> ids;
    int audible = 0;
    for (const auto& response : data.prepared.responses)
    {
        const auto id = response.direction.id;
        if (id.isEmpty() || id.trim() != id || id == "." || id == ".." || id.endsWithChar ('.')
            || juce::File::createLegalFileName (id) != id || id.containsAnyOf ("/\\\r\n\t")
            || id.length() > 120 || ! ids.insert (id.toLowerCase()).second)
            return reject (error, "Empty, unsafe, or duplicate BRIR channel ID: " + id);
        if (response.sampleRate != rate || ! finite (response.ears[0]) || ! finite (response.ears[1])
            || ! std::isfinite (response.direction.azimuthDegrees) || ! std::isfinite (response.direction.elevationDegrees)
            || ! std::isfinite (response.direction.distanceMetres))
            return reject (error, "Invalid/nonfinite BRIR samples or direction: " + id);
        if (! response.direction.lowFrequencyEffects) ++audible;
    }
    if (audible == 0) return reject (error, "The set has no non-LFE binaural channels to export.");
    const auto numbersFinite = [] (std::initializer_list<double> v)
    { return std::all_of (v.begin(), v.end(), [] (double x) { return std::isfinite (x); }); };
    if (! numbersFinite ({data.prepared.commonHeadCentreSample, data.prepared.effectiveEarSpacingCm,
                          data.configuration.headphoneGainDb})
        || (data.prepared.bassReplacementLevelDb && ! std::isfinite (*data.prepared.bassReplacementLevelDb)))
        return reject (error, "Nonfinite BRIR set metadata.");
    for (const auto& t : data.prepared.timing)
        if (! numbersFinite ({t.directPeakSamples[0], t.directPeakSamples[1], t.modelEarOffsetSamples[0], t.modelEarOffsetSamples[1],
                              t.confidence[0], t.confidence[1], t.estimatedHeadCentreSample, t.appliedShiftSamples,
                              t.measuredItdSamples, t.targetItdSamples, t.appliedEarShiftSamples[0], t.appliedEarShiftSamples[1],
                              t.pairedMeanItdSamples, t.modelPredictedItdSamples, t.modelWeight}))
            return reject (error, "Nonfinite BRIR timing metadata.");
    for (const auto& a : data.prepared.analysis)
    {
        if ((! a.before[0].empty() || ! a.before[1].empty()) && (! finite (a.before[0]) || ! finite (a.before[1])))
            return reject (error, "Invalid effective-original QA samples.");
        if (a.removedPrefixSamples < 0 || ! numbersFinite ({a.removedPrefixEnergyDb, a.noiseEnergyChangeDb}))
            return reject (error, "Invalid BRIR cleanup metadata.");
        for (const auto& trace : a.etc)
        {
            if (trace.timeMs.size() != trace.beforeDb.size() || trace.timeMs.size() != trace.afterDb.size()
                || trace.timeMs.size() != trace.targetDb.size() || ! std::isfinite (trace.frequencyHz))
                return reject (error, "Invalid ETC trace lengths/frequency.");
            for (size_t n = 0; n < trace.timeMs.size(); ++n)
                if (! numbersFinite ({trace.timeMs[n], trace.beforeDb[n], trace.afterDb[n], trace.targetDb[n]}))
                    return reject (error, "Nonfinite ETC trace.");
        }
    }
    if (! validatePostEqFilters (data.postEqFilters, error)) return false;
    return true;
}

// Keep both extrema from each bucket, with a common bucket-time coordinate.
// This avoids hiding narrow direct peaks when rendering long responses.
void compactImpulse (const std::array<std::vector<float>, 2>& ears,
                     std::vector<double>& time, std::array<std::vector<float>, 2>& values)
{
    const auto length = std::max (ears[0].size(), ears[1].size());
    const auto step = std::max<size_t> (1, (length + 1023) / 1024);
    for (size_t start = 0; start < length; start += step)
    {
        const auto end = std::min (length, start + step);
        time.push_back (1000.0 * start / rate);
        if (step > 1) time.push_back (1000.0 * (end - 1) / rate);
        for (size_t ear = 0; ear < 2; ++ear)
        {
            float lo = std::numeric_limits<float>::max(), hi = -lo;
            for (size_t n = start; n < end; ++n)
            { const float v = n < ears[ear].size() ? ears[ear][n] : 0; lo = std::min (lo, v); hi = std::max (hi, v); }
            values[ear].push_back (lo);
            if (step > 1) values[ear].push_back (hi);
        }
    }
}

bool magnitude (const std::vector<float>& impulse, const std::vector<double>& frequencies,
                std::vector<float>& db, const std::function<bool()>& cancel)
{
    int order = 15;
    while ((size_t (1) << order) < impulse.size()) ++order;
    const size_t size = size_t (1) << order;
    std::vector<std::complex<float>> input (size), output (size);
    for (size_t n = 0; n < impulse.size(); ++n) input[n] = { impulse[n], 0 };
    if (cancelled (cancel)) return false;
    const FftPlanCache::Lease fftPlan (order); fftPlan.perform (input.data(), output.data(), false);
    // Integrate overlap with spectral-bin cells. At LF an interval smaller than
    // one bin still gets the correct local value rather than an empty window.
    for (const auto f : frequencies)
    {
        const double low = f * std::exp2 (-1.0 / 24.0) * size / rate;
        const double high = f * std::exp2 (1.0 / 24.0) * size / rate;
        const size_t first = (size_t) std::max (0.0, std::floor (low - .5));
        const size_t last = std::min (size / 2, (size_t) std::ceil (high + .5));
        double sum = 0, weight = 0;
        for (size_t k = first; k <= last; ++k)
        {
            const double w = std::max (0.0, std::min (high, k + .5) - std::max (low, k - .5));
            sum += w * std::norm (std::complex<double> (output[k])); weight += w;
        }
        const auto value = 10 * std::log10 (std::max (1e-30, sum / std::max (weight, 1e-30)));
        if (! std::isfinite (value)) return false;
        db.push_back ((float) value);
    }
    return ! cancelled (cancel);
}

juce::String quote (juce::String value) { return "\"" + value.replace ("\"", "\"\"") + "\""; }

bool writeFloatWav (const juce::File& file, const std::vector<const std::vector<float>*>& channels,
                    juce::String& error, const std::function<bool()>& cancel)
{
    size_t frames = 0;
    for (const auto* channel : channels) frames = std::max (frames, channel->size());
    const uint64_t bytes = uint64_t (frames) * channels.size() * 4;
    if (channels.empty() || channels.size() > 256 || bytes > 0xffffffffu - 48u)
        return reject (error, "Export exceeds the standard RIFF WAV size limit.");
    auto stream = file.createOutputStream();
    if (! stream || ! stream->openedOk()) return reject (error, "Cannot create WAV: " + file.getFullPathName());
    // WAVE_FORMAT_IEEE_FLOAT, with fact chunk. No inferred speaker bit mask: a
    // companion CSV explicitly identifies every binaural channel in packed order.
    bool ok = stream->write ("RIFF", 4) && stream->writeInt ((int) (bytes + 48)) && stream->write ("WAVEfmt ", 8)
        && stream->writeInt (16) && stream->writeShort (3) && stream->writeShort ((short) channels.size())
        && stream->writeInt (48000) && stream->writeInt ((int) channels.size() * 48000 * 4)
        && stream->writeShort ((short) (channels.size() * 4)) && stream->writeShort (32)
        && stream->write ("fact", 4) && stream->writeInt (4) && stream->writeInt ((int) frames)
        && stream->write ("data", 4) && stream->writeInt ((int) bytes);
    std::vector<uint8_t> block (4096 * channels.size() * 4);
    for (size_t start = 0; ok && start < frames; start += 4096)
    {
        if (cancelled (cancel)) return reject (error, "BRIR export cancelled; directory remains INCOMPLETE.");
        const size_t count = std::min<size_t> (4096, frames - start);
        size_t position = 0;
        for (size_t n = 0; n < count; ++n) for (const auto* channel : channels)
        {
            const float value = start + n < channel->size() ? (*channel)[start + n] : 0;
            uint32_t bits; std::memcpy (&bits, &value, 4);
            for (int byte = 0; byte < 4; ++byte) block[position++] = (uint8_t) (bits >> (8 * byte));
        }
        ok = stream->write (block.data(), position);
    }
    stream->flush();
    if (! ok || stream->getStatus().failed()) return reject (error, "WAV write failed: " + file.getFullPathName());
    return true;
}

juce::var pair (const std::array<double, 2>& values)
{ return juce::Array<juce::var> { values[0], values[1] }; }
juce::var timingJson (const BrirTimingReport& t)
{
    auto* v = new juce::DynamicObject;
    v->setProperty ("valid", t.valid); v->setProperty ("directPeakSamples", pair (t.directPeakSamples));
    v->setProperty ("confidence", pair (t.confidence)); v->setProperty ("modelEarOffsetSamples", pair (t.modelEarOffsetSamples));
    v->setProperty ("directOnsetSamples", juce::Array<juce::var> { t.directOnsetSamples[0], t.directOnsetSamples[1] });
    v->setProperty ("globalPeakSamples", juce::Array<juce::var> { t.globalPeakSamples[0], t.globalPeakSamples[1] });
    v->setProperty ("directSoundWindow", t.directSoundWindow); v->setProperty ("estimatedHeadCentreSample", t.estimatedHeadCentreSample);
    v->setProperty ("appliedShiftSamples", t.appliedShiftSamples); v->setProperty ("appliedEarShiftSamples", pair (t.appliedEarShiftSamples));
    v->setProperty ("measuredItdSamples", t.measuredItdSamples); v->setProperty ("targetItdSamples", t.targetItdSamples);
    v->setProperty ("pairedMeanItdSamples", t.pairedMeanItdSamples); v->setProperty ("modelPredictedItdSamples", t.modelPredictedItdSamples);
    v->setProperty ("modelWeight", t.modelWeight); v->setProperty ("modelSupportPairs", t.modelSupportPairs);
    v->setProperty ("source", t.timingSource); v->setProperty ("warning", t.warning); return v;
}

bool postEqImpulse (const SpatialBrirExportData& data, std::array<std::vector<float>, 2>& ir,
                    juce::var& metadata, juce::String& error, const std::function<bool()>& cancel)
{
    auto* info = new juce::DynamicObject; metadata = info;
    info->setProperty ("enabled", data.configuration.postEq.enabled);
    info->setProperty ("linked", data.configuration.postEq.linked);
    info->setProperty ("meaning", "Separate final stereo post-EQ impulse; headphone playback gain excluded; never baked into BRIR.");
    juce::Array<juce::var> banks;
    for (const auto& bank : data.postEqFilters)
    {
        juce::Array<juce::var> filters;
        for (const auto& c : bank) filters.add (juce::Array<juce::var> { c.b0, c.b1, c.b2, c.a1, c.a2 });
        banks.add (filters);
    }
    info->setProperty ("exactBiquadBanks_b0_b1_b2_a1_a2", banks);
    std::array<SpatialEqCascade, 2> cascade;
    const std::vector<PostEqBiquad> empty;
    for (size_t ear = 0; ear < 2; ++ear)
        if (! cascade[ear].prepare (data.configuration.postEq.enabled
            ? data.postEqFilters[data.configuration.postEq.linked ? 0 : ear + 1] : empty, error)) return false;
    const bool identity = ! data.configuration.postEq.enabled || (data.configuration.postEq.linked
        ? data.postEqFilters[0].empty() : data.postEqFilters[1].empty() && data.postEqFilters[2].empty());
    if (identity)
    {
        ir = { std::vector<float>{ 1 }, std::vector<float>{ 1 } };
        info->setProperty ("samples", 1); info->setProperty ("tailTruncated", false); return true;
    }
    std::array<double, 2> total {}, peak {}, lastEnergy {}, lastPeak {};
    bool settled = false;
    constexpr size_t limit = 480000, blockSize = 4096;
    for (size_t start = 0; start < limit; start += blockSize)
    {
        if (cancelled (cancel)) return reject (error, "Post-EQ impulse export cancelled.");
        const size_t count = std::min (blockSize, limit - start);
        for (size_t ear = 0; ear < 2; ++ear)
        {
            auto& output = ir[ear]; output.resize (start + count);
            if (start == 0) output[0] = 1;
            if (! cascade[ear].process (output.data() + start, (int) count))
                return reject (error, "Post-EQ impulse became nonfinite.");
            lastEnergy[ear] = lastPeak[ear] = 0;
            for (size_t n = start; n < output.size(); ++n)
            {
                const double value = output[n]; lastEnergy[ear] += value * value;
                lastPeak[ear] = std::max (lastPeak[ear], std::abs (value));
            }
            total[ear] += lastEnergy[ear]; peak[ear] = std::max (peak[ear], lastPeak[ear]);
        }
        settled = start >= blockSize;
        for (size_t ear = 0; ear < 2; ++ear)
            settled = settled && lastEnergy[ear] <= std::max (1e-30, total[ear] * 1e-12)
                && lastPeak[ear] <= std::max (1e-30, peak[ear] * 1e-7);
        if (settled) break;
    }
    info->setProperty ("samples", (int) ir[0].size()); info->setProperty ("tailTruncated", ! settled);
    info->setProperty ("tailPolicy", "Up to 10 seconds; stop when last block energy is below -120 dB of accumulated energy and peak below -140 dB of peak. Remaining infinite IIR tail is not mathematically zero.");
    info->setProperty ("lastBlockEnergyRelativeDb", pair ({ 10 * std::log10 (std::max (1e-30, lastEnergy[0] / std::max (1e-30, total[0]))),
                                                          10 * std::log10 (std::max (1e-30, lastEnergy[1] / std::max (1e-30, total[1]))) }));
    return true;
}
}

bool buildSpatialBrirReview (SpatialBrirExportData& data, juce::String& error, const std::function<bool()>& cancel)
{
    error.clear();
    if (! validData (data, error)) return false;
    std::vector<BrirReviewChannel> candidate;
    for (size_t i = 0; i < data.prepared.responses.size(); ++i)
    {
        if (cancelled (cancel)) return reject (error, "BRIR review cancelled.");
        const auto& response = data.prepared.responses[i];
        if (response.direction.lowFrequencyEffects) continue;
        BrirReviewChannel c; c.id = response.direction.id;
        const std::array<std::vector<float>, 2>* before = nullptr;
        if (i < data.prepared.analysis.size() && ! data.prepared.analysis[i].before[0].empty())
        {
            const auto& a = data.prepared.analysis[i]; before = &a.before; c.etc = a.etc;
            c.removedPrefixSamples = a.removedPrefixSamples; c.removedPrefixEnergyDb = a.removedPrefixEnergyDb;
            c.noiseEnergyChangeDb = a.noiseEnergyChangeDb;
            c.notes = "Before: effective original after speaker/room correction. After: prepared/aligned BRIR, before headphone EQ. ";
        }
        else
        {
            const auto original = std::find_if (data.original.begin(), data.original.end(), [&] (const auto& b) { return b.direction.id == c.id; });
            if (original != data.original.end()) { before = &original->ears; c.notes = "Before: raw imported BRIR (effective-original QA unavailable). "; }
            else { before = &response.ears; c.notes = "Original QA unavailable; both views show prepared BRIR. "; }
        }
        if (! finite ((*before)[0]) || ! finite ((*before)[1])) return reject (error, "Invalid QA source for " + c.id);
        const auto timing = std::find_if (data.prepared.timing.begin(), data.prepared.timing.end(), [&] (const auto& t) { return t.directionId == c.id; });
        if (timing != data.prepared.timing.end()) c.timing = *timing;
        c.notes += "Impulse axes use separate source/processed file origins; extrema-preserving display. Magnitude: 1/12-octave power smoothing; no gain normalisation. ETC is a separate pre-alignment stage; its before trace includes prior noise-tail treatment when enabled.";
        compactImpulse (*before, c.beforeTimeMs, c.beforeImpulse);
        compactImpulse (response.ears, c.afterTimeMs, c.afterImpulse);
        for (double f = 20; f < 20000; f *= std::exp2 (1.0 / 48.0)) c.frequencyHz.push_back (f);
        c.frequencyHz.push_back (20000);
        for (size_t ear = 0; ear < 2; ++ear)
            if (! magnitude ((*before)[ear], c.frequencyHz, c.beforeMagnitudeDb[ear], cancel)
                || ! magnitude (response.ears[ear], c.frequencyHz, c.afterMagnitudeDb[ear], cancel))
                return reject (error, "BRIR review cancelled or nonfinite spectral result.");
        candidate.push_back (std::move (c));
    }
    data.channels = std::move (candidate); return true;
}

bool exportSpatialBrirSet (const SpatialBrirExportData& data, const juce::File& directory,
                           juce::String& error, const std::function<bool()>& cancel)
{
    error.clear();
    if (! validData (data, error)) return false;
    if (cancelled (cancel)) return reject (error, "BRIR export cancelled.");
    if (directory == juce::File() || directory.exists()) return reject (error, "Select a new directory; existing exports are never overwritten.");
    if (directory.createDirectory().failed()) return reject (error, "Cannot create export directory.");
    const auto incomplete = directory.getChildFile ("INCOMPLETE.txt");
    if (! incomplete.replaceWithText ("Export in progress or failed. Files are valid as a set only after COMPLETE.txt appears.\n"))
        return reject (error, "Cannot create export status marker.");
    auto fail = [&] (const juce::String& message)
    { error = message; incomplete.replaceWithText ("INCOMPLETE BRIR EXPORT\n" + message + "\n"); return false; };
    auto* root = new juce::DynamicObject; juce::var metadata (root);
    root->setProperty ("format", "SPARC DSP prepared binaural BRIR set"); root->setProperty ("version", 1);
    root->setProperty ("sampleRate", 48000); root->setProperty ("sampleFormat", "IEEE float32, no normalisation");
    root->setProperty ("configuration", serialise (data.configuration)); root->setProperty ("report", data.report);
    root->setProperty ("commonHeadCentreSample", data.prepared.commonHeadCentreSample);
    root->setProperty ("effectiveEarSpacingCm", data.prepared.effectiveEarSpacingCm);
    root->setProperty ("headModelFitted", data.prepared.headModelFitted); root->setProperty ("itdSymmetrised", data.prepared.itdSymmetrised);
    root->setProperty ("headphoneEqBakedIntoBrir", false); root->setProperty ("headphonePlaybackGainBakedIntoBrir", false);
    root->setProperty ("etcTraceStage", "Before alignment; after optional noise-tail treatment. This is not the full effective-original comparison.");
    if (data.prepared.bassReplacementLevelDb) root->setProperty ("bassReplacementLevelDb", *data.prepared.bassReplacementLevelDb);
    root->setProperty ("bassReplacementLevelEstimated", data.prepared.bassReplacementLevelEstimated);
    root->setProperty ("voicingReport",data.prepared.voicingReport);
    root->setProperty ("timingStage","Alignment reference before optional voicing; causal crossover group delay remains.");
    juce::Array<juce::var> entries, skipped;
    std::vector<const std::vector<float>*> packed;
    juce::String map = "packed_channel_1based,speaker_id,ear,stereo_file,source_samples\n";
    juce::String etc = "speaker_id,frequency_hz,time_ms,before_db,after_db,target_db\n";
    int index = 0;
    for (size_t i = 0; i < data.prepared.responses.size(); ++i)
    {
        if (cancelled (cancel)) return fail ("BRIR export cancelled.");
        const auto& response = data.prepared.responses[i];
        if (response.direction.lowFrequencyEffects) { skipped.add (response.direction.id); continue; }
        const auto fileName = juce::String (++index).paddedLeft ('0', 3) + "_" + response.direction.id + ".wav";
        if (! writeFloatWav (directory.getChildFile (fileName), { &response.ears[0], &response.ears[1] }, error, cancel)) return fail (error);
        auto* entry = new juce::DynamicObject;
        entry->setProperty ("id", response.direction.id); entry->setProperty ("file", fileName);
        entry->setProperty ("azimuthDegrees", response.direction.azimuthDegrees); entry->setProperty ("elevationDegrees", response.direction.elevationDegrees);
        entry->setProperty ("distanceMetres", response.direction.distanceMetres);
        const auto timing = std::find_if (data.prepared.timing.begin(), data.prepared.timing.end(), [&] (const auto& t) { return t.directionId == response.direction.id; });
        if (timing != data.prepared.timing.end()) entry->setProperty ("timing", timingJson (*timing));
        for (size_t ear = 0; ear < 2; ++ear)
        {
            packed.push_back (&response.ears[ear]);
            map += juce::String ((int) packed.size()) + "," + quote (response.direction.id) + "," + (ear == 0 ? "L" : "R") + ","
                + quote (fileName) + "," + juce::String ((int) response.ears[ear].size()) + "\n";
        }
        if (i < data.prepared.analysis.size())
        {
            const auto& a = data.prepared.analysis[i];
            entry->setProperty ("removedPrefixSamples", a.removedPrefixSamples);
            entry->setProperty ("removedPrefixEnergyDb", a.removedPrefixEnergyDb); entry->setProperty ("noiseEnergyChangeDb", a.noiseEnergyChangeDb);
            for (const auto& trace : a.etc)
            {
                if (trace.timeMs.size() != trace.beforeDb.size() || trace.timeMs.size() != trace.afterDb.size() || trace.timeMs.size() != trace.targetDb.size())
                    return fail ("Invalid ETC trace lengths for " + response.direction.id);
                for (size_t n = 0; n < trace.timeMs.size(); ++n)
                {
                    if ((n & 255) == 0 && cancelled (cancel)) return fail ("ETC export cancelled.");
                    if (! std::isfinite (trace.frequencyHz) || ! std::isfinite (trace.timeMs[n]) || ! std::isfinite (trace.beforeDb[n])
                        || ! std::isfinite (trace.afterDb[n]) || ! std::isfinite (trace.targetDb[n])) return fail ("Nonfinite ETC trace.");
                    etc += quote (response.direction.id) + "," + juce::String (trace.frequencyHz, 9) + "," + juce::String (trace.timeMs[n], 9) + ","
                        + juce::String (trace.beforeDb[n], 9) + "," + juce::String (trace.afterDb[n], 9) + "," + juce::String (trace.targetDb[n], 9) + "\n";
                }
            }
        }
        if(i<data.prepared.voicingQa.size())
        {
            const auto& q=data.prepared.voicingQa[i];auto* a=new juce::DynamicObject;
            a->setProperty("report",juce::String(q.report));a->setProperty("phaseApplied",q.phaseApplied);
            a->setProperty("bassItdTargetSamples",q.bassItdSamples);a->setProperty("directMagnitudeErrorDb",q.directMagnitudeErrorDb);
            a->setProperty("preEnergyBeforeDb",q.preEnergyBeforeDb);a->setProperty("preEnergyAfterDb",q.preEnergyAfterDb);
            a->setProperty("lateEnergyChangeDb",q.lateEnergyChangeDb);a->setProperty("lateIaccBefore",q.lateIaccBefore);a->setProperty("lateIaccAfter",q.lateIaccAfter);
            entry->setProperty("voicing",a);
        }
        entries.add (entry);
    }
    root->setProperty ("channels", entries); root->setProperty ("excludedLfeChannels", skipped);
    root->setProperty ("packedOrder", "Per channels[] order, L then R for each speaker. Unequal lengths zero-padded; no rescaling.");
    if (! writeFloatWav (directory.getChildFile ("BRIR_packed.wav"), packed, error, cancel)) return fail (error);
    std::array<std::vector<float>, 2> eq; juce::var eqMetadata;
    if (! postEqImpulse (data, eq, eqMetadata, error, cancel)
        || ! writeFloatWav (directory.getChildFile ("headphone_post_eq.wav"), { &eq[0], &eq[1] }, error, cancel)) return fail (error);
    root->setProperty ("postEq", eqMetadata);
    if (cancelled (cancel)) return fail ("BRIR export cancelled.");
    if (! directory.getChildFile ("channel_map.csv").replaceWithText (map)
        || ! directory.getChildFile ("etc_traces.csv").replaceWithText (etc)
        || ! directory.getChildFile ("report.txt").replaceWithText (data.report + "\n\n" + data.prepared.etcReport)
        || ! directory.getChildFile ("metadata.json").replaceWithText (juce::JSON::toString (metadata, false)))
        return fail ("Cannot write export metadata.");
    if (cancelled (cancel)) return fail ("BRIR export cancelled.");
    if (! incomplete.deleteFile()) return fail ("Cannot remove incomplete marker.");
    if (! directory.getChildFile ("COMPLETE.txt").replaceWithText ("Prepared BRIR set export complete.\nBRIRs exclude final headphone/post-EQ and playback gain. See metadata.json for IIR tail approximation.\n"))
        return fail ("Cannot write completion marker.");
    return true;
}
}

