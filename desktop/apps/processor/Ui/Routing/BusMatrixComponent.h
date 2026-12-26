#pragma once

#include "JuceIncludes.h"
#include "Audio/Engine/RuntimePeakMonitor.h"
#include "Routing/RoutingModel.h"

#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace xtc
{
// A presentation snapshot. Each matrix stores cells in destination-major order:
// cells[destination * sourceLabels.size() + source]. The UI never owns DSP state.
struct BusMatrixCellSnapshot
{
    bool connected = false;
    float gain = 1.0f;
    juce::String firOwner;
    juce::String firDescription;
    bool editable = true;
    bool firEditable = false;
};

struct BusMatrixViewSnapshot
{
    juce::String title;
    std::vector<juce::String> sourceLabels;
    std::vector<juce::String> destinationLabels;
    std::vector<BusMatrixCellSnapshot> cells;
    std::vector<int> sourceIds, destinationIds; // Optional stable IDs for filtered views.

    const BusMatrixCellSnapshot* cellAt (int source, int destination) const noexcept;
    BusMatrixCellSnapshot* cellAt (int source, int destination) noexcept;
};

struct BusMatrixStageSnapshot
{
    juce::String title;
    juce::String status;
    bool visible = true;
    bool vstActive = false;
    bool bypassAvailable = false;
    bool bypassed = false;
    BusMatrixViewSnapshot direct;
    BusMatrixViewSnapshot beforeVst;
    BusMatrixViewSnapshot afterVst;
};

enum class BusMatrixSide { direct, beforeVst, afterVst };
enum class BusMatrixEditKind { setConnection, setGain, chooseFir, clearFir };

struct BusMatrixEdit
{
    int stage = 0; // 0: Input -> BUS1, 1: BUS1 -> BUS2, 2: BUS2 -> Hardware
    BusMatrixSide side = BusMatrixSide::direct;
    BusMatrixEditKind kind = BusMatrixEditKind::setConnection;
    int source = 0;
    int destination = 0;
    bool connected = false;
    float gain = 1.0f;
    juce::String firOwner;
};

// What a secondary click on a cell offers, in menu order.
std::vector<BusMatrixEditKind> busMatrixCellActions (const BusMatrixCellSnapshot&);
// Accepts -60 to +12 dB. Returns the linear gain of the path.
bool parseBusMatrixGainDb (const juce::String& text, double& gain);

// RoutingComponent can place this editor in Mix and translate onEdit into its
// graph configuration. Neither file selection nor graph installation runs here.
class BusMatrixComponent final : public juce::Component, private juce::Timer
{
public:
    BusMatrixComponent();
    ~BusMatrixComponent() override;

    void setStages (std::array<BusMatrixStageSnapshot, 3>);
    // Another project or output was loaded. A path that was disconnected before
    // must not pass its volume on to the same place in the new matrix.
    static void forgetDisconnectedGains() noexcept { ++gainGeneration; }
    void setStage (int);
    int getStage() const noexcept { return selectedStage; }
    int getPreferredHeight (int width) const noexcept;
    // Cell hit targets in this component's coordinates, including scroll offsets.
    // A cell outside its viewport retains its bounds but may be clipped.
    juce::Rectangle<int> getCellBounds (BusMatrixSide, int source, int destination) const noexcept;
    std::function<void(const BusMatrixEdit&)> onEdit;
    std::function<void(int stage, bool bypassed)> onBypassChanged;
    std::function<void()> onPreferredHeightChanged;

    using InputPeaks = std::array<RuntimePeakSnapshot, maximumProcessorInputChannels>;
    std::function<InputPeaks()> readInputMeters;
    void updateInputMeters (const InputPeaks&, std::uint32_t nowMs);
    bool isInputMeterTimerRunning() const noexcept { return isTimerRunning(); }
    juce::String getInputMeterText (int channel) const;
    int inputHeaderHeight (BusMatrixSide side) const noexcept;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct InputMeter { float db = -160; bool active = false, clip = false; juce::String text { "--" }; };
    std::array<InputMeter, maximumProcessorInputChannels> inputMeters;
    void updateMeterActivity();
    void timerCallback() override;
    class VisibilityWatcher final : public juce::ComponentMovementWatcher
    {
    public:
        explicit VisibilityWatcher (BusMatrixComponent& c) : juce::ComponentMovementWatcher (&c), owner (c) {}
        void componentMovedOrResized (bool, bool) override {}
        void componentPeerChanged() override { owner.updateMeterActivity(); }
        void componentVisibilityChanged() override { owner.updateMeterActivity(); }
    private:
        BusMatrixComponent& owner;
    };
    class MatrixView;
    friend class MatrixView;

    const BusMatrixViewSnapshot& viewFor (BusMatrixSide) const noexcept;
    BusMatrixViewSnapshot& viewFor (BusMatrixSide) noexcept;
    void selectCell (BusMatrixSide, int source, int destination, bool toggle);
    void toggleSelectedConnection();
    void clearRememberedGains();
    void showCellMenu();
    void askForGain (BusMatrixEdit);
    void refreshViews();
    void selectDefaultCell();

    inline static std::uint64_t gainGeneration = 0; // message thread
    std::uint64_t rememberedGeneration = 0;
    std::array<BusMatrixStageSnapshot, 3> stages;
    std::array<juce::TextButton, 3> stageButtons;
    std::unique_ptr<MatrixView> directView;
    std::unique_ptr<MatrixView> beforeView;
    std::unique_ptr<MatrixView> afterView;
    // Non-owning viewports are destroyed before their viewed components.
    juce::Viewport directViewport, beforeViewport, afterViewport;
    juce::Label statusLabel, directHeading, beforeHeading, afterHeading;
    juce::ToggleButton bypassButton;
    int selectedStage = 0;
    BusMatrixSide selectedSide = BusMatrixSide::direct;
    int selectedSource = -1;
    int selectedDestination = -1;
    bool refreshing = false;

    VisibilityWatcher visibilityWatcher { *this };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BusMatrixComponent)
};
} // namespace xtc
