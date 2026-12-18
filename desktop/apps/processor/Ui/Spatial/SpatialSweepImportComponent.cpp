#include "SpatialSweepImportComponent.h"
#include "Spatialization/DiracMeasurementSequence.h"

#include <mutex>
#include "UiTheme.h"
#include <algorithm>

namespace xtc
{
namespace
{
class SweepImportJob final : public juce::ThreadPoolJob
{
public:
    SweepImportJob (std::shared_ptr<SpatialSweepImportComponent::SharedState> stateToUse,
                    spatial::SweepImportOptions optionsToUse, int generationToUse)
        : ThreadPoolJob ("Spatial sweep import"), state (std::move (stateToUse)),
          options (std::move (optionsToUse)), generation (generationToUse) {}

    JobStatus runJob() override;
private:
    std::shared_ptr<SpatialSweepImportComponent::SharedState> state;
    spatial::SweepImportOptions options;
    int generation = 0;
};

juce::ThreadPool& importerPool()
{
    static juce::ThreadPool pool { 1 }; // Process lifetime: closing a panel never joins a worker.
    return pool;
}

void style (juce::TextEditor& component)
{
    ui::styleTextEditor(component);
    component.applyColourToAllText(ui::textColour(),true);
}
}

struct SpatialSweepImportComponent::SharedState
{
    std::atomic<int> generation { 0 };
    std::mutex mutex;
    spatial::SweepImportResult completed;
    bool ready = false, announced = false;
};

juce::ThreadPoolJob::JobStatus SweepImportJob::runJob()
{
    spatial::SweepImportResult result;
    try{result=spatial::importSpatialSweeps(options,[state=state,generation=generation]{return state->generation.load()!=generation;});}
    catch(...){result.error="Sweep import failed; no result was applied.";}
    if (state->generation.load() == generation)
    {
        const std::lock_guard<std::mutex> lock (state->mutex);
        if(state->generation.load()!=generation)return jobHasFinished;
        state->completed = result;
        state->ready = true; state->announced = false;
    }
    return jobHasFinished;
}

SpatialSweepImportComponent::SpatialSweepImportComponent (
    std::function<void (const std::vector<spatial::BrirAssignment>&, const juce::String&)> callback)
    : onImported (std::move (callback)), state (std::make_shared<SharedState>())
{
    title.setText (juce::String::fromUTF8("기준 신호를 사용한 다채널 스윕 가져오기"), juce::dontSendNotification);
    status.setText (juce::String::fromUTF8("녹음 파일을 선택하고 분석을 검토한 뒤 도출된 출력을 가져오세요."), juce::dontSendNotification);
    channelOrder.setMultiLine (true); channelOrder.setText (
        "FL, FC, FR, SL, SR, BL, BR, HFL, HFR, HFC, HSL, HSR, TFL, TFR, TML, TMR, TBL, TBR, TC, SUB1, SUB2, SUB3, SUB4, FL_repeat; FWL, SKIP, FWR, FWL_repeat");
    for (auto* editor : { &mainBinaural, &wideBinaural, &mainOmni, &wideOmni, &reference, &outputFolder, &channelOrder })
    { addAndMakeVisible (*editor); style (*editor); }
    for (auto* button : { &chooseMain, &chooseWide, &chooseMainOmni, &chooseWideOmni,
                          &chooseReference, &chooseOutput, &analyseButton, &importButton }) {addAndMakeVisible (*button);ui::styleSecondaryButton (*button);}
    addAndMakeVisible(layoutTemplate);ui::styleComboBox(layoutTemplate);
    layoutTemplate.addItem(juce::String::fromUTF8("통합 방향·머리 회전 좌/중/우 (검토 시퀀스)"),1);
    for(auto kind:spatial::measurementLayouts())layoutTemplate.addItem(juce::String(spatial::makeLayout(kind).label)+juce::String::fromUTF8(" (Dirac 배치 순서)"),(int)kind+2);
    layoutTemplate.setSelectedId(1,juce::dontSendNotification);
    layoutTemplate.onChange=[this]{
        if(layoutTemplate.getSelectedId()==1){channelOrder.setText("FL, FC, FR, SL, SR, BL, BR, HFL, HFR, HFC, HSL, HSR, TFL, TFR, TML, TMR, TBL, TBR, TC, SUB1, SUB2, SUB3, SUB4, FL_repeat; FWL, SKIP, FWR, FWL_repeat");return;}
        const auto selected=spatial::makeLayout((spatial::LayoutKind)(layoutTemplate.getSelectedId()-2));
        channelOrder.setText(spatial::diracSweepText(spatial::diracSweepPlan(selected,spatial::findChannel(selected,"LFE")>=0?1:0)));
    };
    for(auto* label:{&title,&status,&mappingLabel,&ringingHelp}){addAndMakeVisible(*label);label->setColour(juce::Label::textColourId,ui::textColour());}
    title.setFont(juce::FontOptions(24.0f,juce::Font::bold));
    mappingLabel.setText (juce::String::fromUTF8("재생 순서: 기본, 별도 와이드. 템플릿 순서를 확인하세요. SUB·반복은 품질 검증용입니다."), juce::dontSendNotification);
    for (auto* slider : { &omniChannel, &duration, &lowHz, &highHz, &referenceStart }) {addAndMakeVisible (*slider);slider->setSliderStyle(juce::Slider::IncDecButtons);slider->setTextBoxStyle(juce::Slider::TextBoxLeft,false,132,26);slider->setScrollWheelEnabled(false);ui::styleSliderTextBox(*slider);}
    omniChannel.setRange (0, 63, 1); omniChannel.setValue (0); omniChannel.setTextValueSuffix (juce::String::fromUTF8(" 무지향 채널"));
    duration.setRange (1, 10, .1); duration.setValue (5); duration.setTextValueSuffix (juce::String::fromUTF8(" 초 스윕"));
    lowHz.setRange (1, 1000, 1); lowHz.setValue (10); lowHz.setTextValueSuffix (juce::String::fromUTF8(" Hz 하한"));
    highHz.setRange (1000, 24000, 1); highHz.setValue (24000); highHz.setTextValueSuffix (juce::String::fromUTF8(" Hz 상한"));
    referenceStart.setRange(0,1200,.000001);referenceStart.setValue(3.866);referenceStart.setTextValueSuffix(juce::String::fromUTF8(" 초 기준 시작"));
    addAndMakeVisible(wideUsesFrontOmni);
    wideUsesFrontOmni.setColour(juce::ToggleButton::textColourId,ui::textColour());
    wideUsesFrontOmni.setTooltip(juce::String::fromUTF8("머리를 회전하여 같은 실제 FL/FR 스피커로 FWL/FWR을 측정한 경우에만 사용하세요. 별도 와이드 무지향 파일은 비워 두세요."));
    addAndMakeVisible (attenuateIsolatedRinging);
    attenuateIsolatedRinging.setColour (juce::ToggleButton::textColourId, ui::textColour());
    attenuateIsolatedRinging.setColour (juce::ToggleButton::tickColourId, ui::textColour());
    attenuateIsolatedRinging.setColour (juce::ToggleButton::tickDisabledColourId, ui::textColour().withAlpha (.4f));
    attenuateIsolatedRinging.setToggleState (true, juce::dontSendNotification);
    ringingHelp.setText (
        juce::String::fromUTF8("실제 실내 잔향을 포함해 인접 대역보다 오래 남는 좁은 공진을 줄입니다.\n"
        "직접음 도달 후 처음 80 ms는 유지됩니다. 원본 임펄스 응답은 raw/에 저장합니다."),
        juce::dontSendNotification);
    ringingHelp.setFont (juce::FontOptions (16.0f));
    ringingHelp.setJustificationType (juce::Justification::topLeft);
    attenuateIsolatedRinging.setTooltip (ringingHelp.getText());
    importButton.setEnabled (false);
    chooseMain.onClick = [this] { choose (mainBinaural); }; chooseWide.onClick = [this] { choose (wideBinaural); };
    chooseMainOmni.onClick = [this] { choose (mainOmni); }; chooseWideOmni.onClick = [this] { choose (wideOmni); };
    chooseReference.onClick = [this] { choose (reference); }; chooseOutput.onClick = [this] { choose (outputFolder); };
    ui::stylePrimaryButton (importButton);
    analyseButton.onClick = [this] { analyse(); }; importButton.onClick = [this] { importAccepted(); };
    addAndMakeVisible(resultDetails);ui::styleTextEditor(resultDetails);resultDetails.setMultiLine(true,true);resultDetails.setReadOnly(true);
    setSize (1000, 780);
    const auto invalidate = [this] { ++state->generation; importButton.setEnabled (false); const std::lock_guard<std::mutex> lock (state->mutex); state->ready = false; state->announced = false; };
    for (auto* editor : { &mainBinaural, &wideBinaural, &mainOmni, &wideOmni, &reference, &outputFolder, &channelOrder }) editor->onTextChange = invalidate;
    omniChannel.onValueChange = duration.onValueChange = lowHz.onValueChange = highHz.onValueChange = referenceStart.onValueChange = invalidate;
    wideUsesFrontOmni.onClick = invalidate;
    attenuateIsolatedRinging.onClick = invalidate;
    startTimerHz (10);
}

SpatialSweepImportComponent::~SpatialSweepImportComponent()
{
    state->generation.fetch_add (1);
    stopTimer();
}

void SpatialSweepImportComponent::choose (juce::TextEditor& target)
{
    if (chooser != nullptr) return;
    chooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8("스윕 녹음 파일 또는 출력 폴더 선택"),
        juce::File (target.getText()), "*.wav;*.wave", true);
    const auto safe = juce::Component::SafePointer<SpatialSweepImportComponent> (this);
    const auto safeTarget = juce::Component::SafePointer<juce::TextEditor> (&target);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                           | juce::FileBrowserComponent::canSelectDirectories,
        [safe, safeTarget] (const juce::FileChooser& selected)
        {
            if(safe==nullptr)return;const auto file=selected.getResult();
            juce::MessageManager::callAsync([safe]{if(safe!=nullptr)safe->chooser.reset();});
            if(safeTarget!=nullptr&&file.exists()){
                const auto value=safeTarget.getComponent()==&safe->outputFolder?file.getNonexistentChildFile("SPARC-import","",false):file;
                safeTarget->setText(value.getFullPathName(),true);}

        });
}

