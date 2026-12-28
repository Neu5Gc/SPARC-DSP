#include "../StudioModal.h"
#include "Measurements/MultiHeadphoneIemBridgeEq.h"
#include "Persistence/AppPaths.h"
#include "SpatialPostEqComponent.h"
#include "UiTheme.h"

#include "Spatialization/SquigLinkImport.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>

namespace xtc
{
namespace
{
class IemBridgePanel final : public juce::Component
{
public:
    explicit IemBridgePanel(std::function<void(const spatial::SpatialPostEqSettings&)> accept)
        : onAccept(std::move(accept))
    {
        for (auto* b : {&pair, &target, &apply, &undo})
        {
            addAndMakeVisible(*b);
            ui::styleSecondaryButton(*b);
        }
        addAndMakeVisible(status);
        status.setColour(juce::Label::textColourId,ui::textColour());
        status.setJustificationType(juce::Justification::topLeft);
        pair.onClick = [this]{ choose(pending.empty() ? Personal : Published); };
        target.onClick = [this]{ choose(Iem); };
        undo.onClick = [this]
        {
            if (!pending.empty()) pending.clear();
            else if (!refs.empty()) { refs.pop_back(); names.pop_back(); }
            update();
        };
        apply.onClick = [this]
        {
            iem::Design d;
            if (!iem::design(refs, response, d))
                return update(juce::String::fromUTF8("모든 파일이 500 Hz부터 12 kHz까지 포함해야 합니다."));
            spatial::SpatialPostEqSettings next;
            next.enabled = next.linked = true;
            next.manual[0].gainDb = d.gainDb;
            for (auto b : d.bands)
                next.manual[0].bands.push_back({true,PeqBandType::bell,b.hz,b.gainDb,b.q});
            auto acceptResult = onAccept;
            if (auto* modal = findParentComponentOfClass<ui::StudioModal>()) modal->finish(1);
            acceptResult(next);
        };
        update();
        setSize(560,300);
    }
    void resized() override
    {
        auto area = getLocalBounds().reduced(12);
        auto row = area.removeFromTop(40);
        undo.setBounds(row.removeFromRight(128).reduced(2));
        pair.setBounds(row.reduced(2));
        target.setBounds(area.removeFromTop(40).reduced(2));
        apply.setBounds(area.removeFromBottom(40).reduced(2));
        status.setBounds(area.reduced(2));
    }
private:
    enum Role { Personal, Published, Iem };
    void update(juce::String error = {})
    {
        pair.setButtonText(juce::String::fromUTF8(pending.empty() ? "① 헤드폰 개인 실측 추가" : "② 같은 기종의 공개 측정 선택"));
        undo.setEnabled(!refs.empty() || !pending.empty());
        apply.setEnabled(!refs.empty() && pending.empty() && !response.empty());
        status.setText(juce::String((int)refs.size()) + juce::String::fromUTF8("쌍  ·  ") + (pending.empty() ? (names.empty() ? juce::String{} : names.back()) : personalName)
            + "\nIEM  ·  " + iemName + "\n" + (error.isNotEmpty() ? error :
            juce::String::fromUTF8("같은 측정 사이트의 공개 FR을 사용하세요. 각 파일은 Hz와 dB 두 열입니다.\n한 쌍부터 가능하며 여러 기종을 권장합니다. 현재 EQ를 교체하므로 먼저 프리셋을 저장하세요.")),
            juce::dontSendNotification);
    }
    void choose(Role role)
    {
        chooser = std::make_unique<juce::FileChooser>(role == Iem ? target.getButtonText() : pair.getButtonText(),
                                                      juce::File{}, "*.txt;*.csv;*.frd");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe=juce::Component::SafePointer<IemBridgePanel>(this),role](const juce::FileChooser& fc)
            {
                if (safe && fc.getResult() != juce::File{}) safe->read(role,fc.getResult());
            });
    }
    void read(Role role, const juce::File& file)
    {
        juce::MemoryBlock bytes;
        iem::Curve c;
        if (file.getSize() <= 0 || file.getSize() > 4194304 || !file.loadFileAsData(bytes)
            || !iem::parse({static_cast<const char*>(bytes.getData()), bytes.getSize()},c))
            return update(juce::String::fromUTF8("파일 오류 · 오름차순 Hz와 dB 두 열을 확인하세요."));
        if (role == Personal) { pending = std::move(c); personalName = file.getFileName(); }
        if (role == Published)
        {
            refs.push_back({std::move(pending),std::move(c)});
            pending.clear();
            names.push_back(personalName + " / " + file.getFileName());
        }
        if (role == Iem) { response = std::move(c); iemName = file.getFileName(); }
        update();
    }
    std::function<void(const spatial::SpatialPostEqSettings&)> onAccept;
    juce::TextButton pair, undo{juce::String::fromUTF8("마지막 취소")},
        target{juce::String::fromUTF8("③ Squiglink IEM 공개 측정 선택")},
        apply{juce::String::fromUTF8("역보정 생성 · 현재 EQ 교체")};
    juce::Label status;
    std::vector<juce::String> names;
    juce::String personalName, iemName;
    std::vector<iem::Reference> refs;
    iem::Curve pending, response;
    std::unique_ptr<juce::FileChooser> chooser;
};

void number (juce::Slider& slider, double lo, double hi, double step, const char* suffix = "")
{
    slider.setSliderStyle (juce::Slider::IncDecButtons);
    slider.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 90, 26);
    slider.setRange (lo, hi, step); slider.setTextValueSuffix (suffix);
    slider.setScrollWheelEnabled (false); ui::styleSliderTextBox (slider);
}
constexpr double smoothingValues[] { 1.0/48, 1.0/24, 1.0/12, 1.0/6, 1.0/3, 1.0 };
}

struct SpatialPostEqComponent::PreviewState
{
    struct Request { spatial::SpatialPostEqSettings settings; bool headphones=false; std::uint64_t generation=0; };
    std::atomic<bool> alive { true };
    std::atomic<std::uint64_t> generation { 0 };
    std::mutex mutex;
    std::optional<Request> pending;
    bool running=false;
};

struct SpatialPostEqComponent::SquigState
{
    std::atomic<bool> alive { true };
    std::atomic<std::uint64_t> generation { 0 };
    std::mutex mutex;
    std::function<void (const std::function<bool()>&)> pending;
    bool running = false;
};

