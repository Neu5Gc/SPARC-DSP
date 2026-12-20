#pragma once
#include "SpatialBrir.h"
#include "SpatialConfiguration.h"

namespace xtc::spatial
{
// Worker-produced display cache. Values retain physical scale; no ear gain matching.
// Impulse time axes refer to their respective source/processed file origins.
struct BrirReviewChannel
{
    juce::String id;
    std::vector<double> beforeTimeMs, afterTimeMs;
    std::array<std::vector<float>, 2> beforeImpulse, afterImpulse;
    std::vector<double> frequencyHz;
    std::array<std::vector<float>, 2> beforeMagnitudeDb, afterMagnitudeDb;
    std::vector<acoustic::EtcTrace> etc;
    BrirTimingReport timing;
    int removedPrefixSamples = 0;
    double removedPrefixEnergyDb = -300.0, noiseEnergyChangeDb = 0.0;
    juce::String notes;
};

// Snapshot of a successful installed preparation, never reconstructed from draft
// controls. Original is optional RAW input; prepared.analysis.before is preferred
// for QA because speaker/room correction defines the effective original.
struct SpatialBrirExportData
{
    PreparedSpatialBrir prepared;
    std::vector<StereoBrir> original;
    SpatialConfiguration configuration;
    std::array<std::vector<PostEqBiquad>, 3> postEqFilters;
    juce::String report;
    std::vector<BrirReviewChannel> channels;
};

// Offline workers only. Cache installation is transactional on success.
bool buildSpatialBrirReview (SpatialBrirExportData&, juce::String& error,
                             const std::function<bool()>& shouldCancel = {});

// A new directory is required. Float32 files retain coefficients, and BRIRs never
// contain headphone EQ. Disabled EQ exports a delta; linked/independent bank
// selection exactly matches SpatialGraph. A COMPLETE marker is written last;
// failed/cancelled directories remain visibly INCOMPLETE and are not overwritten.
bool exportSpatialBrirSet (const SpatialBrirExportData&, const juce::File& newDirectory,
                           juce::String& error, const std::function<bool()>& shouldCancel = {});
}