spatial::SweepImportOptions SpatialSweepImportComponent::snapshot() const
{
    spatial::SweepImportOptions options;
    options.mainBinauralFile = mainBinaural.getText(); options.wideBinauralFile = wideBinaural.getText();
    options.mainOmniFile = mainOmni.getText(); options.wideOmniFile = wideOmni.getText();
    options.wideUsesFrontOmni = wideUsesFrontOmni.getToggleState();
    options.attenuateIsolatedRinging = attenuateIsolatedRinging.getToggleState();
    options.suppliedReferenceFile = reference.getText(); options.outputDirectory = outputFolder.getText();
    options.omniChannel = (int) omniChannel.getValue(); options.sweepDurationSeconds = duration.getValue();
    options.startHz = lowHz.getValue(); options.endHz = highHz.getValue();
    options.referenceStartSample=(int)std::llround(referenceStart.getValue()*48000);options.referenceLengthSamples=(int)std::llround(options.sweepDurationSeconds*48000);
    const auto groups=juce::StringArray::fromTokens(channelOrder.getText(),";","");
    if(groups.size()>2)return options;
    const auto catalogue=spatial::channelCatalogue();
    for(int g=0;g<groups.size();++g){int ordinal=0;const auto labels=juce::StringArray::fromTokens(groups[g],",","");
        for(const auto& raw:labels){const auto label=raw.trim();if(label.isEmpty()){options.mapping.clear();return options;}
            spatial::SweepChannelMapping entry;entry.sourceName=label;entry.sweepOrdinal=ordinal++;
            entry.recording=g==0?spatial::SweepRecordingKind::mainBinaural:spatial::SweepRecordingKind::wideBinaural;
            entry.isRepeatDiagnostic=label.endsWith("_repeat");auto id=entry.isRepeatDiagnostic?label.dropLastCharacters(7):label;
            if(id=="C")id="FC";if(id=="HBL")id="HSL";if(id=="HBR")id="HSR";if(id=="TOP")id="TC";
            const bool sub=id=="SUB1"||id=="SUB2"||id=="SUB3"||id=="SUB4"||id=="LFE";
            const bool skip=id=="SKIP";
            if(!sub&&!skip&&spatial::findChannel(catalogue,id.toStdString())<0){options.mapping.clear();return options;}
            entry.channelId=id.toStdString();entry.render=!sub&&!skip&&!entry.isRepeatDiagnostic;options.mapping.push_back(std::move(entry));
        }}
    return options;

}