SpatialPostEqComponent::SpatialPostEqComponent (spatial::SpatialPostEqSettings initial, bool isHeadphones,
    std::function<void(const spatial::SpatialPostEqSettings&)> onCommit, bool requireApply)
    : settings(std::move(initial)),headphones(isHeadphones),explicitApply(requireApply),commitCallback(std::move(onCommit)),
      previewState(std::make_shared<PreviewState>()),squigState(std::make_shared<SquigState>())
{
    waveChannelsVisible=settings.headphone.impulseFile.isNotEmpty()&&juce::File(settings.headphone.impulseFile).hasFileExtension("wav");
    referenceDetailsExpanded=settings.headphone.referencePairEnabled||settings.headphone.referenceSiteFile.isNotEmpty()
        ||settings.headphone.personalReferenceFile.isNotEmpty();
    title.setText (headphones?juce::String::fromUTF8("헤드폰 EQ"):juce::String::fromUTF8("공간 처리 후단 EQ"),juce::dontSendNotification);
    title.setComponentID("postEq.title");
    if(headphones)enabled.setButtonText(juce::String::fromUTF8("헤드폰 EQ 사용"));
    title.setFont (juce::FontOptions (26.f));
    explanation.setText (juce::String::fromUTF8("공간 처리 뒤에 적용됩니다. LFE / TR은 유지됩니다. EQ 변경은 자동으로 적용됩니다."),juce::dontSendNotification);
    if(explicitApply)explanation.setText(juce::String::fromUTF8("새 측정: 응답과 기준 방식을 선택한 뒤 적용하세요. 적용 전까지 재생은 유지됩니다."),juce::dontSendNotification);
    addAndMakeVisible(title);addAndMakeVisible(explanation);addAndMakeVisible(viewport);addAndMakeVisible(apply);addAndMakeVisible(close);
    viewport.setViewedComponent(&content,false); viewport.setScrollBarsShown(true,true);
    if(headphones)
    {
        presets=std::make_unique<HeadphonePresetControls>();content.addAndMakeVisible(*presets);
        content.addAndMakeVisible(bridgeButton);
        bridgeButton.setComponentID("postEq.multiHpIem");
        bridgeButton.setButtonText(juce::String::fromUTF8("다중 헤드폰 → IEM 역보정…"));
        ui::styleSecondaryButton(bridgeButton);
        bridgeButton.onClick = [this]
        {
            ui::StudioModal::show(*this, bridgeButton.getButtonText(),
                std::make_unique<IemBridgePanel>([safe=juce::Component::SafePointer<SpatialPostEqComponent>(this)](const auto& value)
                {
                    if (safe && !safe->accepted) safe->presets->selected(value);
                }));
        };
        presets->current=[this]{return settings;};presets->selected=[this](const auto& next){if(accepted)return;invalidateSquig();settings=next;restoreFrontalDraft();refreshControls();edited();};
        for(auto* item:std::initializer_list<juce::Component*>{&roleHelp,&playbackFile,&siteFile,&personalFile,&playbackImport,&siteImport,&personalImport})content.addAndMakeVisible(*item);
        for(auto* label:{&roleHelp,&playbackFile,&siteFile,&personalFile})label->setColour(juce::Label::textColourId,ui::textColour());
        roleHelp.setJustificationType(juce::Justification::topLeft);
        for(auto* button:{&playbackImport,&siteImport,&personalImport})ui::styleSecondaryButton(*button);
        playbackImport.onClick=[this]{responseRole.setSelectedId(1,juce::sendNotificationSync);};
        siteImport.onClick=[this]{responseRole.setSelectedId(2,juce::sendNotificationSync);};
        personalImport.onClick=[this]{responseRole.setSelectedId(3,juce::sendNotificationSync);chooseFile(4);};
    }
    for (auto* component : std::initializer_list<juce::Component*> { &squigLabel, &squigUrl, &squigFetch, &squigSelection, &squigResponse, &squigTarget, &squigCancel, &squigStatus })
    { content.addAndMakeVisible (*component); component->setVisible (headphones); }
    squigLabel.setColour (juce::Label::textColourId, ui::textColour());
    squigStatus.setColour (juce::Label::textColourId, ui::textColour());
    squigStatus.setFont (juce::FontOptions (16.0f));
    squigStatus.setJustificationType (juce::Justification::topLeft);
    squigUrl.setTextToShowWhenEmpty ("https://earphonesarchive.squig.link/?share=...", ui::textColour());
    squigUrl.setTooltip (juce::String::fromUTF8("Squiglink 공유 URL을 붙여넣으세요. 목록 조회는 EQ를 변경하지 않습니다. 그래프 표시 보상·목표 기울기를 제외한 원본 측정을 가져옵니다."));
    squigTarget.setTooltip ("Import this target's shape as relative dB: subtract its median level over the current Low/High correction range. Graph tilt and compensation are not applied.");
    squigUrl.onTextChange = [this] { invalidateSquig(); squigCatalog.reset(); squigSelection.clear (juce::dontSendNotification); updateSquigControls(); };
    squigFetch.onClick = [this] { fetchSquigLink(); };
    squigUrl.onReturnKey = [this] { if (! squigBusy) fetchSquigLink(); };
    squigSelection.onChange = [this] { invalidateSquig(); updateSquigControls(); };
    squigResponse.onClick = [this] { importSquigSelection (false); };
    squigTarget.onClick = [this] { importSquigSelection (true); };
    squigCancel.onClick = [this] { invalidateSquig(); squigStatus.setText (juce::String::fromUTF8("다운로드 취소됨 · 기존 EQ 유지."), juce::dontSendNotification); };
    squigStatus.setText (juce::String::fromUTF8("링크 목록을 가져온 뒤 측정 또는 목표를 선택하세요. 원본 곡선을 사용하며 그래프 기울기·보상은 가져오지 않습니다."), juce::dontSendNotification);
    updateSquigControls();
    ChannelDspConfig manual;
    const auto selectedBank = settings.linked ? 0u : 1u;
    manual.gainDb = settings.manual[selectedBank].gainDb;
    manual.peqBands = settings.manual[selectedBank].bands;
    manualEditor = std::make_unique<PeqEditorComponent> (manual, false, juce::File {},
        [this] (const ChannelDspConfig& next)
        {
            if (updating) return;
            auto& destination = settings.manual[(size_t) bankIndex()];
            destination.gainDb = next.gainDb;
            destination.bands = next.peqBands;
            resized();
            edited();
        });
    manualEditor->setComponentID ("postEq.manualEditor");
    manualEditor->setFixedCorrection ({});
    content.addAndMakeVisible (*manualEditor);
    for(auto* component:std::initializer_list<juce::Component*> { &enabled,&mode,&bank,&bankLabel,&advanced,&advancedSummary,&inverseEnabled,&impulse,&targetFile,&transferFile,&clearImpulse,&clearTarget,&clearTransfer,&impulseLabel,&targetLabel,&transferLabel,&leftChannel,&rightChannel,&leftLabel,&rightLabel,&low,&high,&boost,&cut,&lowLabel,&highLabel,&boostLabel,&cutLabel,&smoothing,&smoothingLabel,&maximumBands,&maximumBandsLabel,&referenceNote,&status }) content.addAndMakeVisible(*component);
    for(auto* label:std::initializer_list<juce::Label*> { &explanation,&bankLabel,&advancedSummary,&impulseLabel,&targetLabel,&transferLabel,&leftLabel,&rightLabel,&lowLabel,&highLabel,&boostLabel,&cutLabel,&smoothingLabel,&maximumBandsLabel,&referenceNote,&status })
    { label->setColour(juce::Label::textColourId,ui::textColour());label->setFont(juce::FontOptions(16.0f)); }
    referenceNote.setJustificationType(juce::Justification::topLeft);status.setJustificationType(juce::Justification::topLeft);
    referenceNote.setText(juce::String::fromUTF8("기존 곡선은 유지됩니다. 목표 파일은 상대 dB이며 명시한 기존 전달 응답은 역보정 전에 더합니다. 사이트→개인 변환은 위의 기준 측정 두 개를 사용하세요. 사이트 목표와 개인 영역 응답을 섞지 마세요."),juce::dontSendNotification);
    mode.addItem(juce::String::fromUTF8("좌·우 공통"),1);mode.addItem(juce::String::fromUTF8("좌·우 개별"),2);
    mode.setTooltip(juce::String::fromUTF8("자동 보정과 수동 EQ에 모두 적용됩니다. 공통은 측정 좌·우 평균을 사용하고 개별은 귀 사이 차이를 유지합니다. 모든 수동 뱅크는 저장됩니다."));
    bank.addItem(juce::String::fromUTF8("공통 / 정중선"),1);bank.addItem(juce::String::fromUTF8("왼쪽"),2);bank.addItem(juce::String::fromUTF8("오른쪽"),3);
    bank.setTooltip(juce::String::fromUTF8("공통 모드는 공통 뱅크를 사용합니다. 개별 모드는 왼쪽·오른쪽을 사용하며 정중선 스피커는 공통을 사용합니다. 모든 뱅크는 유지됩니다."));
    inverseEnabled.setTooltip(headphones?juce::String::fromUTF8("헤드폰 EQ도 켜야 합니다. 자동 역보정 밴드가 수동 EQ에 추가됩니다.")
        :juce::String::fromUTF8("후단 EQ도 켜야 합니다. 자동 밴드가 수동 EQ에 추가됩니다."));
    leftChannel.setTooltip(juce::String::fromUTF8("WAV 채널은 0부터 셉니다. 0은 첫 번째 채널입니다."));
    rightChannel.setTooltip(juce::String::fromUTF8("WAV 채널은 0부터 셉니다. 1은 두 번째 채널입니다."));
    for(const auto* text:{"1/48 옥타브","1/24 옥타브","1/12 옥타브","1/6 옥타브","1/3 옥타브","1 옥타브"})smoothing.addItem(juce::String::fromUTF8(text),smoothing.getNumItems()+1);
    number(leftChannel,0,63,1);number(rightChannel,0,63,1);number(low,10,21600,1);number(high,10,21600,1);
    number(boost,0,12,.1," dB");number(cut,0,36,.1," dB");number(maximumBands,1,24,1);
    const auto identify=[](juce::Component& c,const char* id){c.setComponentID(id);};
    identify(enabled,"postEq.enabled");identify(mode,"postEq.mode");identify(bank,"postEq.bank");identify(inverseEnabled,"postEq.inverse");identify(apply,"postEq.apply");identify(close,"postEq.cancel");identify(impulse,"postEq.impulse");identify(targetFile,"postEq.target");identify(transferFile,"postEq.transfer");identify(leftChannel,"postEq.leftChannel");identify(rightChannel,"postEq.rightChannel");identify(low,"postEq.low");identify(high,"postEq.high");identify(boost,"postEq.boost");identify(cut,"postEq.cut");identify(smoothing,"postEq.smoothing");identify(maximumBands,"postEq.maxBands");
    identify (squigUrl, "postEq.squigUrl"); identify (squigFetch, "postEq.squigFetch"); identify (squigSelection, "postEq.squigSelection");
    identify (squigResponse, "postEq.squigResponse"); identify (squigTarget, "postEq.squigTarget"); identify (squigCancel, "postEq.squigCancel"); identify (squigStatus, "postEq.squigStatus");
    identify (advanced, "postEq.advanced"); identify (advancedSummary, "postEq.advancedSummary");
    for(auto* c:std::initializer_list<juce::Component*>{&frontalImport,&frontalHeadphoneImport,&frontalGenerate,&frontalDisable,&frontalCancelImport,&ordinaryStereoInput,&frontalHelp,&frontalStatus})
    {content.addAndMakeVisible(*c);c->setVisible(headphones);}
    for(auto* button:{&frontalImport,&frontalHeadphoneImport,&frontalGenerate,&frontalDisable,&frontalCancelImport})ui::styleSecondaryButton(*button);
    for(auto* label:{&frontalHelp,&frontalStatus}){label->setColour(juce::Label::textColourId,ui::textColour());label->setJustificationType(juce::Justification::topLeft);}
    frontalHelp.setText(juce::String::fromUTF8("Personal frontal reference — ordinary stereo with Spatial Bypass only. Import matching acoustic ear-probe measurements of a flat frontal source and your headphones. BRIR/HRTF playback is not supported. Your source declaration does not verify the incoming audio."),juce::dontSendNotification);
    identify(frontalImport,"postEq.frontalImport");identify(frontalHeadphoneImport,"postEq.frontalHeadphoneImport");identify(frontalGenerate,"postEq.frontalGenerate");
    identify(frontalDisable,"postEq.frontalDisable");identify(frontalCancelImport,"postEq.frontalCancel");identify(ordinaryStereoInput,"postEq.ordinaryStereo");identify(frontalStatus,"postEq.frontalStatus");
    frontalImport.onClick=[this]{chooseFrontalMeasurement(true);};frontalHeadphoneImport.onClick=[this]{chooseFrontalMeasurement(false);};
    frontalGenerate.onClick=[this]{generateFrontalReference();};
    frontalDisable.onClick=[this]{settings.headphone.frontalReferenceEnabled=false;frontalApplyPending=true;pendingLiveCommit=false;refreshControls();edited();};
    frontalCancelImport.onClick=[this]{invalidateSquig();refreshControls();frontalStatus.setText(juce::String::fromUTF8("가져오기 취소됨 · 이전 측정 선택 유지."),juce::dontSendNotification);};
    ordinaryStereoInput.onClick=[this]{if(settings.headphone.frontalReferenceEnabled){settings.headphone.ordinaryStereoInputConfirmed=ordinaryStereoInput.getToggleState();edited();}};
    restoreFrontalDraft();
    for(auto* c:std::initializer_list<juce::Component*>{&responseSource,&responseRole,&sourceLabel,&roleLabel,&policySummary,&managedPolicy,&conservativeTreble,&referencePair,&pairSummary,&identityLabel,&siteLabel,&referenceIdentity,&referenceSite})content.addAndMakeVisible(*c);
    for(auto* c:std::initializer_list<juce::Label*>{&sourceLabel,&roleLabel,&policySummary,&pairSummary,&identityLabel,&siteLabel})
    {c->setColour(juce::Label::textColourId,ui::textColour());c->setFont(juce::FontOptions(16.0f));}
    policySummary.setJustificationType(juce::Justification::topLeft);pairSummary.setJustificationType(juce::Justification::topLeft);
    responseSource.addItem("File",1);responseSource.addItem("Squiglink",2);responseSource.setSelectedId(1,juce::dontSendNotification);
    responseRole.addItem(juce::String::fromUTF8("재생 헤드폰 / IEM"),1);responseRole.addItem(juce::String::fromUTF8("기준 헤드폰 · 같은 측정 사이트"),2);responseRole.addItem(juce::String::fromUTF8("동일 기준 헤드폰 · 내 측정"),3);responseRole.setSelectedId(1,juce::dontSendNotification);
    identify(responseSource,"postEq.responseSource");identify(responseRole,"postEq.responseRole");identify(managedPolicy,"postEq.managedPolicy");
    identify(conservativeTreble,"postEq.conservativeTreble");identify(referencePair,"postEq.referencePair");identify(referenceIdentity,"postEq.referenceIdentity");identify(referenceSite,"postEq.referenceSite");identify(policySummary,"postEq.policySummary");identify(pairSummary,"postEq.pairSummary");
    responseSource.onChange=[this]{if(updating)return;invalidateSquig();refreshControls();};
    responseRole.onChange=[this]{if(updating)return;invalidateSquig();if(responseKind()!=0)referenceDetailsExpanded=true;if(responseKind()==4)responseSource.setSelectedId(1,juce::dontSendNotification);refreshControls();};
    content.addAndMakeVisible(referenceDetails);identify(referenceDetails,"postEq.referenceDetails");ui::styleSecondaryButton(referenceDetails);
    referenceDetails.onClick=[this]{referenceDetailsExpanded=!referenceDetailsExpanded;refreshControls();};
    referenceIdentity.setTextToShowWhenEmpty(juce::String::fromUTF8("두 기준 측정에 공통으로 사용한 정확한 모델 / 세부형"),ui::textColour());
    referenceSite.setTextToShowWhenEmpty(juce::String::fromUTF8("IEM·기준 사이트 측정에 공통으로 사용한 사이트 / 장비"),ui::textColour());
    const auto identityChanged=[this]{if(updating)return;auto& h=settings.headphone;
        if(h.referenceIdentity==referenceIdentity.getText()&&h.referenceSite==referenceSite.getText())return;
        h.referenceIdentity=referenceIdentity.getText();h.referenceSite=referenceSite.getText();refreshControls();edited();};
    referenceIdentity.onFocusLost=identityChanged;referenceIdentity.onReturnKey=identityChanged;
    referenceSite.onFocusLost=identityChanged;referenceSite.onReturnKey=identityChanged;
    referencePair.onClick=[this]{settings.headphone.referencePairEnabled=referencePair.getToggleState();refreshControls();edited();};
    managedPolicy.setTooltip("Explicitly apply bounded automatic correction and the selected treble policy. Saved legacy limits remain stored; opening this page does not change them.");
    managedPolicy.onClick=[this]{settings.headphone.managedPolicy=true;settings.headphone.conservativeTreble=conservativeTreble.getToggleState();refreshControls();edited();};
    conservativeTreble.setTooltip("Keep automatic correction through 20 kHz, with Gaussian smoothing widening from 4 to 8 kHz to at least 2/3 octave (1/3 octave when off). Wider design smoothing is retained. Manual EQ is unchanged.");
    conservativeTreble.onClick=[this]{if(settings.headphone.managedPolicy){settings.headphone.conservativeTreble=conservativeTreble.getToggleState();refreshControls();edited();}};
    ui::styleSecondaryButton(managedPolicy);
    advanced.onClick = [this] { refreshControls(); };
    enabled.onClick=[this]{settings.enabled=enabled.getToggleState();refreshControls();edited();};
    mode.onChange=[this]{if(updating)return;settings.linked=mode.getSelectedId()==1;bank.setSelectedId(settings.linked?1:2,juce::dontSendNotification);refreshControls();edited();};
    bank.onChange=[this]{if(!updating){refreshControls();updatePreviewPlot();}};
    inverseEnabled.onClick=[this]{settings.headphone.enabled=inverseEnabled.getToggleState();refreshControls();edited();};
    leftChannel.onValueChange=[this]{if(!updating){settings.headphone.leftChannel=(int)leftChannel.getValue();edited();}};
    rightChannel.onValueChange=[this]{if(!updating){settings.headphone.rightChannel=(int)rightChannel.getValue();edited();}};
    low.onValueChange=[this]{if(!updating){settings.headphone.lowHz=low.getValue();edited();}};
    high.onValueChange=[this]{if(!updating){settings.headphone.highHz=high.getValue();edited();}};
    boost.onValueChange=[this]{if(!updating){settings.headphone.maximumBoostDb=boost.getValue();edited();}};
    cut.onValueChange=[this]{if(!updating){settings.headphone.maximumCutDb=cut.getValue();edited();}};
    maximumBands.onValueChange=[this]{if(!updating){settings.headphone.maximumBands=(int)maximumBands.getValue();edited();}};
    smoothing.onChange=[this]{if(!updating){settings.headphone.smoothingOctaves=smoothingValues[juce::jlimit(0,5,smoothing.getSelectedId()-1)];edited();}};
    impulse.onClick=[this]{chooseFile(responseKind());};targetFile.onClick=[this]{chooseFile(1);};transferFile.onClick=[this]{chooseFile(2);};
    clearImpulse.onClick=[this]{invalidateSquig();auto& h=settings.headphone;(responseKind()==3?h.referenceSiteFile:responseKind()==4?h.personalReferenceFile:h.impulseFile).clear();refreshControls();edited();};clearTarget.onClick=[this]{invalidateSquig();settings.headphone.targetCurveFile.clear();refreshControls();edited();};clearTransfer.onClick=[this]{invalidateSquig();settings.headphone.transferCurveFile.clear();refreshControls();edited();};
    apply.setButtonText (explicitApply ? juce::String::fromUTF8("적용") : juce::String::fromUTF8("닫기"));
    close.setVisible (explicitApply);
    if(explicitApply)advanced.setToggleState(true,juce::dontSendNotification);
    apply.onClick=[this]{accept();};close.onClick=[this]{cancel();};
    discardPending.setComponentID("postEq.discardPending");
    ui::styleSecondaryButton(discardPending);addChildComponent(discardPending);
    discardPending.onClick=[this]
    {
        if(!hasPendingLiveEdits())return;
        pendingLiveCommit=false;cancel(); // Discard only the uncommitted ordinary live change.
    };
    for(auto* button:{&impulse,&targetFile,&transferFile,&clearImpulse,&clearTarget,&clearTransfer,&apply,&close})ui::styleSecondaryButton (*button);
    for (auto* button : { &squigFetch, &squigResponse, &squigTarget, &squigCancel }) ui::styleSecondaryButton (*button);
    for (auto* button : { &clearImpulse, &clearTarget, &clearTransfer }) ui::styleDangerButton (*button);
    bank.setSelectedId(settings.linked?1:2,juce::dontSendNotification);refreshControls();ui::applyThemeRecursively(*this);setSize(960,960);edited();
    liveCommitReady = !explicitApply;
}

