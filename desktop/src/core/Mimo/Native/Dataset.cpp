// SPDX-License-Identifier: AGPL-3.0-only
#include "Design.h"
#include "../DesignDefaults.h"
#include "Spatialization/SourceVirtualReference.h"
#include <juce_cryptography/juce_cryptography.h>
#include <bit>
#include <set>
#include <map>
#include <tuple>

namespace xtc::mimo::native
{
namespace
{
double number (const Var& v, double low, double high, const char* key)
{
    if (!(v.isInt() || v.isInt64() || v.isDouble()) || !std::isfinite (double (v))
        || double (v) < low || double (v) > high)
        throw std::runtime_error (std::string ("Invalid MIMO value: ") + key);
    return double (v);
}

int integer (const Var& v, int low, int high, const char* key)
{
    const double n = number (v, low, high, key);
    require (n == std::floor (n), "Expected integer MIMO setting.");
    return int (n);
}

struct Wave
{
    int channels = 0;
    Vec samples;
};

Wave readCell (const juce::File& path, const Var& cell)
{
    const auto length = path.getSize();
    require (length >= 12 && length <= 128*1024*1024, "WAV size outside 128 MiB budget.");
    juce::MemoryBlock bytes;
    juce::FileInputStream in (path);
    require (in.openedOk() && in.readIntoMemoryBlock (bytes, length) == size_t (length)
             && in.isExhausted(), "Cannot read complete measurement.");
    require (juce::SHA256 (bytes).toHexString() == cell["sha256"].toString(), "Measurement SHA256 mismatch.");
    const auto* data = static_cast<const uint8_t*> (bytes.getData());
    require (!std::memcmp (data, "RIFF", 4) && !std::memcmp (data+8, "WAVE", 4), "Expected RIFF WAVE.");
    using Order = juce::ByteOrder;
    const uint8_t *fmt = nullptr, *audio = nullptr;
    size_t formatSize = 0, size = 0;
    for (size_t offset = 12; offset+8 <= bytes.getSize();)
    {
        const auto* chunk = data+offset;
        const size_t n = Order::littleEndianInt (chunk+4);
        require (n <= bytes.getSize()-offset-8, "Truncated WAV chunk.");
        if (!std::memcmp (chunk, "fmt ", 4)) { fmt = chunk+8; formatSize = n; }
        if (!std::memcmp (chunk, "data", 4)) { audio = chunk+8; size = n; }
        offset += 8+n+(n&1);
    }
    require (fmt && audio && formatSize >= 16 && size, "WAV format or audio missing.");
    int code = Order::littleEndianShort (fmt);
    if (code == 65534)
    {
        require (formatSize >= 40, "Truncated extensible WAV.");
        code = Order::littleEndianShort (fmt+24);
    }
    const int channels = Order::littleEndianShort (fmt+2), bits = Order::littleEndianShort (fmt+14);
    const size_t align = Order::littleEndianShort (fmt+12);
    require (Order::littleEndianInt (fmt+4) == sr && channels >= 1 && channels <= 64
             && ((code == 3 && (bits == 32 || bits == 64)) || (code == 1 && (bits == 16 || bits == 24 || bits == 32)))
             && align == size_t (channels*bits/8) && size%align == 0 && size/align <= 524288,
             "Expected 48 kHz PCM16/24/32 or IEEE32/64 WAV, at most 524288 frames.");
    const int frames = int (size/align);
    const int crop = integer (cell["crop_start_sample"], 0, frames-1, "crop_start_sample");
    const int channel = integer (cell["channel"], 0, channels-1, "channel");
    Wave wave {channels, Vec (frames-crop)};
    for (int t = 0; t < frames; ++t)
        for (int ch = 0; ch < channels; ++ch)
        {
            if (code == 1 && ch != channel) continue;
            const auto* p = audio + size_t (t)*align + ch*(bits/8);
            double x;
            if (code == 3)
                x = bits == 32 ? double (std::bit_cast<float> (uint32_t (Order::littleEndianInt (p))))
                               : std::bit_cast<double> (uint64_t (Order::littleEndianInt64 (p)));
            else if (bits == 24) x = Order::littleEndian24Bit (p) / 8388608.0;
            else if (bits == 16) x = int16_t (Order::littleEndianShort (p)) / 32768.0;
            else x = int32_t (Order::littleEndianInt (p)) / 2147483648.0;
            require (std::isfinite (x), "Nonfinite measurement.");
            if (ch == channel && t >= crop) wave.samples[t-crop] = x;
        }
    require (wave.samples.cwiseAbs().maxCoeff() > 0, "Silent measurement cell.");
    return wave;
}

void verifyDigital (const Var& cell, const Var& cert, const Wave& wave)
{
    const auto& v = wave.samples;
    const int length = int (v.size());
    const auto guard = integer (cert["common_guard_samples"], 0, 524288, "common guard");
    const int padding = integer (cell["common_padding_samples"], 0, length-1, "common padding");
    for (const auto& direction : *cert["directions"].getArray())
    {
        if (direction["speaker"] != cell["speaker"]) continue;
        const int shift = guard + integer (direction["orir_relative_shift_samples"], -524288, 524288, "ORIR shift");
        const int start = padding + shift;
        require (wave.channels == 1 && int (cell["crop_start_sample"]) == 0 && shift >= 0 && start < length
                 && (v.head (start).array() == 0).all()
                 && double (cell["arrival_sample"]) == double (direction["head_centre_sample"]) + guard + padding,
                 "Digital ORIR alignment changed.");
        std::vector<float> original;
        original.reserve (size_t (length-start));
        for (int i = start; i < length; ++i) original.push_back (float (v[i]));
        require (spatial::sourceVirtualSamplesHash (original) == direction["orir_sha256"].toString(),
                 "Digital ORIR snapshot differs from its source.");
        return;
    }
    throw std::runtime_error ("Digital ORIR direction missing.");
}

int indexOf (const std::vector<String>& ids, const Var& id)
{
    const auto iter = std::find (ids.begin(), ids.end(), id.toString());
    require (iter != ids.end(), "Unknown measurement identity.");
    return int (iter - ids.begin());
}

Var provenance (const Var& cell, const String& timing, int retained, bool source)
{
    auto result = obj();
    for (auto key : {"position", "speaker", "arrival_sample", "arrival_kind", "direct_end_sample", "crop_start_sample"})
        put (result, key, cell[key]);
    put (result, "reference_kind", timing);
    put (result, "retained_frames", retained);
    for (auto key : {"sha256", "channel", "path"})
    {
        if (source) put (result, ("snapshot_" + std::string (key)).c_str(), cell[key]);
        put (result, key, source ? cell[juce::Identifier (String ("original_")+key)] : cell[key]);
    }
    if (!source) put (result, "app_capture", cell.getProperty ("app_capture", obj()));
    else
    {
        put (result, "crop_start_sample", 0);
        put (result, "common_padding_samples", integer (cell["common_padding_samples"], 0, 524288, "padding"));
        for (auto key : {"effective_source_preparation_sha256", "source_virtual_reference", "source_virtual_reference_sha256",
                         "source_virtual_reference_binding_json", "source_virtual_reference_binding_sha256",
                         "original_brir_sha256", "original_brir_left", "original_brir_right"})
            if (cell.hasProperty (key)) put (result, key, cell[key]);
    }
    return result;
}
}

Settings readSettings (const Var& input, bool source)
{
    require (input.getDynamicObject() != nullptr, "Expected a MIMO settings object.");
    Settings s;
    s.json = obj();
    const auto read = [&] (const char* key, const Var& fallback) { return input.getProperty (key, fallback); };
    const auto flag = [&] (const char* key, bool value)
    {
        const Var v = read (key, value);
        require (v.isBool(), "Expected a boolean MIMO setting.");
        return bool (v);
    };
    s.backend = read ("backend", s.backend).toString();
    require (s.backend == "fir" || s.backend == "iir", "Unknown MIMO backend.");
    s.design_domain = source ? "source" : "physical";
    s.iir_pole_strategy = read ("iir_pole_strategy", s.iir_pole_strategy).toString();
    require (s.iir_pole_strategy == "logarithmic" || s.iir_pole_strategy == "adaptive", "Unknown pole strategy.");
    if (!s.fir()) s.reference_delay_ms = s.new_runtime_latency_ms = s.helper_extra_ms = 0;

    // Validate independently of the editable UI schema.
    put (s.json, "backend", s.backend);
    put (s.json, "design_domain", s.design_domain);
    s.support_high_hz = number (read ("support_high_hz", s.support_high_hz), 50, 300, "support_high_hz");
    put (s.json, "support_high_hz", s.support_high_hz);
    s.correction_low_hz = number (read ("correction_low_hz", s.correction_low_hz), 10, 100, "correction_low_hz");
    put (s.json, "correction_low_hz", s.correction_low_hz);
    s.target_rolloff_hz = number (read ("target_rolloff_hz", s.target_rolloff_hz), 1, 40, "target_rolloff_hz");
    put (s.json, "target_rolloff_hz", s.target_rolloff_hz);
    s.regularization = number (read ("regularization", s.regularization), 1e-06, 100, "regularization");
    put (s.json, "regularization", s.regularization);
    s.reference_delay_ms = number (read ("reference_delay_ms", s.reference_delay_ms), 0, 15, "reference_delay_ms");
    put (s.json, "reference_delay_ms", s.reference_delay_ms);
    s.new_runtime_latency_ms = number (read ("new_runtime_latency_ms", s.new_runtime_latency_ms), 0, 15, "new_runtime_latency_ms");
    put (s.json, "new_runtime_latency_ms", s.new_runtime_latency_ms);
    s.max_additional_delay_ms = number (read ("max_additional_delay_ms", s.max_additional_delay_ms), 0, 15, "max_additional_delay_ms");
    put (s.json, "max_additional_delay_ms", s.max_additional_delay_ms);
    s.helper_extra_ms = number (read ("helper_extra_ms", s.helper_extra_ms), 0, 30, "helper_extra_ms");
    put (s.json, "helper_extra_ms", s.helper_extra_ms);
    s.max_row_gain_db = number (read ("max_row_gain_db", s.max_row_gain_db), 0, 18, "max_row_gain_db");
    put (s.json, "max_row_gain_db", s.max_row_gain_db);
    s.max_path_gain_db = number (read ("max_path_gain_db", s.max_path_gain_db), 0, 18, "max_path_gain_db");
    put (s.json, "max_path_gain_db", s.max_path_gain_db);
    s.max_helper_gain_db = number (read ("max_helper_gain_db", s.max_helper_gain_db), -36, 6, "max_helper_gain_db");
    put (s.json, "max_helper_gain_db", s.max_helper_gain_db);
    s.helper_stopband_db = number (read ("helper_stopband_db", s.helper_stopband_db), -80, -12, "helper_stopband_db");
    put (s.json, "helper_stopband_db", s.helper_stopband_db);
    s.fir_basis_count = integer (read ("fir_basis_count", s.fir_basis_count), 8, 96, "fir_basis_count");
    put (s.json, "fir_basis_count", s.fir_basis_count);
    s.fir_stride = integer (read ("fir_stride", s.fir_stride), 1, 96, "fir_stride");
    put (s.json, "fir_stride", s.fir_stride);
    s.lowpass_taps = integer (read ("lowpass_taps", s.lowpass_taps), 1024, 16384, "lowpass_taps");
    put (s.json, "lowpass_taps", s.lowpass_taps);
    s.iir_sections = integer (read ("iir_sections", s.iir_sections), 4, 32, "iir_sections");
    put (s.json, "iir_sections", s.iir_sections);
    put (s.json, "iir_pole_strategy", s.iir_pole_strategy);
    s.iir_max_decay_ms = number (read ("iir_max_decay_ms", s.iir_max_decay_ms), 80, 1000, "iir_max_decay_ms");
    put (s.json, "iir_max_decay_ms", s.iir_max_decay_ms);
    s.direct_enabled = flag ("direct_enabled", s.direct_enabled);
    put (s.json, "direct_enabled", s.direct_enabled);
    s.direct_max_boost_db = number (read ("direct_max_boost_db", s.direct_max_boost_db), 0.5, 12, "direct_max_boost_db");
    put (s.json, "direct_max_boost_db", s.direct_max_boost_db);
    s.direct_max_cut_db = number (read ("direct_max_cut_db", s.direct_max_cut_db), 0, 30, "direct_max_cut_db");
    put (s.json, "direct_max_cut_db", s.direct_max_cut_db);
    // Keep explicit recipes and the source/IIR defaults intact.
    if (s.fir() && !source) s.direct_low_hz = physicalFirDirectLowHz;
    s.direct_low_hz = number (read ("direct_low_hz", s.direct_low_hz), 250, 4000, "direct_low_hz");
    put (s.json, "direct_low_hz", s.direct_low_hz);
    s.direct_high_hz = number (read ("direct_high_hz", s.direct_high_hz), 4000, 20000, "direct_high_hz");
    put (s.json, "direct_high_hz", s.direct_high_hz);
    s.direct_fir_taps = integer (read ("direct_fir_taps", s.direct_fir_taps), 128, 8192, "direct_fir_taps");
    put (s.json, "direct_fir_taps", s.direct_fir_taps);
    s.direct_iir_sections = integer (read ("direct_iir_sections", s.direct_iir_sections), 1, 32, "direct_iir_sections");
    put (s.json, "direct_iir_sections", s.direct_iir_sections);
    s.direct_peq_refine = flag ("direct_peq_refine", s.direct_peq_refine);
    put (s.json, "direct_peq_refine", s.direct_peq_refine);
    s.early_start_ms = number (read ("early_start_ms", s.early_start_ms), -50, 0, "early_start_ms");
    put (s.json, "early_start_ms", s.early_start_ms);
    s.early_end_ms = number (read ("early_end_ms", s.early_end_ms), 1, 80, "early_end_ms");
    put (s.json, "early_end_ms", s.early_end_ms);
    s.late_start_ms = number (read ("late_start_ms", s.late_start_ms), 20, 300, "late_start_ms");
    put (s.json, "late_start_ms", s.late_start_ms);
    s.late_end_ms = number (read ("late_end_ms", s.late_end_ms), 100, 600, "late_end_ms");
    put (s.json, "late_end_ms", s.late_end_ms);
    s.early_weight = number (read ("early_weight", s.early_weight), 0, 20, "early_weight");
    put (s.json, "early_weight", s.early_weight);
    s.late_weight = number (read ("late_weight", s.late_weight), 0, 20, "late_weight");
    put (s.json, "late_weight", s.late_weight);
    s.seat_normalize = flag ("seat_normalize", s.seat_normalize);
    put (s.json, "seat_normalize", s.seat_normalize);
    s.seat_protection = flag ("seat_protection", s.seat_protection);
    put (s.json, "seat_protection", s.seat_protection);
    s.seat_max_regression_db = number (read ("seat_max_regression_db", s.seat_max_regression_db), 0, 3, "seat_max_regression_db");
    put (s.json, "seat_max_regression_db", s.seat_max_regression_db);
    s.admm_rho = number (read ("admm_rho", s.admm_rho), 0.001, 100, "admm_rho");
    put (s.json, "admm_rho", s.admm_rho);
    s.iterations = integer (read ("iterations", s.iterations), 1, 1000, "iterations");
    put (s.json, "iterations", s.iterations);
    s.solver_tolerance = number (read ("solver_tolerance", s.solver_tolerance), 1e-06, 0.02, "solver_tolerance");
    put (s.json, "solver_tolerance", s.solver_tolerance);
    s.max_magnitude_rms_db = number (read ("max_magnitude_rms_db", s.max_magnitude_rms_db), 0.1, 12, "max_magnitude_rms_db");
    put (s.json, "max_magnitude_rms_db", s.max_magnitude_rms_db);
    s.max_phase_rms_deg = number (read ("max_phase_rms_deg", s.max_phase_rms_deg), 1, 90, "max_phase_rms_deg");
    put (s.json, "max_phase_rms_deg", s.max_phase_rms_deg);
    s.max_position_worsening_db = number (read ("max_position_worsening_db", s.max_position_worsening_db), 0, 6, "max_position_worsening_db");
    put (s.json, "max_position_worsening_db", s.max_position_worsening_db);
    s.max_direct_rms_db = number (read ("max_direct_rms_db", s.max_direct_rms_db), 0.1, 12, "max_direct_rms_db");
    put (s.json, "max_direct_rms_db", s.max_direct_rms_db);
    for (const auto& item : input.getDynamicObject()->getProperties())
        require (s.json.hasProperty (item.name), "Unknown MIMO option.");
    require (s.early_end_ms < s.late_start_ms && s.late_start_ms < s.late_end_ms, "Overlapping time windows.");
    require (s.correction_low_hz < .65*s.support_high_hz, "No usable correction passband.");
    require (s.fir() || (s.reference_delay_ms == 0 && s.new_runtime_latency_ms == 0 && s.helper_extra_ms == 0),
             "IIR requires zero explicit delays.");
    require (s.reference_delay_ms + s.new_runtime_latency_ms <= s.max_additional_delay_ms + 1e-9, "Delay budget exceeded.");
    for (double t : {s.reference_delay_ms, s.new_runtime_latency_ms, s.max_additional_delay_ms})
        require (std::abs (t*48 - std::round (t*48)) < 1e-9, "Use whole-sample timing.");
    return s;
}

Dataset loadDataset (const Var& payload, const juce::File& directory, const Control& control)
{
    Dataset d;
    const auto config = payload["measurement"];
    const bool source = payload["domain"].toString() == "source";
    const auto timing = config["timing_reference"].toString();
    const bool digital = timing == spatial::sourceVirtualTiming;
    const bool paired = timing == "paired_virtual_alignment";
    const auto cert = config["source_virtual_reference"];
    require ((!digital && !paired) || source, "Virtual references cannot qualify a physical capture.");
    if (digital)
        require (spatial::sourceVirtualMeasurementQualified (config) && int (cert["sample_rate"]) == sr
                 && cert["directions"].getArray()->size() == config["measurements"].getArray()->size(),
                 "Edited or stale digital source reference.");
    d.timingQualified = digital || paired || timing == "shared_clock";
    const auto& positions = *config["positions"].getArray();
    const auto& speakers = *config["speakers"].getArray();
    const auto& inputs = *config["inputs"].getArray();
    d.P = positions.size(); d.N = speakers.size(); d.K = inputs.size();
    require (d.P >= 1 && d.N >= 1 && d.K >= 1 && d.K <= d.N, "Enable at least one position, speaker and input.");
    d.weights.resize (d.P); d.low.resize (d.N); d.high.resize (d.N); d.helperGainDb = Vec::Constant (d.N, 6.0);
    juce::Array<Var> warnings, sources;
    if (!d.timingQualified) warnings.add ("Unqualified timing. Installation blocked.");
    if (digital || paired) warnings.add ("Source alignment does not qualify physical timing.");
    if (d.P == 1) warnings.add ("Single receiver position. Multipoint robustness is untested.");
    for (int p = 0; p < d.P; ++p)
    {
        d.positions.push_back (positions[p]["id"].toString());
        d.splits.push_back (positions[p]["split"].toString());
        if (d.splits.back() == "train") d.train.push_back (p);
        d.weights[p] = number (positions[p]["weight"], .001, 100, "weight");
    }
    require (!d.train.empty(), "Select at least one training position.");
    if (std::find (d.splits.begin(), d.splits.end(), "holdout") == d.splits.end())
        warnings.add ("No holdout position. Spatial generalization is untested.");
    for (int i = 0; i < d.N; ++i)
    {
        d.speakers.push_back (speakers[i]["id"].toString());
        d.low[i] = number (speakers[i]["low_hz"], 0, 20000, "speaker lower limit");
        d.high[i] = number (speakers[i]["high_hz"], d.low[i]+1, 24000, "speaker upper limit");
        if (!source)
            if (const auto* groups = config["support_groups"].getArray())
                for (const auto& group : *groups)
                {
                    if (group["id"] != speakers[i]["id"]) continue;
                    const auto lo = number (group["low"], 0, 299, "support lower limit");
                    const auto hi = number (group["high"], lo + 1, 300, "support upper limit");
                    d.low[i] = std::max (lo, d.low[i]);
                    d.high[i] = std::min (hi, d.high[i]);
                    d.helperGainDb[i] = (bool)group["enabled"]
                        ? number (group["gain"], -36, 6, "support gain") : -120.0;
                    break;
                }
    }
    for (const auto& input : inputs)
    {
        d.inputs.push_back (input["id"].toString());
        d.primary.push_back (indexOf (d.speakers, input["primary_speaker"]));
    }
    d.arrivals.resize (d.P, d.N);
    d.directEnds.resize (d.P, d.N);
    d.lengths = Eigen::MatrixXi::Zero (d.P, d.N);
    d.impulses.resize (size_t (d.P*d.N));
    std::map<std::tuple<String,int,int>,int> owners;
    std::map<int,int> origins;
    int longest = 0;
    for (const auto& cell : *config["measurements"].getArray())
    {
        control.check();
        const int p = indexOf (d.positions, cell["position"]), i = indexOf (d.speakers, cell["speaker"]);
        const int crop = int (cell["crop_start_sample"]);
        require (d.lengths(p,i) == 0, "Duplicate measurement cell.");
        const auto capture = std::make_tuple (cell["sha256"].toString(), int (cell["channel"]), crop);
        require (owners.emplace (capture, p).first->second == p, "Reused capture across positions.");
        if (d.timingQualified)
            require (origins.emplace (p,crop).first->second == crop && cell["arrival_kind"].toString() == "verified_direct",
                     "Qualified speakers must share their time origin.");
        auto wave = readCell (directory.getChildFile (cell["path"].toString()), cell);
        if (digital) verifyDigital (cell, cert, wave);
        const int count = int (wave.samples.size());
        longest = std::max (longest, count);
        require (int64_t (longest)*d.P*d.N <= 40000000, "Measurement tensor exceeds 40M samples.");
        d.lengths(p,i) = count;
        d.arrivals(p,i) = number (cell["arrival_sample"], 32, count-2, "arrival_sample");
        d.directEnds(p,i) = integer (cell["direct_end_sample"], int (std::ceil (d.arrivals(p,i)))+1, count, "direct_end_sample");
        d.impulses[p*d.N+i] = std::move (wave.samples);
        sources.add (provenance (cell, timing, count, source));
    }
    require (d.lengths.minCoeff() > 0, "Missing measurement cell.");
    // Compare complete, zero-padded tensors. Shared responses require an
    // explicit source alias and identical support and direct sound windows.
    const auto equal = [&] (int p, int i, int q, int j)
    {
        const auto& a = d.ir (p,i);
        const auto& b = d.ir (q,j);
        const auto n = std::min (a.size(), b.size());
        return (a.head(n).array() == b.head(n).array()).all()
            && a.tail(a.size()-n).isZero (0) && b.tail(b.size()-n).isZero (0);
    };
    for (int i = 0; i < d.N; ++i)
    {
        if (speakers[i].hasProperty ("shared_response_of"))
        {
            const int owner = indexOf (d.speakers, speakers[i]["shared_response_of"]);
            require (source && owner != i && !speakers[owner].hasProperty ("shared_response_of"), "Invalid source-only alias.");
            for (int p = 0; p < d.P; ++p)
                require (equal (p,i,p,owner) && d.arrivals(p,i) == d.arrivals(p,owner)
                         && d.lengths(p,i) == d.lengths(p,owner) && d.directEnds(p,i) == d.directEnds(p,owner),
                         "Shared ORIR differs from its owner.");
            warnings.add (d.speakers[i] + " shares ORIR with " + d.speakers[owner]);
            continue;
        }
        for (int j = 0; j < i; ++j)
        {
            if (speakers[j].hasProperty ("shared_response_of")) continue;
            bool duplicate = true;
            for (int p = 0; p < d.P && duplicate; ++p) duplicate = equal (p,i,p,j);
            require (!duplicate, "Duplicate speaker responses.");
        }
    }
    for (int p = 0; p < d.P; ++p)
        for (int q = 0; q < p; ++q)
        {
            bool duplicate = true;
            for (int i = 0; i < d.N && duplicate; ++i) duplicate = equal (p,i,q,i);
            require (!duplicate, "Duplicate position responses.");
        }
    d.sources = sources;
    d.warnings = warnings;
    return d;
}
}