void SpatialSweepImportComponent::analyse()
{
    importButton.setEnabled (false);
    { const std::lock_guard<std::mutex> lock (state->mutex); state->ready = false; state->announced=false; state->completed = {}; }
    const auto generation = state->generation.fetch_add (1) + 1;
    status.setText (juce::String::fromUTF8("고정된 스냅샷 분석 중..."), juce::dontSendNotification);
    importerPool().addJob (new SweepImportJob (state, snapshot(), generation), true);
}

void SpatialSweepImportComponent::timerCallback()
{
    spatial::SweepImportResult result;
    { const std::lock_guard<std::mutex> lock (state->mutex);
      if (! state->ready || state->announced) return; result = state->completed; state->announced = true; }
    status.setText(result.cancelled?juce::String::fromUTF8("취소됨"):result?juce::String::fromUTF8("아래에서 검출된 타이밍을 검토한 뒤 가져오세요."):result.error,juce::dontSendNotification);
    resultDetails.setText(result?result.report:result.error,false);
    importButton.setEnabled ((bool) result);
    if (result)
    {
        const std::lock_guard<std::mutex> lock (state->mutex);
        state->completed = std::move (result); state->ready = true; // retain only reviewed immutable result
    }
}

void SpatialSweepImportComponent::importAccepted()
{
    spatial::SweepImportResult result;
    { const std::lock_guard<std::mutex> lock (state->mutex);
      if (! state->ready || ! state->completed) return;
      result = std::move (state->completed); state->completed = {}; state->ready = false; state->announced = false; }
    importButton.setEnabled (false);
    if (onImported) onImported (result.assignments, result.report);
}