SpatialPostEqComponent::~SpatialPostEqComponent()
{
    squigState->alive = false; invalidateSquig();
    stopTimer();previewState->alive=false;++previewState->generation;
    const std::lock_guard<std::mutex> lock(previewState->mutex);previewState->pending.reset();
}
int SpatialPostEqComponent::bankIndex()const noexcept{return settings.linked?0:juce::jlimit(0,2,bank.getSelectedId()-1);}
void SpatialPostEqComponent::refreshControls()
{
    const juce::ScopedValueSetter<bool> guard(updating,true);
    enabled.setToggleState(settings.enabled,juce::dontSendNotification);mode.setSelectedId(settings.linked?1:2,juce::dontSendNotification);
    if(settings.linked)bank.setSelectedId(1,juce::dontSendNotification);bank.setEnabled(!settings.linked);
    ChannelDspConfig manual; manual.gainDb = settings.manual[(size_t) bankIndex()].gainDb;
    manual.peqBands = settings.manual[(size_t) bankIndex()].bands;
    manualEditor->setConfig (manual);
    const auto& h=settings.headphone;inverseEnabled.setToggleState(h.enabled,juce::dontSendNotification);
    leftChannel.setValue(h.leftChannel,juce::dontSendNotification);rightChannel.setValue(h.rightChannel,juce::dontSendNotification);
    low.setValue(h.lowHz,juce::dontSendNotification);high.setValue(h.highHz,juce::dontSendNotification);boost.setValue(h.maximumBoostDb,juce::dontSendNotification);cut.setValue(h.maximumCutDb,juce::dontSendNotification);maximumBands.setValue(h.maximumBands,juce::dontSendNotification);
    int best=0;for(int i=1;i<6;++i)if(std::abs(smoothingValues[i]-h.smoothingOctaves)<std::abs(smoothingValues[best]-h.smoothingOctaves))best=i;
    smoothing.setSelectedId(best+1,juce::dontSendNotification);
    const auto fileLabel=[](juce::Label& label,const juce::String& path,const juce::String& absent){label.setText(path.isEmpty()?juce::String(absent):juce::File(path).getFileName(),juce::dontSendNotification);label.setTooltip(path);};
    const bool csv=juce::File::isAbsolutePath(h.impulseFile)&&juce::File(h.impulseFile).hasFileExtension("csv;txt");
    const bool inverseActive = settings.enabled && h.enabled;
    leftChannel.setEnabled(inverseActive && !csv);rightChannel.setEnabled(inverseActive && !csv);
    impulse.setTooltip("WAV: selected ear channels. CSV/TXT: frequencyHz,leftDb[,rightDb]; no phase column. Mono dB is shared by both ears. Final IIR correction remains separate from BRIR.");
    fileLabel(impulseLabel,h.impulseFile,juce::String::fromUTF8("헤드폰 WAV / 크기 응답 CSV 없음"));fileLabel(targetLabel,h.targetCurveFile,juce::String::fromUTF8("평탄 목표 (대응 기준만)"));fileLabel(transferLabel,h.transferCurveFile,juce::String::fromUTF8("기준 변환 없음"));
    for(auto* c:std::initializer_list<juce::Component*>{&inverseEnabled,&impulse,&targetFile,&transferFile,&clearImpulse,&clearTarget,&clearTransfer,&impulseLabel,&targetLabel,&transferLabel,&leftChannel,&rightChannel,&leftLabel,&rightLabel,&low,&high,&boost,&cut,&lowLabel,&highLabel,&boostLabel,&cutLabel,&smoothing,&smoothingLabel,&maximumBands,&maximumBandsLabel,&referenceNote})c->setVisible(headphones);
    const bool showAdvanced = headphones && advanced.getToggleState();
    for (auto* c : std::initializer_list<juce::Component*> { &targetFile, &targetLabel, &clearTarget,
        &transferFile, &transferLabel, &clearTransfer, &referenceNote, &squigTarget })
        c->setVisible (showAdvanced);
    advanced.setVisible (headphones); advancedSummary.setVisible (headphones);
    juce::String summary;
    if (h.targetCurveFile.isNotEmpty()) summary += "Target: " + juce::File (h.targetCurveFile).getFileName();
    if (h.transferCurveFile.isNotEmpty()) summary += (summary.isEmpty() ? "" : " | ")
        + juce::String ("Reference: ") + juce::File (h.transferCurveFile).getFileName();
    advancedSummary.setText (summary.isEmpty() ? juce::String::fromUTF8("선택 목표·기준 변환 없음.")
        : (inverseActive ? "Configured: " : "Retained (inverse bypassed): ") + summary, juce::dontSendNotification);
    advancedSummary.setTooltip (summary);
    for (auto* c : std::initializer_list<juce::Component*> { &impulse, &targetFile, &transferFile,
        &clearImpulse, &clearTarget, &clearTransfer, &low, &high, &boost, &cut, &smoothing, &maximumBands })
        c->setEnabled (inverseActive);
    inverseEnabled.setEnabled (settings.enabled);
    referenceIdentity.setText(h.referenceIdentity,false);referenceSite.setText(h.referenceSite,false);
    referencePair.setToggleState(h.referencePairEnabled,juce::dontSendNotification);
    conservativeTreble.setToggleState(h.conservativeTreble,juce::dontSendNotification);
    const bool pairReady=h.impulseFile.isNotEmpty()&&h.referenceSiteFile.isNotEmpty()&&h.personalReferenceFile.isNotEmpty()
        &&h.referenceIdentity.trim().isNotEmpty()&&h.referenceSite.trim().isNotEmpty()&&h.targetCurveFile.isEmpty()&&h.transferCurveFile.isEmpty();
    referencePair.setEnabled(inverseActive&&(h.referencePairEnabled||pairReady));
    pairSummary.setText(juce::String::fromUTF8("재생 응답: ")+(h.impulseFile.isEmpty()?juce::String(juce::String::fromUTF8("미제공")):juce::File(h.impulseFile).getFileName())+juce::String::fromUTF8("\n사이트 기준: ")+(h.referenceSiteFile.isEmpty()?juce::String(juce::String::fromUTF8("미제공")):juce::File(h.referenceSiteFile).getFileName())
        +juce::String::fromUTF8(" | 내 기준: ")+(h.personalReferenceFile.isEmpty()?juce::String(juce::String::fromUTF8("미제공")):juce::File(h.personalReferenceFile).getFileName())
        +"\n"+(h.referencePairEnabled?juce::String::fromUTF8("추정값 = 사이트 IEM + 내 기준 - 사이트 기준. 공통 레벨 하나로 좌·우 차이를 유지합니다.")
            :pairReady?juce::String::fromUTF8("기준 쌍 준비 완료. 모델·측정 구성이 일치할 때 켜세요.")
            :juce::String::fromUTF8("선택 사항: 기준 측정 두 개를 가져오고 동일 모델·세부형과 공통 사이트 구성을 명시하세요. 켜기 전에 기존 목표·전달 응답을 해제하세요.")),juce::dontSendNotification);
    policySummary.setText(h.managedPolicy?juce::String::fromUTF8("자동 보정은 20 kHz까지 적용됩니다. 고역은 더 강하게 평활화합니다. 고역 평활화 강화는 보정 강도를 줄이지 않고 평활화 폭을 넓힙니다.")
        :juce::String::fromUTF8("기존 보정 설정이 유지됩니다. 새 보정 방식을 사용하려면 ‘자동 설정 사용’을 선택하세요."),juce::dontSendNotification);
    managedPolicy.setButtonText(juce::String::fromUTF8("자동 설정 사용"));managedPolicy.setEnabled(inverseActive);conservativeTreble.setEnabled(inverseActive&&h.managedPolicy);
    referenceIdentity.setEnabled(inverseActive);referenceSite.setEnabled(inverseActive);responseSource.setItemEnabled(2,responseKind()!=4);
    const bool squigVisible=headphones&&responseSource.getSelectedId()==2&&responseKind()!=4;
    for(auto* c:std::initializer_list<juce::Component*>{&squigLabel,&squigUrl,&squigFetch,&squigSelection,&squigResponse,&squigCancel,&squigStatus})c->setVisible(squigVisible);
    squigLabel.setVisible(false);
    squigTarget.setVisible(squigVisible&&showAdvanced&&!h.referencePairEnabled&&responseKind()==0);
    impulse.setVisible(headphones&&!squigVisible);impulse.setButtonText(juce::String::fromUTF8("응답 파일 선택..."));
    fileLabel(impulseLabel,responseKind()==3?h.referenceSiteFile:responseKind()==4?h.personalReferenceFile:h.impulseFile,juce::String::fromUTF8("이 용도의 응답 미선택"));
    for(auto* c:std::initializer_list<juce::Component*>{&responseSource,&responseRole,&sourceLabel,&roleLabel,&policySummary,&managedPolicy,&conservativeTreble,&referencePair,&pairSummary,&identityLabel,&siteLabel,&referenceIdentity,&referenceSite})c->setVisible(headphones);
    responseRole.setVisible(false);
    roleLabel.setText(responseKind()==3?juce::String::fromUTF8("사이트의 기준 헤드폰 가져오는 중"):responseKind()==4?juce::String::fromUTF8("동일 기준의 내 측정 가져오는 중"):juce::String::fromUTF8("재생 헤드폰 / IEM 가져오는 중"),juce::dontSendNotification);
    roleHelp.setText(juce::String::fromUTF8("일반 보정은 재생 헤드폰 / IEM 응답을 가져오세요. 아래의 선택 기준 파일 두 개는 같은 기준 헤드폰에 대한 사이트·개인 측정으로 개인 IEM 응답을 추정합니다."),juce::dontSendNotification);
    fileLabel(playbackFile,h.impulseFile,juce::String::fromUTF8("재생 응답 없음"));fileLabel(siteFile,h.referenceSiteFile,juce::String::fromUTF8("사이트 기준 없음"));fileLabel(personalFile,h.personalReferenceFile,juce::String::fromUTF8("개인 기준 없음"));
    for(auto* c:std::initializer_list<juce::Component*>{&siteFile,&personalFile,&siteImport,&personalImport})c->setVisible(headphones&&referenceDetailsExpanded);
    referenceDetails.setVisible(headphones);referenceDetails.setButtonText(referenceDetailsExpanded?juce::String::fromUTF8("개인 기준 측정 접기"):juce::String::fromUTF8("개인 IEM 기준 (선택)..."));
    for(auto* c:std::initializer_list<juce::Component*>{&pairSummary,&identityLabel,&siteLabel,&referenceIdentity,&referenceSite})c->setVisible(headphones&&referenceDetailsExpanded);
    managedPolicy.setVisible(headphones&&!h.managedPolicy);
    for(auto* c:std::initializer_list<juce::Component*>{&low,&high,&boost,&cut,&lowLabel,&highLabel,&boostLabel,&cutLabel,&maximumBands,&maximumBandsLabel})c->setVisible(false);
    for(auto* c:std::initializer_list<juce::Component*>{&leftChannel,&rightChannel,&leftLabel,&rightLabel})c->setVisible(headphones&&responseKind()==0&&waveChannelsVisible&&!csv);
    updateSquigControls();resized();
    mode.setEnabled(!h.frontalReferenceEnabled);
    frontalDisable.setEnabled(h.frontalReferenceEnabled);
    frontalGenerate.setEnabled(frontalDraft.has_value()&&frontalHeadphoneDraft.has_value()&&!squigBusy);
    if(frontalDraft||frontalHeadphoneDraft)
        frontalStatus.setText("Frontal: "+(frontalDraft?frontalDraft->measurementId:juce::String("not selected"))+" | Headphone: "+(frontalHeadphoneDraft?frontalHeadphoneDraft->measurementId:juce::String("not selected"))
            +"\n"+(frontalDraft?"Listener: "+frontalDraft->listenerId+" | Evidence: "+frontalDraft->evidence:juce::String{})
            +"\nMagnitude shape only; one common level per pair retains L/R differences. Generation uses separate manual banks; all banks stay saved.",juce::dontSendNotification);
    else frontalStatus.setText(juce::String::fromUTF8("기준 JSON 측정 두 개를 선택하세요. 가져오기는 초안만 준비합니다. 생성·적용은 직접 실행해야 합니다. 합성 데이터는 개인 실측 근거가 아닙니다."),juce::dontSendNotification);
}
void SpatialPostEqComponent::edited()
{
    if(settings.headphone.frontalReferenceEnabled)frontalApplyPending=true;
    if(frontalApplyPending){pendingLiveCommit=false;apply.setButtonText(juce::String::fromUTF8("적용"));apply.setEnabled(false);close.setVisible(true);resized();}
    ++previewState->generation;
    // Discard the previous generation immediately. Bank changes while the new
    // design is pending must not label its old inverse as the current draft.
    preview.reset();
    updatePreviewPlot();
    if (liveCommitReady&&!frontalApplyPending) pendingLiveCommit = true;
    status.setText(frontalApplyPending?juce::String::fromUTF8("개인 기준 초안 대기 중. 적용 전까지 재생은 유지되며 지원 소스 경로가 필요합니다."):explicitApply?juce::String::fromUTF8("미리 보기 대기 중. 측정 방식에 맞는 목표를 선택하세요. 적용하면 이 보정이 설치됩니다.")
        :settings.enabled?juce::String::fromUTF8("미리 보기 대기 중. 최신 EQ 변경은 자동 적용됩니다.")
        :headphones?juce::String::fromUTF8("헤드폰 EQ 우회 중. 헤드폰 EQ를 켜면 수동 밴드·역보정을 들을 수 있습니다. 편집 초안은 유지됩니다.")
        :juce::String::fromUTF8("후단 EQ 우회 중. 후단 EQ를 켜면 수동 밴드를 들을 수 있습니다. 편집 초안은 유지됩니다."),juce::dontSendNotification);
    startTimer(200);
}
void SpatialPostEqComponent::timerCallback()
{
    stopTimer();
    if (hasPendingLiveEdits())
    {
        const juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
        juce::String error;
        if(!flushPendingLiveEdits(error)||!safe)return;
    }
    const auto state=previewState;const auto id=state->generation.load();
    bool start=false;{const std::lock_guard<std::mutex> lock(state->mutex);state->pending=PreviewState::Request{settings,headphones,id};if(!state->running){state->running=true;start=true;}}
    if(!start)return;
    juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
    try
    {
        std::thread([state,safe]
        {
            for(;;)
            {
                std::optional<PreviewState::Request> request;
                {const std::lock_guard<std::mutex> lock(state->mutex);if(!state->alive||!state->pending){state->running=false;return;}request=std::move(state->pending);state->pending.reset();}
                const auto cancelled=[state,id=request->generation]{return !state->alive||state->generation.load()!=id;};
                auto result=std::make_shared<spatial::SpatialPostEqDesign>();
                try{*result=spatial::designSpatialPostEq(request->settings,request->headphones,cancelled,spatial::PostEqSourceContext::offlineFrontalStereoAuthoring);}
                catch(const std::exception& e){result->error=e.what();}catch(...){result->error="Unexpected preview error.";}
                if(!cancelled())juce::MessageManager::callAsync([safe,state,id=request->generation,result]
                {
                    if(!state->alive||state->generation.load()!=id||!safe)return;
                    safe->preview=result;safe->updatePreviewPlot();
                    if(safe->frontalApplyPending)safe->apply.setEnabled(result->error.isEmpty());
                    safe->status.setText(result->error.isNotEmpty()?"Preview: "+result->error
                        :(safe->settings.enabled?result->report:juce::String(safe->headphones?juce::String::fromUTF8("헤드폰 EQ 우회 중. "):juce::String::fromUTF8("후단 EQ 우회 중. "))+result->report),juce::dontSendNotification);
                });
            }
        }).detach();
    }
    catch(...)
    {
        const std::lock_guard<std::mutex> lock(state->mutex);
        state->running=false;state->pending.reset();
        status.setText(juce::String::fromUTF8("미리 보기 작업을 시작할 수 없습니다."),juce::dontSendNotification);
        manualEditor->setPreviewNotice (juce::String::fromUTF8("미리 보기를 사용할 수 없습니다. 현재 적용된 응답이 아닙니다."));
    }
}
void SpatialPostEqComponent::updatePreviewPlot()
{
    manualEditor->setFixedCorrection (preview && preview->error.isEmpty()
        && settings.enabled && headphones && settings.headphone.enabled
            ? preview->automaticBands[(size_t) bankIndex()] : std::vector<PeqBandConfig> {});
    manualEditor->setPreviewNotice (preview && preview->error.isNotEmpty()
        ? "Preview failed; see details below. Not the installed response."
        : ! preview ? "Updating draft; generated correction pending."
        : ! settings.enabled ? juce::String::fromUTF8("EQ 우회 중. 편집 가능한 초안입니다.")
        : headphones && settings.headphone.enabled
            ? "Manual + inverse + gain. Not the installed response."
            : "Manual EQ + gain. Not the installed response.");
}
void SpatialPostEqComponent::invalidateSquig()
{
    ++squigState->generation;
    { const std::lock_guard<std::mutex> lock (squigState->mutex); squigState->pending = {}; }
    squigBusy = false;
    updateSquigControls();
}
void SpatialPostEqComponent::updateSquigControls()
{
    const auto selected = squigSelection.getSelectedId() - 1;
    const bool valid = squigCatalog && juce::isPositiveAndBelow (selected, (int) squigCatalog->items.size());
    const bool target = valid && squigCatalog->items[(size_t) selected].target;
    squigFetch.setEnabled (! accepted && ! squigBusy && squigUrl.getText().trim().isNotEmpty());
    squigResponse.setEnabled (! accepted && ! squigBusy && valid && ! target && responseKind()!=4);
    squigTarget.setEnabled (! accepted && ! squigBusy && valid && target && !settings.headphone.referencePairEnabled && responseKind()==0);
    squigCancel.setEnabled (squigBusy);
}
void SpatialPostEqComponent::queueSquigWork (std::function<void (const std::function<bool()>&)> work)
{
    const auto state = squigState;
    const auto generation = state->generation.load();
    bool start = false;
    {
        const std::lock_guard<std::mutex> lock (state->mutex);
        state->pending = [state, generation, work = std::move (work)] (const auto&)
        { const auto cancel = [state, generation] { return ! state->alive || state->generation.load() != generation; }; work (cancel); };
        if (! state->running) { state->running = true; start = true; }
    }
    if (! start) return;
    try
    {
        std::thread ([state]
        {
            for (;;)
            {
                std::function<void (const std::function<bool()>&)> next;
                { const std::lock_guard<std::mutex> lock (state->mutex);
                  if (! state->alive || ! state->pending) { state->pending = {}; state->running = false; return; }
                  next = std::move (state->pending); state->pending = {}; }
                next ({});
            }
        }).detach();
    }
    catch (...)
    {
        { const std::lock_guard<std::mutex> lock (state->mutex); state->pending = {}; state->running = false; }
        squigBusy = false; updateSquigControls();
        squigStatus.setText (juce::String::fromUTF8("Squiglink 다운로드를 시작할 수 없습니다."), juce::dontSendNotification);
    }
}
void SpatialPostEqComponent::fetchSquigLink()
{
    if (! headphones || accepted) return;
    invalidateSquig(); squigCatalog.reset(); squigSelection.clear (juce::dontSendNotification);
    squigBusy = true; updateSquigControls();
    squigStatus.setText (juce::String::fromUTF8("공유 곡선 목록 가져오는 중..."), juce::dontSendNotification);
    const auto link = squigUrl.getText();
    const auto state = squigState; const auto generation = state->generation.load();
    const juce::Component::SafePointer<SpatialPostEqComponent> safe (this);
    queueSquigWork ([state, generation, safe, link] (const auto& cancel)
    {
        auto catalog = std::make_shared<spatial::squig::Catalog>();
        try { *catalog = spatial::squig::catalogue (link, cancel); }
        catch (...) { catalog->error = "Unable to read the Squiglink curve list."; }
        if (cancel()) return;
        juce::MessageManager::callAsync ([state, generation, safe, catalog]
        { if (state->alive && state->generation.load() == generation && safe) safe->installSquigCatalog (catalog, generation); });
    });
}
void SpatialPostEqComponent::installSquigCatalog (std::shared_ptr<const spatial::squig::Catalog> catalog, std::uint64_t generation)
{
    if (accepted || squigState->generation.load() != generation) return;
    squigBusy = false; squigCatalog = std::move (catalog); squigSelection.clear (juce::dontSendNotification);
    if (*squigCatalog)
    {
        int initial = 1;
        for (size_t i = 0; i < squigCatalog->items.size(); ++i)
        {
            const auto& item = squigCatalog->items[i];
            squigSelection.addItem (item.name + (item.target ? " [Target]" : " [Response]"), (int) i + 1);
            if (initial == 1 && squigCatalog->items[0].target && ! item.target) initial = (int) i + 1;
        }
        squigSelection.setSelectedId (initial, juce::dontSendNotification);
        squigStatus.setText ("Choose a response or target, then import it. Source curves are used; displayed target tilt / compensation is not included.", juce::dontSendNotification);
    }
    else squigStatus.setText (squigCatalog->error, juce::dontSendNotification);
    updateSquigControls();
}
void SpatialPostEqComponent::importSquigSelection (bool asTarget)
{
    const auto index = squigSelection.getSelectedId() - 1;
    if (! headphones || accepted || squigBusy || ! squigCatalog || ! juce::isPositiveAndBelow (index, (int) squigCatalog->items.size())) return;
    const auto catalog = squigCatalog; const auto item = catalog->items[(size_t) index];
    if (item.target != asTarget || responseKind()==4 || (asTarget&&(settings.headphone.referencePairEnabled||responseKind()!=0))) return;
    const int kind=responseKind();
    invalidateSquig(); squigBusy = true; updateSquigControls();
    squigStatus.setText ("Downloading " + item.name + "...", juce::dontSendNotification);
    const auto state = squigState; const auto generation = state->generation.load();
    const auto directory = app_paths::getSharedDataDirectory().getChildFile ("Squiglink");
    const auto lowHz = settings.headphone.managedPolicy ? 20.0 : settings.headphone.lowHz;
    const auto highHz = settings.headphone.managedPolicy ? 20000.0 : settings.headphone.highHz;
    const juce::Component::SafePointer<SpatialPostEqComponent> safe (this);
    queueSquigWork ([state, generation, safe, catalog, item, asTarget, kind, directory, lowHz, highHz] (const auto& cancel)
    {
        juce::File file; juce::String error, report;
        try
        {
            const auto result = spatial::squig::response (*catalog, item, cancel, spatial::squig::download, lowHz, highHz);
            error = result.error; report = result.report;
            if (result) file = spatial::squig::save (*catalog, item, result, directory, error, cancel);
        }
        catch (...) { error = "Unexpected Squiglink import error."; }
        if (cancel()) return;
        juce::MessageManager::callAsync ([state, generation, safe, file, error, report, asTarget, kind]
        {
            if (! state->alive || state->generation.load() != generation || ! safe || safe->accepted) return;
            if (error.isNotEmpty())
            { safe->squigBusy = false; safe->updateSquigControls(); safe->squigStatus.setText (error + " Existing EQ retained.", juce::dontSendNotification); return; }
            safe->installSquigFile (file, asTarget, report, generation, kind);
        });
    });
}
void SpatialPostEqComponent::installSquigFile (const juce::File& file, bool asTarget, const juce::String& report, std::uint64_t generation, int kind)
{
    if (accepted || squigState->generation.load() != generation || file == juce::File()) return;
    squigBusy = false;
    if(asTarget&&settings.headphone.referencePairEnabled)return;
    installResponseFile(file,asTarget?1:kind);
    updateSquigControls();
    squigStatus.setText (report + " Saved and selected.", juce::dontSendNotification);
}
int SpatialPostEqComponent::responseKind() const noexcept
{return responseRole.getSelectedId()==2?3:responseRole.getSelectedId()==3?4:0;}
void SpatialPostEqComponent::installResponseFile(const juce::File& file,int kind)
{
    auto& h=settings.headphone;
    if(kind==0&&h.frontalReferenceEnabled)
    {
        // File chooser and Squiglink both replace the active response source.
        // Keep the embedded reference for later use, and require explicit Apply
        // even when this editor normally commits ordinary changes live.
        frontalApplyPending=true;pendingLiveCommit=false;
        h.frontalReferenceEnabled=false;h.ordinaryStereoInputConfirmed=false;
        ordinaryStereoInput.setToggleState(false,juce::dontSendNotification);
    }
    if(kind==0&&h.impulseFile.isEmpty())h.managedPolicy=true;
    (kind==0?h.impulseFile:kind==1?h.targetCurveFile:kind==2?h.transferCurveFile:kind==3?h.referenceSiteFile:h.personalReferenceFile)=file.getFullPathName();
    if(kind==0)waveChannelsVisible=file.hasFileExtension("wav");
    refreshControls();edited();
}
void SpatialPostEqComponent::chooseFile(int kind)
{
    if(chooser)return;
    invalidateSquig();
    chooser=std::make_unique<juce::FileChooser>(kind==0||kind==4?"Measured response: WAV or Hz,leftDb[,rightDb] CSV":"Frequency response: Hz and dB",juce::File{},kind==0||kind==4?"*.wav;*.csv;*.txt":"*.txt;*.csv;*.frd");
    juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe,kind](const juce::FileChooser& f)
    {
        const auto file=f.getResult();if(!safe)return;juce::MessageManager::callAsync([safe]{if(safe)safe->chooser.reset();});if(file==juce::File{})return;
        if(safe->accepted)return;
        safe->installResponseFile(file,kind);
    });
}
void SpatialPostEqComponent::restoreFrontalDraft()
{
    frontalDraft.reset();frontalHeadphoneDraft.reset();
    if(settings.headphone.frontalReference)
    {frontalDraft=settings.headphone.frontalReference->frontal;frontalHeadphoneDraft=settings.headphone.frontalReference->headphone;}
    ordinaryStereoInput.setToggleState(settings.headphone.ordinaryStereoInputConfirmed,juce::dontSendNotification);
}
void SpatialPostEqComponent::chooseFrontalMeasurement(bool frontal)
{
    if(chooser||accepted)return;
    chooser=std::make_unique<juce::FileChooser>(frontal?juce::String::fromUTF8("개인 정면 음향 기준"):juce::String::fromUTF8("대응하는 헤드폰 음향 응답"),juce::File{},"*.json");
    const juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe,frontal](const juce::FileChooser& selected)
    {
        const auto file=selected.getResult();if(!safe)return;
        juce::MessageManager::callAsync([safe]{if(safe)safe->chooser.reset();});
        if(file!=juce::File{}&&!safe->accepted)safe->loadFrontalMeasurement(file,frontal);
    });
}
void SpatialPostEqComponent::loadFrontalMeasurement(const juce::File& file,bool frontal)
{
    if(accepted||!headphones)return;
    frontalApplyPending=true;pendingLiveCommit=false;stopTimer();++previewState->generation;preview.reset();updatePreviewPlot();
    apply.setButtonText(juce::String::fromUTF8("적용"));apply.setEnabled(false);close.setVisible(true);resized();
    invalidateSquig();squigBusy=true;updateSquigControls();frontalGenerate.setEnabled(false);
    frontalStatus.setText(juce::String::fromUTF8("개인 기준 측정 읽는 중..."),juce::dontSendNotification);
    const auto state=squigState;const auto generation=state->generation.load();
    const juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
    queueSquigWork([state,generation,safe,file,frontal](const auto& cancel)
    {
        spatial::FrontalReferenceMeasurement measurement;juce::String error;
        try{spatial::readFrontalMeasurement(file,measurement,error,cancel);}catch(...){error="Personal reference import failed.";}
        if(cancel())return;
        juce::MessageManager::callAsync([state,generation,safe,measurement=std::move(measurement),error,frontal]()mutable
        {if(state->alive&&state->generation.load()==generation&&safe)safe->installFrontalMeasurement(std::move(measurement),frontal,generation,error);});
    });
}
void SpatialPostEqComponent::installFrontalMeasurement(spatial::FrontalReferenceMeasurement measurement,bool frontal,std::uint64_t generation,const juce::String& error)
{
    if(accepted||squigState->generation.load()!=generation)return;
    squigBusy=false;updateSquigControls();
    if(error.isNotEmpty()){refreshControls();frontalStatus.setText(error,juce::dontSendNotification);return;}
    if(measurement.role!=(frontal?"frontal-flat-direct":"worn-headphone"))
    {refreshControls();frontalStatus.setText(juce::String::fromUTF8("측정 용도가 다릅니다. 정면 또는 헤드폰으로 명시된 파일을 선택하세요."),juce::dontSendNotification);return;}
    (frontal?frontalDraft:frontalHeadphoneDraft)=std::move(measurement);
    frontalApplyPending=true;pendingLiveCommit=false;stopTimer();++previewState->generation;preview.reset();updatePreviewPlot();
    apply.setButtonText(juce::String::fromUTF8("적용"));apply.setEnabled(false);close.setVisible(true);refreshControls();
}
void SpatialPostEqComponent::generateFrontalReference()
{
    if(accepted||!frontalDraft||!frontalHeadphoneDraft||squigBusy)return;
    spatial::FrontalHeadphoneReference pair{*frontalDraft,*frontalHeadphoneDraft};juce::String error;
    if(!spatial::validateFrontalReference(pair,error)){frontalStatus.setText(error,juce::dontSendNotification);return;}
    auto& h=settings.headphone;
    if(!ordinaryStereoInput.getToggleState()||h.referencePairEnabled||h.targetCurveFile.isNotEmpty()||h.transferCurveFile.isNotEmpty())
    {frontalStatus.setText(juce::String::fromUTF8("먼저 일반 스테레오 입력을 확인하고 사이트 기준 추정을 끄거나 공통 목표·기존 전달 응답을 해제하세요. 저장값은 덮어쓰지 않습니다."),juce::dontSendNotification);return;}
    invalidateSquig();h.frontalReference=std::move(pair);h.frontalReferenceEnabled=true;h.ordinaryStereoInputConfirmed=true;
    settings.linked=false;settings.enabled=true;h.enabled=true;frontalApplyPending=true;pendingLiveCommit=false;
    bank.setSelectedId(2,juce::dontSendNotification);refreshControls();edited();
}
bool SpatialPostEqComponent::flushPendingLiveEdits(juce::String& error)
{
    if(!hasPendingLiveEdits())return true;
    if(validateCommit&&!validateCommit(error))
    {stopTimer();status.setText(error,juce::dontSendNotification);discardPending.setVisible(true);resized();return false;}
    pendingLiveCommit=false;discardPending.setVisible(false);
    const auto value=settings;const auto callback=commitCallback;
    const juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
    if(callback)callback(value);
    if(!safe){error="The correction editor closed while saving pending changes.";return false;}
    return true;
}
void SpatialPostEqComponent::accept()
{
    if(accepted)return;
    juce::String error;
    if(!explicitApply&&!frontalApplyPending)
    {
        // Local Close completes the live editor without a cancellation callback.
        // An already-flushed editor can close even if its owner later changed.
        const juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
        if(!flushPendingLiveEdits(error)||!safe)return;
    }
    else
    {
        if((explicitApply||frontalApplyPending)&&validateCommit&&!validateCommit(error))
        {status.setText(error,juce::dontSendNotification);return;}
        if(settings.headphone.frontalReferenceEnabled&&!ordinaryStereoInput.getToggleState())
        {status.setText(juce::String::fromUTF8("이 개인 정면 보정에는 일반 스테레오 입력 확인이 필요합니다."),juce::dontSendNotification);return;}
        if(frontalApplyPending&&(!preview||preview->error.isNotEmpty()))
        {status.setText(juce::String::fromUTF8("유효한 개인 기준 미리 보기가 완료된 뒤 적용하세요."),juce::dontSendNotification);return;}
    }
    if(accepted)return;accepted=true;stopTimer();++previewState->generation;
    invalidateSquig();
    const auto value=settings;const auto callback=(explicitApply||frontalApplyPending||pendingLiveCommit)?commitCallback:std::function<void(const spatial::SpatialPostEqSettings&)>{};
    pendingLiveCommit=false;
    juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
    if(callback)callback(value);
    if(!safe)return;
    const auto dismiss=safe->onDismiss;
    if(dismiss){dismiss();return;}
    if(auto* window=safe->findParentComponentOfClass<ui::StudioModal>())window->finish(1);
}
void SpatialPostEqComponent::cancel()
{
    if(accepted)return;
    juce::Component::SafePointer<SpatialPostEqComponent> safe(this);
    juce::String error;if(!flushPendingLiveEdits(error)||!safe)return;
    accepted=true;invalidateSquig();
    stopTimer();++previewState->generation;
    const auto callback=onCancel;
    if(callback)callback();
    if(!safe)return;
    const auto dismiss=safe->onDismiss;
    if(dismiss){dismiss();return;}
    if(auto* window=safe->findParentComponentOfClass<ui::StudioModal>())window->finish(0);
}
void SpatialPostEqComponent::paint(juce::Graphics& g){g.fillAll(ui::bodyColour());}
void SpatialPostEqComponent::resized()
{
    auto area = getLocalBounds().reduced (16);
    title.setBounds (area.removeFromTop (36));
    explanation.setBounds (area.removeFromTop (30));
    auto footer = area.removeFromBottom (42);
    apply.setBounds (footer.removeFromRight (130).reduced (3));
    close.setBounds ((explicitApply||frontalApplyPending) ? footer.removeFromRight(130).reduced(3) : juce::Rectangle<int>{});
    discardPending.setBounds(discardPending.isVisible()?footer.removeFromRight(230).reduced(3):juce::Rectangle<int>{});
    viewport.setBounds (area);
    const auto w = std::max (650, viewport.getMaximumVisibleWidth() - 16);
    int y = 8;
    enabled.setBounds (8, y, 190, 30); mode.setBounds (206, y, 184, 30);
    bankLabel.setBounds (402, y, 76, 30); bank.setBounds (482, y, w - 490, 30); y += 40;

    const auto fields = [&] (std::initializer_list<std::pair<juce::Label*, juce::Component*>> list)
    {
        const auto cell = (w - 16) / (int) list.size(); int x = 8;
        for (const auto& item : list)
        {
            item.first->setBounds (x, y, cell - 12, 24);
            item.second->setBounds (x, y + 26, cell - 12, 30); x += cell;
        }
        y += 66;
    };
    if (headphones)
    {
        if(presets){presets->setBounds(8,y,w-16,HeadphonePresetControls::height);y+=HeadphonePresetControls::height+8;}
        bridgeButton.setBounds(8,y,w-16,32);y+=40;
        roleHelp.setBounds(8,y,w-16,56);y+=64;
        playbackImport.setBounds(8,y,180,30);playbackFile.setBounds(198,y,w-206,30);y+=38;
        inverseEnabled.setBounds (8, y, w - 16, 30); y += 36;
        const auto fileRow = [&] (juce::TextButton& button, juce::Label& label, juce::TextButton& clear)
        {
            button.setBounds (8, y, 172, 30); label.setBounds (190, y, w - 272, 30);
            clear.setBounds (w - 72, y, 64, 30); y += 36;
        };
        roleLabel.setBounds(8,y,w-16,30);y+=34;
        sourceLabel.setBounds(8,y,114,30);responseSource.setBounds(126,y,w-134,30);y+=38;
        if(responseSource.getSelectedId()==1)fileRow(impulse,impulseLabel,clearImpulse);
        else
        {
            impulseLabel.setBounds(8,y,w-88,30);clearImpulse.setBounds(w-72,y,64,30);y+=36;
            squigUrl.setBounds(8,y,w-134,30);squigFetch.setBounds(w-118,y,110,30);y+=36;
            squigSelection.setBounds(8,y,w-16,30);y+=36;
            squigResponse.setBounds(8,y,150,30);squigCancel.setBounds(166,y,150,30);squigTarget.setBounds(324,y,164,30);y+=36;
            squigStatus.setBounds(8,y,w-16,48);y+=56;
        }
        if(waveChannelsVisible&&leftChannel.isVisible())fields({{&leftLabel,&leftChannel},{&rightLabel,&rightChannel}});
        referencePair.setBounds(8,y,w-16,30);y+=36;
        referenceDetails.setBounds(8,y,280,30);y+=36;
        if(referenceDetailsExpanded)
        {
            siteImport.setBounds(8,y,180,30);siteFile.setBounds(198,y,w-206,30);y+=36;
            personalImport.setBounds(8,y,180,30);personalFile.setBounds(198,y,w-206,30);y+=36;
            fields({{&identityLabel,&referenceIdentity},{&siteLabel,&referenceSite}});
            pairSummary.setBounds(8,y,w-16,88);y+=96;
        }
        smoothingLabel.setBounds(8,y,150,30);smoothing.setBounds(162,y,144,30);conservativeTreble.setBounds(318,y,w-326,30);y+=38;
        policySummary.setBounds(8,y,w-16,52);y+=58;
        if(managedPolicy.isVisible()){managedPolicy.setBounds(8,y,240,30);y+=40;}
        advanced.setBounds(8,y,w-16,30);y+=34;advancedSummary.setBounds(8,y,w-16,26);y+=32;
        if(advanced.getToggleState())
        {
            fileRow(targetFile,targetLabel,clearTarget);fileRow(transferFile,transferLabel,clearTransfer);
            referenceNote.setBounds(8,y,w-16,66);y+=74;
        }
        frontalHelp.setBounds(8,y,w-16,76);y+=84;
        frontalImport.setBounds(8,y,200,30);frontalHeadphoneImport.setBounds(216,y,218,30);frontalCancelImport.setBounds(442,y,140,30);y+=38;
        ordinaryStereoInput.setBounds(8,y,w-16,32);y+=40;
        frontalGenerate.setBounds(8,y,260,30);frontalDisable.setBounds(276,y,268,30);y+=38;
        frontalStatus.setBounds(8,y,w-16,86);y+=94;
    }
    // Source selection precedes the shared manual EQ editor. Generated inverse
    // remains read-only; the editor still plots automatic + manual correction.
    const auto editorHeight = manualEditor->getPreferredContentHeight (w - 16);
    manualEditor->setBounds (8, y, w - 16, editorHeight); y += editorHeight + 12;
    status.setBounds (8, y, w - 16, 90);
    content.setSize (w, y + 106);
}
}
