#pragma once
#include "Measurements/MeasurementSetExporter.h"
#include <exception>
#include <functional>
#include <memory>

namespace xtc::measurement_ui
{
struct MeasurementExportResult
{
    juce::File target;
    bool succeeded = false;
    juce::String error;
};

// Lifetime-bound file work only. Publication is the core exporter's existing
// WAV+JSON transaction; a running transaction is never interrupted halfway.
class MeasurementExportJob final : public juce::ThreadPoolJob
{
public:
    using Completion = std::function<void(MeasurementExportResult)>;
    MeasurementExportJob (std::shared_ptr<const measurements::MeasurementResultSet> source,
                          juce::File destination,
                          measurements::MeasurementSetExportMetadata metadata,
                          Completion completion)
        : juce::ThreadPoolJob ("Save selected measurement paths"), snapshot (std::move (source)),
          target (std::move (destination)), exportMetadata (std::move (metadata)), completed (std::move (completion)) {}

    JobStatus runJob() override
    {
        MeasurementExportResult result;
        result.target = target;
        try
        {
            if (shouldExit()) result.error = "Save cancelled before writing.";
            else if (! snapshot) result.error = "No measurement snapshot was supplied.";
            else result.succeeded = measurements::MeasurementSetExporter::exportSelected (
                *snapshot, target, result.error, exportMetadata);
        }
        catch (const std::exception& error) { result.error = "Measurement save failed: " + juce::String (error.what()); }
        catch (...) { result.error = "Measurement save failed unexpectedly."; }
        juce::MessageManager::callAsync ([callback = std::move (completed), result = std::move (result)]() mutable
        { if (callback) callback (std::move (result)); });
        return jobHasFinished;
    }

private:
    const std::shared_ptr<const measurements::MeasurementResultSet> snapshot;
    const juce::File target;
    const measurements::MeasurementSetExportMetadata exportMetadata;
    Completion completed;
};
}