void SpatialSweepImportComponent::paint (juce::Graphics& graphics)
{
    graphics.fillAll (ui::bodyColour());
}

void SpatialSweepImportComponent::resized()
{
    auto area = getLocalBounds().reduced (12);
    title.setBounds (area.removeFromTop (28)); status.setBounds (area.removeFromTop (48));
    auto row = [&] (juce::TextButton& button, juce::TextEditor& editor)
    { auto line = area.removeFromTop (30); button.setBounds (line.removeFromLeft (150)); editor.setBounds (line); };
    row (chooseMain, mainBinaural); row (chooseWide, wideBinaural); row (chooseMainOmni, mainOmni); row (chooseWideOmni, wideOmni);
    wideUsesFrontOmni.setBounds(area.removeFromTop(28));
    row (chooseReference, reference); row (chooseOutput, outputFolder);
    auto values=area.removeFromTop(36);const int cell=values.getWidth()/5;
    for(auto* slider:{&omniChannel,&duration,&lowHz,&highHz,&referenceStart})slider->setBounds(values.removeFromLeft(cell).reduced(2,3));
    attenuateIsolatedRinging.setBounds (area.removeFromTop (26));
    ringingHelp.setBounds (area.removeFromTop (36));
    layoutTemplate.setBounds(area.removeFromTop(32));mappingLabel.setBounds (area.removeFromTop (22)); channelOrder.setBounds (area.removeFromTop (60));
    auto actions = area.removeFromBottom (32); analyseButton.setBounds (actions.removeFromLeft (120)); importButton.setBounds (actions.removeFromLeft (190));
    resultDetails.setBounds(area.reduced(0,8));
}
}
