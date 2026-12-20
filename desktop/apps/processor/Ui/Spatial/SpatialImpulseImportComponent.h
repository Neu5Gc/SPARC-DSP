#pragma once

#include "Spatialization/SpatialImpulseImport.h"

#include <atomic>
#include <functional>
#include <memory>

namespace xtc
{
class SpatialImpulseImportComponent final : public juce::Component, private juce::Timer, private juce::AsyncUpdater
{
public:
    SpatialImpulseImportComponent (spatial::LayoutKind currentLayout, double distanceMetres,
                                  std::function<void (const spatial::ImpulseBatchResult&)> onImported, bool receiverDefault = false);
    ~SpatialImpulseImportComponent() override;
    struct SharedState;
    // Worker-only asset extraction; never restores the saved input/output device
    // or requires its channel count. Returned files live in the managed cache.
    static spatial::ImpulseBatchResult reviewProjectResponses(const juce::File&,
        const juce::File& assetDirectory,const std::function<bool()>& cancelled={});

    void paint (juce::Graphics&) override;
    void resized() override;
    void showAttachError (const juce::String&);
    void showAttachSuccess(int directions);
    void setCompactPresentation(bool);
    int getPreferredContentHeight(int width) const;
    std::function<void()> onPreferredHeightChanged;
    void setSourceFiles(const juce::String& brir,const juce::String& orir)
    {brirFile.setText(brir,false);omniFile.setText(orir,false);invalidateReview();}

private:
    friend struct SpatialImpulseImportUiTestAccess;
    friend struct SpatialImpulseImportCompactUiTestAccess;
    void choose (juce::TextEditor&, bool directory);
    void commitPickedFile(juce::TextEditor&,const juce::File&);
    void invalidateReview();
    void updateSource();
    void updateProfileOrder();
    void review();
    void attachReviewed();
    void timerCallback() override;
    void handleAsyncUpdate() override;
    void requestPreferredHeightUpdate();
    void requestAutomaticReview();
    juce::String compactReviewText(const spatial::ImpulseBatchResult&) const;
    void setResultText(const juce::String&);
    int resultPreferredHeight(int width) const;
    spatial::ImpulseBatchOptions snapshot() const;
    juce::String requestKey() const;
    juce::String reviewedRequestKey;
    bool compactPresentation=false;
    bool automaticReviewPending=false,connectionAccepted=false;
    juce::String automaticReviewKey;
    juce::String resultText;
    mutable juce::TextEditor resultMeasure;
    mutable bool resultMeasureNeedsText=true;
    mutable int resultMeasureWidth=-1,resultMeasureHeight=0;
    int notifiedWidth=-1,notifiedHeight=-1;
    juce::File managedAssetDirectory; // Optional isolated cache for embedded/test hosts.

    const spatial::LayoutKind currentLayout;
    const double distanceMetres;
    std::function<void (const spatial::ImpulseBatchResult&)> onImported;
    std::shared_ptr<SharedState> state;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Label title, help, status, sourceLabel, orderLabel, mappingHelp, preservationHelp;
    juce::ComboBox source, orderPreset, packing, firstProfile, secondProfile, subwooferSlots;
    juce::ToggleButton includesLfe{"WAV includes LFE measurement slots"};
    juce::TextEditor brirFile, omniFile, folder, channelOrder, resultDetails, leftMap, rightMap, omniMap;
    juce::ToggleButton wideUsesFrontOmni { "Wide recorded by head turn: reuse FL / FR ORIR" };
    juce::TextButton chooseBrir { "BRIR WAV..." }, chooseOmni { "ORIR WAV..." }, chooseFolder { "Files folder..." };
    juce::TextButton reviewButton { "Review" }, attachButton { "Attach reviewed result" };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpatialImpulseImportComponent)
};
}
