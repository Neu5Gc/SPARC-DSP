#pragma once
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Spatial/IrExport.h"
#include <array>

namespace xtc
{
// One offline export surface. Selecting/visiting it never prepares filters,
// scans devices, writes preferences or changes the playing generation.
class IrExportComponent final : public juce::Component
{
public:
    IrExportComponent(AudioEngine&,std::shared_ptr<measurements::RoomCorrectionWorkspace> = {});
    ~IrExportComponent() override;
    void refreshAvailability();
    void activatePage() { refreshAvailability(); }
    void selectInstalledBrir();
    struct MeasurementExport
    {
        juce::String title, description;
        std::function<bool()> available;
        std::function<void()> write, prepare;
    };
    void setMeasurementExports(std::vector<MeasurementExport> entries)
    {measurementExports=std::move(entries);refreshAvailability();}
    std::function<void(spatial::IrExportStage)> onPrepareRequested;
    int getPreferredContentHeight(int width) const;
    void setPreferredContentSizeChangedCallback(std::function<void()> callback) { sizeChanged=std::move(callback); }
    void paint(juce::Graphics&) override;
    void resized() override;
    juce::String diagnosticText() const;
private:
    struct Layout
    {
        juce::Rectangle<int> help,leftCard,rightCard,heading,stage,description,availability,scope,status,folder,prepare,details;
        std::array<juce::Rectangle<int>,5> buttons;
        int height=0;
    };
    Layout measureLayout(int width) const;
    Layout layoutCache;
    void refreshLayout();
    std::function<void()> sizeChanged;
    int lastPreferredHeight=0;
    struct JobState { std::atomic<bool> cancelled{false}; };
    spatial::IrExportSnapshot capture(bool includeMeasurements);
    void updateSelection();
    void chooseDirectory();
    void start(spatial::IrExportSnapshot,spatial::IrExportStage,const juce::File&);
    void setBusy(bool);
    AudioEngine& engine;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace;
    juce::Label help,stageHeading,description,availability,scope,status,folder;
    juce::ComboBox stages;
    juce::TextButton prepareButton,detailsButton;
    juce::TextButton exportButton{juce::String::fromUTF8("IR 내보내기...")},refreshButton{juce::String::fromUTF8("가능한 단계 새로 고침")},cancelButton{juce::String::fromUTF8("내보내기 취소")},openButton{juce::String::fromUTF8("최근 내보내기 폴더 열기")},copyButton{juce::String::fromUTF8("내보내기 상태 복사")};
    std::vector<spatial::IrExportChoice> choices;
    static constexpr int firstMeasurementId=100;
    std::vector<MeasurementExport> measurementExports;
    const MeasurementExport* selectedMeasurement() const;
    juce::ThreadPool workers{1};
    std::shared_ptr<JobState> job;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::File lastDirectory;
    bool busy=false,explicitStage=false,specsExpanded=false;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(IrExportComponent)
};
}
