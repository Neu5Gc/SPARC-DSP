#pragma once

#include "JuceIncludes.h"

#include "Routing/RoutingModel.h"

#include <functional>
#include <memory>
#include <vector>

namespace xtc
{
class RoutingComponent;
namespace spatial { struct SpatialGraphDesign; }

// True when the engine refused a routing state only because an earlier change is
// still completing. The same state is accepted a moment later.
bool isTransientRoutingError (const juce::String& error);

// A scene compiles the speaker XTC itself and holds the old static filters in bypass.
bool installedSceneUsesXtc (const spatial::SpatialGraphDesign&) noexcept;

class RoutingInteractionController final : private juce::Timer
{
public:
    // A batch replaces only a batch targeting the same set of physical outputs.
    enum class EditKind { eq, gain, delay, filter, calibration, links };
    using Edit = std::function<void (RoutingState&)>;
    using EditResult = std::function<void (bool installed, const juce::String& error)>;

    explicit RoutingInteractionController (RoutingComponent& ownerToUse);
    ~RoutingInteractionController() override;

    void chooseConvolutionFile (ChannelLayer layer, int channelIndex);
    void chooseHardwareOutputMultichannelConvolution (std::vector<int> outputIndices);
    void openPeqEditor (ChannelLayer layer, int channelIndex);

    // An output crossfade takes 50 ms and mouse edits arrive faster. The newest
    // value waits here and is installed as soon as the engine accepts it.
    void submitEdit (EditKind, ChannelLayer, int channelIndex, Edit, EditResult = {},
                     std::vector<int> batchOutputs = {});
    void cancelEdit (EditKind, ChannelLayer, int channelIndex);
    bool hasPendingEdits() const noexcept { return ! pendingEdits.empty(); }
    void applyPendingEdits (RoutingState&) const;
    // The edits are stored elsewhere already; their output numbers no longer apply.
    void settlePendingEdits();
    bool flushPendingEdits (juce::String& error);

private:
    struct Pending
    {
        EditKind kind;
        ChannelLayer layer;
        int channel;
        Edit apply;
        EditResult finished;
        std::vector<int> batchOutputs;
    };
    struct Context
    {
        std::uint64_t restore = 0;
        int bank = -1;
        juce::String topology;
        bool operator== (const Context&) const = default;
    };
    Context currentContext() const;
    void timerCallback() override;
    bool installPendingEdits (juce::String& error);
    void failPendingEdits (const juce::String& error);

    RoutingComponent& owner;
    std::unique_ptr<juce::FileChooser> pendingFileChooser;
    std::vector<Pending> pendingEdits, failedEdits;
    juce::String failure;
    bool failureAwaitingFlush = false;
    Context context;
    bool installing = false;
    int waitedTicks = 0;
};
} // namespace xtc
