#pragma once
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Spatialization/SpatialConfiguration.h"
#include <atomic>
#include <memory>
#include <mutex>

namespace xtc::mimo
{
juce::var copy(const juce::var&);
juce::String fingerprint(const juce::var& measurement);
juce::String designKey(const juce::var& recipe); // content identity, independent of Project extraction paths
juce::File cacheDirectory();
juce::File findRuntime();
juce::var loadSchema(const juce::File& runtime, juce::String& error);
juce::var emptyRecipe(bool source);
// Recipe files are managed measurement snapshots, never user-created job files.
// The callback also visits retained review/candidate assets for portable Projects.
bool visitRecipeFiles(juce::var&, const std::function<bool(juce::String&)>&);
bool validRecipe(const juce::var&);
// A generated design that is gone can be generated again from the captures.
void forgetMissingDesign(juce::var& recipe);
// Cheap source-only binding check, not a physical capture-clock declaration.
bool hasAutomaticSourceReference(const juce::var& recipe);

struct Capture
{
    juce::var measurement;
    juce::String error;
    explicit operator bool()const noexcept{return error.isEmpty()&&measurement.isObject();}
};
// Control workers only. Source design snapshots use the effective pre-MIMO
// ORIR after explicit BRIR preprocessing, with immutable raw WAV provenance.
// Physical capture retains complete raw measurements, without source edits.
Capture captureSource(const spatial::SpatialConfiguration&, const juce::File& directory,
                      const std::function<bool()>& cancelled = {});
Capture capturePhysical(const measurements::RoomCorrectionWorkspace::Snapshot&,
                        const RoutingState&, const juce::File& directory,
                        const std::function<bool()>& cancelled = {}, const juce::String& currentTopology = {},
                        const juce::String& calibrationIdentity = {});
juce::var mergeCaptures(const juce::var& current, const juce::var& added);

class DesignJob final
{
public:
    struct Status
    {
        bool running=false, complete=false, cancelled=false;
        juce::String detail, inputKey;
        juce::var review;
        juce::File directory;
    };
    DesignJob();
    ~DesignJob(); // cancellation only; never joins on a message/audio thread
    DesignJob(const DesignJob&)=delete;
    void start(const juce::var& recipe, const juce::File& runtime={},
               const juce::File& jobs={});
    void cancel() noexcept;
    Status status() const; // message-thread scalar/var snapshot; no file access
private:
    struct State;
    std::shared_ptr<State> state;
};
}
