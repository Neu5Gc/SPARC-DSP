#pragma once

#include "SpatialConfiguration.h"

#include <functional>
#include <optional>

namespace xtc::spatial
{
enum class SweepRecordingKind { mainBinaural, wideBinaural, mainOmni, wideOmni };

struct SweepChannelMapping
{
    juce::String sourceName;       // User-visible supplied-order label.
    std::string channelId;         // Canonical SpatialLayout ID after explicit aliasing.
    int sweepOrdinal = 0;          // Zero-based sweep within this recording.
    SweepRecordingKind recording = SweepRecordingKind::mainBinaural;
    bool render = true;            // SUB/repeat remain diagnostics only.
    bool isRepeatDiagnostic = false;
};

struct SweepImportOptions
{
    juce::File mainBinauralFile, wideBinauralFile;
    juce::File mainOmniFile, wideOmniFile;
    juce::File suppliedReferenceFile; // Optional mono/stereo explicit reference.
    juce::File outputDirectory;       // Must be a new derived-output folder.
    std::vector<SweepChannelMapping> mapping;
    double sampleRate = 48000.0;
    double sweepDurationSeconds = 5.0;
    double startHz = 10.0, endHz = 24000.0;
    int omniChannel = -1; // Optional; never attach SECS automatically.
    int maximumImpulseSamples = 48000;
    int referenceStartSample = -1, referenceLengthSamples = 0; // Explicit crop for a supplied whole-recording reference.
    bool referenceIsSynthetic = true;
    // Explicit provenance: wide ears were captured by rotating the head while
    // the physical FL/FR speakers stayed in place. Never infer from filenames.
    bool wideUsesFrontOmni = false;
    // New imports only; original deconvolution is retained under raw/.
    bool attenuateIsolatedRinging = true;
};

struct SweepImportDiagnostic
{
    juce::String sourceName, canonicalId, recording;
    int sweepOrdinal = 0;
    bool rendered = false, accepted = false;
    int detectedStartSample = -1, peakSample = -1;
    double peakAbs = 0.0, relativeGainDb = 0.0;
    juce::String note;
};

struct SweepImportResult
{
    std::vector<BrirAssignment> assignments;
    std::vector<SweepImportDiagnostic> diagnostics;
    juce::String report, error;
    bool cancelled = false;
    explicit operator bool() const noexcept { return error.isEmpty() && ! assignments.empty() && ! cancelled; }
};

// The returned order is editable. HBL/HBR and TOP are recorded as aliases for
// canonical HSL/HSR and TC; geometry is the current layout's stated assumption.
std::vector<SweepChannelMapping> defaultSweepChannelOrder();

// Offline only. It preserves per-ear gain and timing, derives common support
// without ear-wise normalization, and writes only new float WAV/manifest assets.
SweepImportResult importSpatialSweeps (const SweepImportOptions&,
                                       const std::function<bool()>& shouldCancel = {});
}