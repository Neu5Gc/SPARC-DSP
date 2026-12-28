#pragma once
#include "Mimo/MimoAuthoring.h"
#include <functional>
#include <utility>

namespace xtc
{
// Shared authoring surface. It owns no audio/device lifecycle and never joins
// its solver from the message thread. Capture factories snapshot on explicit use.
class MimoDesigner final : public juce::Component, private juce::Timer
{
public:
    using Cancel = std::function<bool()>;
    using CaptureWork = std::function<mimo::Capture(const juce::File&, const Cancel&)>;
    using CaptureFactory = std::function<CaptureWork()>;
    using Completion = std::function<void(bool,juce::String)>;
    using Apply = std::function<void(const juce::File&,const juce::String&,Completion)>;
    MimoDesigner(juce::var recipe, CaptureFactory, std::function<void(juce::var)> draft, Apply,
                 const juce::File& runtime = {},const juce::File& managedDirectory = {});
    ~MimoDesigner() override;
    void resized() override;
    void paint(juce::Graphics&) override;
    void cancel();
    void setEmbeddedMode(bool);
    int getPreferredContentHeight(int width) const;
    void setPreferredContentSizeChangedCallback(std::function<void()> callback)
    {preferredContentSizeChanged=std::move(callback);lastPreferredHeight=-1;requestPreferredSizeUpdate();}
    juce::var recipeSnapshot()const{return mimo::copy(recipe);}
    bool canApply()const;
private:
    friend struct MimoDesignerTestAccess;
    class Form;
    class Curves;
    class StepsTabs final:public juce::TabbedComponent
    {
    public:
        StepsTabs():juce::TabbedComponent(juce::TabbedButtonBar::TabsAtTop){}
        std::function<void()> onSelectionChanged;
        void currentTabChanged(int,const juce::String&) override {if(onSelectionChanged)onSelectionChanged();}
    };
    void timerCallback() override;
    void changed(bool measurementChanged = false);
    bool automaticSourceReference();
    void updateGenerateAvailability();
    void rebuildMeasurements();
    void capture();
    void chooseHybrid(bool active);
    void startHybrid(const juce::File&,bool active);
    std::unique_ptr<juce::FileChooser> hybridChooser;
    void generate();
    void reviewResult(const juce::var&);
    void restoreReview();
    void beginOperation(const juce::String&);
    void updateOperationProgress(const juce::String&);
    void endOperation();
    void requestPreferredSizeUpdate();
    int reviewContentHeight(int width) const;
    juce::var recipe, schema, review;
    juce::String generationKey;
    CaptureFactory captureFactory;
    std::function<void(juce::var)> saveDraft;
    Apply applyResult;
    juce::File runtime,managedDirectory;
    mimo::DesignJob job;
    std::shared_ptr<std::atomic<bool>> captureStop;
    unsigned revision=0,generatedRevision=0,captureGeneration=0;
    // Availability is a GUI cache, never authority for generation or apply.
    // This instance deep-copies its loaded recipe; measurement edits/capture
    // advance this revision, while unrelated solver settings reuse the result.
    unsigned measurementRevision=0,automaticReferenceRevision=~0u;
    bool automaticReference=false;
    bool capturing=false,applying=false,jobObserved=false;
    std::unique_ptr<Form> measurementForm,optionForm;
    std::unique_ptr<Curves> curves;
    StepsTabs tabs;
    juce::Viewport measurements,options;
    juce::Component reviewPage;
    juce::Label heading,description,status,referenceStatus;
    double operationProgress=0,operationStartedMs=0;
    int lastReportedIteration=-1,operationIterationLimit=0,lastPreferredHeight=-1;
    bool embedded=false,sizeUpdatePending=false;
    juce::String operationStage;
    juce::ProgressBar progress{operationProgress};
    std::function<void()> preferredContentSizeChanged;
    juce::TextEditor report;
    juce::ComboBox curveSelection,phaseDisplay;
    juce::ToggleButton reference{juce::String::fromUTF8("공통 캡처 클록·레벨·직접음 도달 표식을 확인했습니다")};
    juce::TextButton add{juce::String::fromUTF8("현재 측정 사용")},generateButton{juce::String::fromUTF8("MIMO 생성")},stop{juce::String::fromUTF8("계산 취소")},apply{juce::String::fromUTF8("검토한 필터 적용")};
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MimoDesigner)
};

}
