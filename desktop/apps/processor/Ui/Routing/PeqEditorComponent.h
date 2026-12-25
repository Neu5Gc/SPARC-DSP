#pragma once

#include "JuceIncludes.h"

#include "Persistence/AppStateStore.h"
#include "Routing/RoutingModel.h"

#include <functional>
#include <array>

namespace xtc
{
class PeqEditorComponent final : public juce::Component
{
public:
    PeqEditorComponent (ChannelDspConfig configToEdit,
                        bool showTrControlsToUse,
                        AppStateStore& stateStoreToUse,
                        std::function<void(const ChannelDspConfig&)> onChangeToUse);
    ~PeqEditorComponent() override;
    // Standalone editors share the controls without owning application settings.
    PeqEditorComponent (ChannelDspConfig configToEdit, bool showTrControlsToUse,
                        juce::File importDirectoryToUse,
                        std::function<void(const ChannelDspConfig&)> onChangeToUse);
    // Read-only generated correction is composed with the editable bank in the
    // plot, never copied into the manual configuration or clipboard export.
    void setFixedCorrection (std::vector<PeqBandConfig> bands);
    // Actual preview failures remain inline; static guidance can use metadata only.
    void setPreviewNotice (const juce::String&, bool showInline = true);
    double getSuggestedHeadroomGainDb() const noexcept;

    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void focusOfChildComponentChanged(FocusChangeType) override;
    void setConfig (const ChannelDspConfig&); // External update; never calls onChange.
    const ChannelDspConfig& getConfig() const noexcept { return config; }
    int getPreferredContentHeight (int width) const;
    void setCompactPresentation(bool);
    bool importEqText (const juce::String&);
    void copyEqToClipboard();
    bool pasteEqFromClipboard();

private:
    friend struct PeqTextTestAccess;
    static int getPreferredPlotHeight (int width) noexcept;
    int plotHeightForWidth(int width) const noexcept;
    int bandHeightForWidth(int width) const noexcept;
    void layoutBandHeadings(juce::Rectangle<int>);
    std::function<juce::String()> readClipboard = [] { return juce::SystemClipboard::getTextFromClipboard(); };
    std::function<void(const juce::String&)> writeClipboard = [] (const juce::String& text) { juce::SystemClipboard::copyTextToClipboard (text); };
    struct BandRow
    {
        std::unique_ptr<juce::ToggleButton> enabled;
        std::unique_ptr<juce::ComboBox> type;
        std::unique_ptr<juce::Slider> frequency;
        std::unique_ptr<juce::Slider> gain;
        std::unique_ptr<juce::Slider> q;
        std::unique_ptr<juce::TextButton> remove;
    };

    bool handleClipboardKey (const juce::KeyPress&, juce::Component* focused);
    void rebuildBandControls();
    void showBandValues();
    void layoutBandRows();
    void updateBandRowState (size_t index);
    void commit (bool notifyChange = true);
    void chooseRewEqImportFile();
    void setImportStatus (const juce::String&, const juce::String& detail = {});

    juce::File importDirectory;
    ChannelDspConfig config;
    bool showTrControls = false;
    bool compactPresentation = false;
    std::function<void(const ChannelDspConfig&)> onChange;
    class PeqPlotComponent;
    std::unique_ptr<PeqPlotComponent> plot;
    juce::Label gainLabel;
    juce::Slider gainSlider;
    juce::TextButton addBandButton;
    juce::TextButton importRewButton;
    juce::TextButton copyEqButton { "Copy" };
    juce::TextButton pasteEqButton { "Paste" };
    juce::Label headroomLabel;
    juce::Label importStatusLabel;
    std::array<juce::Label,3> bandHeadings;
    juce::Label trSlopeTitleLabel;
    juce::ToggleButton trSlopeEnableButton;
    juce::Label trSlopePivotLabel;
    juce::Slider trSlopePivotSlider;
    juce::Label trSlopeAmountLabel;
    juce::Slider trSlopeAmountSlider;
    juce::Label trSlopeBoostCapLabel;
    juce::Slider trSlopeBoostCapSlider;
    juce::Label trSlopeCutFloorLabel;
    juce::Slider trSlopeCutFloorSlider;
    juce::Label trCompressorTitleLabel;
    juce::ToggleButton trCompressorEnableButton;
    juce::Label trCompressorThresholdLabel;
    juce::Slider trCompressorThresholdSlider;
    juce::Label trCompressorRatioLabel;
    juce::Slider trCompressorRatioSlider;
    juce::Label trCompressorKneeLabel;
    juce::Slider trCompressorKneeSlider;
    juce::Label trCompressorMakeupLabel;
    juce::Slider trCompressorMakeupSlider;
    juce::Label trCompressorAttackLabel;
    juce::Slider trCompressorAttackSlider;
    juce::Label trCompressorReleaseLabel;
    juce::Slider trCompressorReleaseSlider;
    juce::Viewport bandListViewport;
    juce::Component bandListContent;
    std::unique_ptr<juce::FileChooser> importChooser;
    std::vector<BandRow> rows;
};
} // namespace xtc
