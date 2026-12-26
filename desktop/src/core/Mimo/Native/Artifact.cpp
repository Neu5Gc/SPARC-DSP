// SPDX-License-Identifier: AGPL-3.0-only
#include "Design.h"
#include "Persistence/LowbandMimoSerializer.h"
#include <juce_cryptography/juce_cryptography.h>

namespace xtc::mimo::native
{
namespace
{
constexpr const char* gates[] = { "solver", "realized_drive_grid", "numeric", "direct_gain_limits",
    "direct_acoustic_target", "acoustic_target", "measured_multipoint_qualification", "realized_seat_protection" };

template<class T> Var list (const T& values)
{
    juce::Array<Var> array;
    for (const auto& value : values) array.add (value);
    return array;
}

String hash (const juce::MemoryBlock& b) { return juce::SHA256 (b).toHexString(); }

void writeJson (const juce::File& file, const Var& value, int limit)
{
    const auto json = juce::JSON::toString (value, true, 17);
    require (json.getNumBytesAsUTF8() <= size_t (limit)*1024*1024 && file.replaceWithData (
             json.toRawUTF8(), json.getNumBytesAsUTF8()), "Cannot write bounded MIMO job result.");
}

bool eligible (const Dataset& d, const Model& m, const Var& checks)
{
    bool passed = d.timingQualified;
    for (auto key : gates)
    {
        require (checks[key].isBool(), "Incomplete MIMO gate evidence.");
        if (m.s.source() && String (key) == "measured_multipoint_qualification") continue;
        passed &= bool (checks[key]);
    }
    return passed;
}

juce::MemoryBlock coefficients (const Model& m)
{
    juce::MemoryOutputStream bytes;
    const auto writeSections = [&] (const Sections& sections)
    {
        for (const auto& section : sections)
            for (const auto value : section)
            {
                require (std::isfinite (value), "Nonfinite IIR coefficient.");
                bytes.writeDouble (value);
            }
    };
    if (m.s.fir())
    {
        for (int path = 0; path < m.fir.rows(); ++path)
            for (int t = 0; t < m.fir.cols(); ++t) bytes.writeFloat (float (m.fir(path,t)));
    }
    else
    {
        for (int i = 0; i < m.feed.rows(); ++i)
            for (int j = 0; j < m.feed.cols(); ++j) bytes.writeDouble (m.feed(i,j));
        for (const auto& path : m.parallel) writeSections (path);
        writeSections (m.basis.lowpassSos);
        for (const auto& filter : m.direct) writeSections (filter.sos);
    }
    require (bytes.getDataSize() <= 128*1024*1024, "MIMO payload exceeds 128 MiB.");
    return bytes.getMemoryBlock();
}

Var metadata (const Dataset& d, const Model& m, const String& stage, const String& packageHash)
{
    auto meta = obj();
    put (meta, "format", "sparc.mimo.native.v1");
    put (meta, "backend", m.s.backend);
    put (meta, "sample_rate", sr);
    put (meta, "payload_endian", "little");
    put (meta, "input_ids", list (d.inputs));
    put (meta, "output_ids", list (d.speakers));
    put (meta, "input_role", "pre_output_correction_programme");
    put (meta, "output_role", "measured_speaker_actuator");
    put (meta, "primary_outputs", list (d.primary));
    put (meta, "reference_delay_samples", m.delay);
    juce::Array<Var> delays;
    for (int i = 0; i < d.N; ++i)
        for (int j = 0; j < d.K; ++j) delays.add (m.pathDelays(i,j));
    put (meta, "path_delays_samples", delays);
    put (meta, "declared_new_buffer_samples", int (std::round (m.s.new_runtime_latency_ms * 48)));
    put (meta, "maximum_additional_samples", int (std::round (m.s.max_additional_delay_ms * 48)));
    put (meta, "reference_baked_in", true);
    put (meta, "contains_direct_eq", true);
    put (meta, "contains_lowband_mimo", true);
    put (meta, "makeup_gain_db", 0.0);
    put (meta, "offline_qualified", false);
    put (meta, "timing_qualified", d.timingQualified);
    put (meta, "status", "diagnostic_rejected");
    put (meta, "origin_kind", "measurement");
    put (meta, "physical_acceptance", "not_run");
    put (meta, "source_package_sha256", packageHash);
    put (meta, "generator", "sparc-native-mimo-v1");
    put (meta, "source_measurements", d.sources);
    put (meta, "generator_settings", m.s.json);
    put (meta, "stage_id", "lowband:" + stage);
    auto checks = obj();
    for (auto key : gates) put (checks, key, false);
    put (meta, "gates", checks);
    if (m.s.fir())
    {
        put (meta, "payload_layout", "output-input-tap-f32le");
        put (meta, "fir_length", int (m.fir.cols()));
    }
    else
    {
        put (meta, "payload_layout", "feed-parallel-lp-direct-f64le");
        put (meta, "parallel_sections", m.basis.count);
        put (meta, "lowpass_sections", int (m.basis.lowpassSos.size()));
        juce::Array<Var> counts;
        for (const auto& filter : m.direct) counts.add (int (filter.sos.size()));
        put (meta, "direct_section_counts", counts);
    }
    return meta;
}

juce::MemoryBlock encode (const Var& meta, const juce::MemoryBlock& payload)
{
    const String json = juce::JSON::toString (meta, true, 17);
    const auto size = json.getNumBytesAsUTF8();
    require (size <= 1024*1024, "MIMO metadata exceeds 1 MiB.");
    juce::MemoryOutputStream out;
    out.write ("SPMIMO01", 8);
    out.writeInt (1);
    out.writeInt (int (size));
    out.writeInt64 (juce::int64 (payload.getSize()));
    out.write (json.toRawUTF8(), size);
    out.write (payload.getData(), payload.getSize());
    const auto digest = juce::SHA256 (out.getData(), out.getDataSize()).getRawData();
    auto result = out.getMemoryBlock();
    result.insert (digest.getData(), digest.getSize(), 24);
    return result;
}

// Decode through the same bounded parser used by project restore and Apply.
// No qualification flags are granted until this exact realization is evaluated.
void reload (Model& m, const juce::MemoryBlock& bytes)
{
    std::shared_ptr<const LowbandMimoArtifact> artifact;
    String error;
    if (!decodeLowbandMimoArtifact (bytes.getData(), bytes.getSize(), artifact, error))
        throw std::runtime_error (error.toStdString());
    if (m.s.fir())
    {
        for (int path = 0; path < m.fir.rows(); ++path)
            for (int t = 0; t < m.fir.cols(); ++t)
                m.fir(path,t) = artifact->fir.at (size_t (path*artifact->firLength+t));
    }
    else
    {
        for (int i = 0; i < m.feed.rows(); ++i)
        {
            m.direct[i].sos = artifact->direct.at (size_t (i));
            for (int j = 0; j < m.feed.cols(); ++j)
            {
                const int cell = int (i*m.feed.cols()+j);
                m.feed(i,j) = artifact->feed.at (size_t (cell));
                auto& path = m.parallel.at (size_t (cell));
                for (int k = 0; k < artifact->parallelSections; ++k)
                    path.at (size_t (k)) = artifact->parallel.at (size_t (cell*artifact->parallelSections+k));
            }
        }
        m.basis.lowpassSos = artifact->lowpass;
    }
}

Var curves (const Dataset& d, const Model& m, int nfft, const Control& control)
{
    auto bins = logBins (12, 22000, std::clamp (40000/(d.P*d.K), 32, 256), m.nfft);
    // Keep the display frequencies but include the entire held-out measurement.
    for (auto& bin : bins) bin *= nfft / m.nfft;
    const Vec f = frequencies (bins, nfft);
    const auto transfer = matrixResponse (d, m, nfft, bins);
    const auto targets = targetResponse (d, m, f);
    juce::Array<Var> result;
    for (int p = 0; p < d.P; ++p)
    {
        control.check();
        CMat room (f.size(), d.N);
        for (int i = 0; i < d.N; ++i)
        {
            const auto h = rfft (d.ir (p,i), nfft);
            for (int b = 0; b < f.size(); ++b) room(b,i) = h[bins[b]];
        }
        for (int j = 0; j < d.K; ++j)
        {
            auto curve = obj();
            put (curve, "position", d.positions[p]);
            put (curve, "input", d.inputs[j]);
            put (curve, "frequency", list (f));
            juce::Array<Var> magnitudes, angles, errors;
            CVec after = CVec::Zero (f.size());
            for (int i = 0; i < d.N; ++i)
                after += room.col(i).cwiseProduct (transfer.col(i*d.K+j));
            for (int line = 0; line < 3; ++line)
            {
                juce::Array<Var> mag, angle, error;
                for (int b = 0; b < f.size(); ++b)
                {
                    const C target = targets[p](b,j);
                    C x = line == 0 ? room(b,d.primary[j]) : line == 1 ? after[b] : target;
                    mag.add (db (std::max (1e-12, std::abs (x))));
                    angle.add (std::arg (x)*180/pi);
                    if (line == 0) x *= phase (f[b], m.delay);
                    error.add (std::arg (x*std::conj (target))*180/pi);
                }
                magnitudes.add (mag);
                angles.add (angle);
                errors.add (error);
            }
            put (curve, "magnitude", magnitudes);
            put (curve, "phase", angles);
            put (curve, "phase_error", errors);
            result.add (curve);
        }
    }
    return result;
}
}

Var design (const Var& payload, const juce::File& directory, const Control& control)
{
    const auto request = directory.getChildFile ("request.json");
    writeJson (request, payload, 2);
    const auto settings = readSettings (payload["measurement"]["settings"], payload["domain"].toString() == "source");
    const auto d = loadDataset (payload, directory, control);
    auto m = solve (d, settings, control);
    control.report ("Checking final exported MIMO coefficients");
    const auto output = directory.getChildFile ("result");
    require (output.createDirectory().wasOk(), "Cannot create MIMO result directory.");
    const auto binary = coefficients (m);
    const auto digest = hash (binary);
    auto identity = obj();
    put (identity, "request_sha256", juce::SHA256 (request).toHexString());
    put (identity, "payload_sha256", digest);
    const auto manifest = output.getChildFile ("sha256.json");
    writeJson (manifest, identity, 1);
    auto meta = metadata (d, m, digest, juce::SHA256 (manifest).toHexString());
    reload (m, encode (meta, binary));
    const auto report = evaluate (d, m, control);
    const auto checks = report["gates"];
    const bool accepted = eligible (d, m, checks);
    const auto diagnostics = output.getChildFile ("diagnostics.json");
    writeJson (diagnostics, report, 64);
    put (meta, "source_diagnostics_sha256", juce::SHA256 (diagnostics).toHexString());
    put (meta, "status", report["status"]);
    put (meta, "gates", checks);
    put (meta, "offline_qualified", accepted && !settings.source());
    if (settings.source())
    {
        auto source = obj();
        put (source, "scope", "source_orir_only");
        put (source, "qualified", accepted);
        put (source, "physical_multipoint_qualified", false);
        put (source, "binaural_acceptance", "not_run");
        put (meta, "spatial_source", source);
    }

    control.check();
    const auto file = output.getChildFile ("candidate.sparcmimo");
    String sha;
    {
        const auto bytes = encode (meta, binary);
        require (file.replaceWithData (bytes.getData(), bytes.getSize()), "Cannot write native MIMO candidate.");
        sha = hash (bytes);
    }
    {
        String error;
        std::shared_ptr<const LowbandMimoArtifact> verified;
        if (!loadLowbandMimoArtifact (file, verified, error)) throw std::runtime_error (error.toStdString());
        require (juce::SHA256 (verified->encodedBytes.data(), verified->encodedBytes.size()).toHexString() == sha,
                 "MIMO artifact changed during verification.");
    }
    auto review = obj();
    put (review, "domain", settings.design_domain);
    put (review, "eligible", accepted);
    put (review, "physical_status", report["status"]);
    put (review, "artifact", file.getFullPathName());
    put (review, "sha256", sha);
    put (review, "gates", checks);
    put (review, "settings", settings.json);
    put (review, "warnings", d.warnings);
    put (review, "magnitude_rms_db", report["worst_position_magnitude_rms_db"]);
    put (review, "phase_rms_deg", report["worst_position_phase_rms_deg"]);
    put (review, "maximum_row_gain_db", report["maximum_coherent_row_gain_db"]);
    put (review, "added_delay_ms", report["additional_reference_delay_ms"]);
    put (review, "reserved_delay_ms", report["reserved_delay_ms"]);
    put (review, "processing_latency_samples", report["processing_latency_samples"]);
    put (review, "iir_decay_limit_active", report["iir_decay_limit_active"]);
    put (review, "curves", curves (d, m, int (report["evaluation_fft_size"]), control));
    put (review, "late_energy", report["late_energy"]);
    put (review, "selected_solver", m.stats.getProperty ("selected_solver", "linear constrained ADMM"));
    put (review, "source_acoustic_refinement", m.stats["source_acoustic_refinement"]);
    put (review, "timing_qualified", d.timingQualified);
    put (review, "coefficients_reloaded", true);
    control.check();
    writeJson (directory.getChildFile ("review.json"), review, 16);
    return review;
}
}
