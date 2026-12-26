#pragma once

#include "JuceIncludes.h"
#include <functional>
#include <memory>

namespace xtc
{
class AppStateStore;
class AudioEngine;
class RoutingComponent;
class MainComponent;
class SpatialSession;
class ProjectComponent;
namespace measurements { class RoomCorrectionWorkspace; }
namespace persistence {struct SystemPresetSnapshot;}

// A native chooser returns a path, without proof that replacement was approved.
enum class SaveTargetDecision { cancel, create, replace };
void confirmChosenSaveTarget(juce::ScopedMessageBox&,const juce::File&,std::function<void(SaveTargetDecision)>);

// Owns Project capture, background save/load, dirty state and installation.
// Dependencies must outlive the controller. Construct and call on the message
// thread; no UI child ownership or audio callback work is performed here.
class ProjectController final : public juce::Component
{
public:
    ProjectController(AppStateStore&, AudioEngine&, RoutingComponent&, MainComponent&,
                      SpatialSession&, std::shared_ptr<measurements::RoomCorrectionWorkspace>,
                      ProjectComponent&);
    ~ProjectController() override;

    void openRecentProject();
    void requestClose(std::function<void()> continuation);

    // Equivalent file-based intents for callers without a native file chooser.
    // New/Open still ask about unsaved edits; Save retains newer edits as dirty.
    void openProjectFile(const juce::File&);
    // A new destination stays exclusive through queued capture and publication.
    void saveProjectFile(const juce::File&,bool allowOverwrite=false);
    void newProject();
    bool isBusy() const noexcept;
    void adoptPlaybackRuntimeRouting();

    // The root locks affected editors while opening. RC keeps ownership of
    // plant notifications and updates its baseline after routing installation.
    std::function<void(bool)> onProjectLoadingChanged;
    std::function<void()> onRoutingInstalled;
    // The last argument is set if the refusal ends on its own; the request then waits.
    std::function<bool(persistence::SystemPresetSnapshot&,juce::String&,bool&)> capturePlaybackOutputs;
    std::function<void(const persistence::SystemPresetSnapshot&)> restorePlaybackOutputs;
    std::function<std::uint64_t()> readPlaybackOutputRevision;

private:
    friend struct ProjectShutdownChecks;
    double settleTimeoutMs=15000.0;
    struct JobShutdownState
    {
        int graceMilliseconds = 5000;
        // Empty in production; set before dispatch by deterministic tests.
        // The observer owns its synchronization and never accesses the UI.
        std::function<void(const char*)> checkpoint;
    };
    std::shared_ptr<JobShutdownState> jobShutdown = std::make_shared<JobShutdownState>();
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProjectController)
};
} // namespace xtc
