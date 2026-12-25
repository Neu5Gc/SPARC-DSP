#include "SpatializerComponent.h"
#include "SpatialMessageText.h"
#include "InlineFeatureHost.h"
#include "Ui/Mimo/MimoDesigner.h"
#include "Spatialization/SourceOrirMimoPolicy.h"
#include "Audio/Spatial/SpatialGraph.h"
#include "Audio/Spatial/PreparedBrirSourceCache.h"
#include "ResponsiveCardLayout.h"
#include "Spatialization/SpatialModePolicy.h"
#include "UiTheme.h"
#include "SpatialPostEqComponent.h"
#include "SpatialSweepImportComponent.h"
#include "SpatialImpulseImportComponent.h"
#include "Spatialization/SpatialBrir.h"
#include "Persistence/LowbandMimoSerializer.h"
#include <juce_cryptography/juce_cryptography.h>
#include <thread>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace xtc
{
namespace
{
void dismissFeature(juce::Component& content)
{
    for(auto* parent=content.getParentComponent();parent;parent=parent->getParentComponent())
        if(auto* host=dynamic_cast<ui::InlineFeaturePresenter*>(parent);host&&host->dismissFeatureEditor(content))return;
    if(auto* window=content.findParentComponentOfClass<juce::DialogWindow>())window->exitModalState(0);
}
juce::String postEqOwnerContext(const spatial::SpatialConfiguration& c)
{
    juce::String identity=juce::String((int)c.destination)+"/"+juce::String((int)c.rendererMode)
        +"/"+juce::String((int)c.spatialBypassed)+"/"+juce::String((int)c.stereoXtc)
        +"/"+juce::String(c.inputCount)+"/"+juce::String((int)c.rawBrirPlayback)
        +"/"+juce::String((int)c.sharedModel)+"/"+juce::String((int)c.rawHeadphoneEqEnabled)
        +"/"+juce::JSON::toString(spatial::serialisePostEq(c.postEq));
    for(const auto& b:c.virtualBrirs)identity+="/"+juce::String(b.channelId)+"/"+b.stereoFile+"/"+b.omniFile+"/"+b.stereoSha256;
    return identity;
}
void labelStyle (juce::Label& label)
{
    label.setColour (juce::Label::textColourId, ui::textColour());
    label.setFont (juce::FontOptions (16.0f));
}
void numberStyle (juce::Slider& slider, double low, double high, double step, const juce::String& suffix = {})
{
    slider.setSliderStyle (juce::Slider::IncDecButtons);
    slider.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 84, 26);
    slider.setRange (low, high, step);
    slider.setTextValueSuffix (suffix);
    slider.setScrollWheelEnabled (false);
    ui::styleSliderTextBox (slider);
}
bool validLayout (spatial::LayoutKind kind) { return spatial::validLayoutKind(kind); }
bool selectableLayout (spatial::LayoutKind kind)
{
    using spatial::LayoutKind;
    return validLayout(kind) && kind != LayoutKind::mono && kind != LayoutKind::stereoRear
        && kind != LayoutKind::stereoLeft && kind != LayoutKind::stereoRight
        && kind != LayoutKind::monoRear && kind != LayoutKind::monoLeft && kind != LayoutKind::monoRight;
}
bool within (double value, double low, double high) { return std::isfinite (value) && value >= low && value <= high; }
spatial::SpatialLayout assignmentLayout(const spatial::SpatialConfiguration& configuration)
{
    return spatial::listeningLayoutFor(configuration);
}
class ScrollableImpulseImport final : public juce::Component
{
public:
    explicit ScrollableImpulseImport(SpatialImpulseImportComponent* editor):content(editor)
    {
        addAndMakeVisible(viewport);viewport.setViewedComponent(content.get(),false);
        viewport.setScrollBarsShown(true,false);setSize(850,650);
    }
    ~ScrollableImpulseImport()override{viewport.setViewedComponent(nullptr,false);}
    SpatialImpulseImportComponent& editor()const{return *content;}
    void resized()override
    {
        viewport.setBounds(getLocalBounds());
        content->setSize(std::max(760,getWidth()-viewport.getScrollBarThickness()),std::max(780,getHeight()));
    }
private:
    std::unique_ptr<SpatialImpulseImportComponent> content;juce::Viewport viewport;
};
}

class SpatializerComponent::AssignmentRow final : public juce::Component
{
public:
    AssignmentRow (SpatializerComponent& parent, bool isPhysical, const spatial::SpeakerDirection& direction)
        : owner (parent), physical (isPhysical), rawAtCreation(parent.configuration.rawBrirPlayback), channelId (direction.id)
    {
        setComponentID ("spatial.row." + juce::String (direction.id));
        caption.setText ((physical ? "Speaker " : "Virtual ") + juce::String (direction.label), juce::dontSendNotification);
        caption.setTooltip (juce::String (direction.id) + " | azimuth " + juce::String (direction.azimuthDegrees, 1)
                            + " deg | elevation " + juce::String (direction.elevationDegrees, 1) + " deg");
        addAndMakeVisible (caption); labelStyle (caption);
        for (auto* button : { &brir, &omni, &clear }) addAndMakeVisible (*button);
        ui::styleSecondaryButton (brir);
        ui::styleSecondaryButton (omni);
        ui::styleDangerButton (clear);
        clear.setTooltip (owner.configuration.rawBrirPlayback
            ? "Clear the BRIR assignment for this direction. Original WAV files are kept."
            : "Clear the BRIR and omni assignments for this direction. Original WAV files are kept.");
        for (auto* slider : { &left, &right, &omniIndex }) { addAndMakeVisible (*slider); numberStyle (*slider, 0, 63, 1); }
        if(owner.configuration.rawBrirPlayback)
        {
            numberStyle(left,1,64,1);numberStyle(right,1,64,1);
            left.setComponentID("spatial.left."+juce::String(channelId));right.setComponentID("spatial.right."+juce::String(channelId));
        }
        addAndMakeVisible (range); numberStyle (range, .1, 20, .01, " m");
        omni.setVisible (! physical); omniIndex.setVisible (! physical);
        addChildComponent (plantNote); labelStyle (plantNote);
        plantNote.setText ("Physical response stays uncorrected", juce::dontSendNotification);
        plantNote.setVisible (physical);
        if(owner.configuration.rawBrirPlayback)
        {omni.setVisible(false);omniIndex.setVisible(false);range.setVisible(false);plantNote.setVisible(false);}
        omni.setComponentID (physical ? "spatial.physical.omni" : "spatial.virtual.omni");
        omniIndex.setComponentID (physical ? "spatial.physical.omniIndex" : "spatial.virtual.omniIndex");
        left.setTooltip ("Left-ear WAV channel index, starting at 0. Impulcifer multichannel files are supported.");
        right.setTooltip ("Right-ear WAV channel index, starting at 0. Choose a different channel from the left ear.");
        if(owner.configuration.rawBrirPlayback)
        {
            left.setTooltip("Left-ear WAV channel number, starting at 1.");
            right.setTooltip("Right-ear WAV channel number, starting at 1.");
        }
        omniIndex.setTooltip ("Omnidirectional WAV channel index, starting at 0.");
        brir.onClick = [this] { owner.chooseImpulse (physical, channelId, false); };
        omni.onClick = [this] { owner.chooseImpulse (physical, channelId, true); };
        clear.onClick = [this]
        {
            auto next = owner.assignmentFor (physical, channelId);
            next.stereoFile.clear(); if(!owner.configuration.rawBrirPlayback)next.omniFile.clear();
            owner.setBrirAssignment (physical, next);
            refresh();
        };
        const auto changed = [this]
        {
            if (updating) return;
            auto next = owner.assignmentFor (physical, channelId);
            const int offset=owner.configuration.rawBrirPlayback?1:0;
            next.leftChannel = (int) left.getValue()-offset; next.rightChannel = (int) right.getValue()-offset;
            if (!owner.configuration.rawBrirPlayback)
            {if (! physical) next.omniChannel = (int) omniIndex.getValue();next.distanceMetres = range.getValue();}
            if (! owner.setBrirAssignment (physical, next)) { hasCachedValue = false; refresh(); }
        };
        left.onValueChange = right.onValueChange = omniIndex.onValueChange = range.onValueChange = changed;
        refresh();
    }
    bool matches (bool isPhysical, const std::string& id) const { return physical == isPhysical && channelId == id && rawAtCreation==owner.configuration.rawBrirPlayback; }
    void refresh()
    {
        const auto value = owner.assignmentFor (physical, channelId);
        if (hasCachedValue && value.stereoFile == cachedValue.stereoFile && value.omniFile == cachedValue.omniFile
            && value.leftChannel == cachedValue.leftChannel && value.rightChannel == cachedValue.rightChannel
            && value.omniChannel == cachedValue.omniChannel && value.distanceMetres == cachedValue.distanceMetres) return;
        cachedValue = value; hasCachedValue = true;
        const juce::ScopedValueSetter<bool> guard (updating, true);
        brir.setButtonText (value.stereoFile.isEmpty() ? "Choose BRIR..." : juce::File (value.stereoFile).getFileName());
        brir.setTooltip (value.stereoFile.isEmpty() ? "Choose a measured WAV; select left/right file channels explicitly." : value.stereoFile);
        omni.setButtonText (value.omniFile.isEmpty() ? "Attach omni..." : juce::File (value.omniFile).getFileName());
        omni.setTooltip (value.omniFile.isEmpty() ? "Optional matching system measurement; opens correction settings after attachment." : value.omniFile);
        const int offset=owner.configuration.rawBrirPlayback?1:0;
        left.setValue (value.leftChannel+offset, juce::dontSendNotification); right.setValue (value.rightChannel+offset, juce::dontSendNotification);
        omniIndex.setValue (value.omniChannel, juce::dontSendNotification); range.setValue (value.distanceMetres, juce::dontSendNotification);
    }
    void resized() override
    {
        auto area = getLocalBounds().reduced (2, 4);
        caption.setBounds (area.removeFromLeft (180));
        if(owner.configuration.rawBrirPlayback)
        {
            const int fileWidth=std::max(160,area.getWidth()-250);
            brir.setBounds(area.removeFromLeft(fileWidth).reduced(3,0));
            left.setBounds(area.removeFromLeft(90).reduced(3,0));right.setBounds(area.removeFromLeft(90).reduced(3,0));
            clear.setBounds(area.removeFromLeft(70).reduced(3,0));return;
        }
        brir.setBounds (area.removeFromLeft (200).reduced (3, 0));
        left.setBounds (area.removeFromLeft (83).reduced (3, 0)); right.setBounds (area.removeFromLeft (83).reduced (3, 0));
        auto omniArea = area.removeFromLeft (283);
        plantNote.setBounds (omniArea.reduced (3, 0));
        omni.setBounds (omniArea.removeFromLeft (200).reduced (3, 0));
        omniIndex.setBounds (omniArea.reduced (3, 0));
        range.setBounds (area.removeFromLeft (115).reduced (3, 0)); clear.setBounds (area.removeFromLeft (60).reduced (3, 0));
    }
    void paint (juce::Graphics& g) override
    {
        g.setColour (ui::textColour().withAlpha (.10f));
        g.drawHorizontalLine (getHeight()-1, 0.0f, (float) getWidth());
    }
private:
    SpatializerComponent& owner;
    bool physical = false, rawAtCreation = false, updating = false, hasCachedValue = false;
    spatial::BrirAssignment cachedValue;
    std::string channelId;
    juce::Label caption, plantNote;
    juce::TextButton brir, omni, clear { "Clear" };
    juce::Slider left, right, omniIndex, range;
};

class SpatializerComponent::CorrectionPopup final : public juce::Component
{
public:
    explicit CorrectionPopup (SpatializerComponent& parent) : owner (&parent)
    {
        for (auto* label : { &heading, &modeLabel, &upperLabel, &cyclesLabel, &bassLabel, &bassFrequencyLabel, &explanation })
        { addAndMakeVisible (*label); labelStyle (*label); }
        heading.setText ("Measured system correction", juce::dontSendNotification);
        heading.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        for (auto* box : { &mode, &bass }) { addAndMakeVisible (*box); ui::styleComboBox (*box); }
        mode.addItem ("Off - retain original response", 1);
        bass.addItem ("Off - retain measured bass", 1);
        bass.addItem ("Replace bass - retain aligned ITD", 2);
        bass.addItem ("Replace bass - common head centre", 3);
        for (auto* value : { &upper, &cycles, &bassFrequency }) addAndMakeVisible (*value);
        numberStyle (upper, 20, 20000, 1, " Hz"); numberStyle (cycles, 2, 24, .5, " cycles"); numberStyle (bassFrequency, 20, 300, 1, " Hz");
        const auto& config = parent.configuration;
        mode.setSelectedId (config.correctionMode+1, juce::dontSendNotification);
        upper.setValue (config.correctionUpperHz, juce::dontSendNotification); cycles.setValue (config.fdwCycles, juce::dontSendNotification);
        bass.setSelectedId (config.bassReplacementMode+1, juce::dontSendNotification);
        bassFrequency.setValue (config.bassReplacementHz, juce::dontSendNotification);
        explanation.setText ("One system EQ is applied to both ears of each direction. Headphone alignment detects direct onset, then selects the maximum within 5 ms AFTER this EQ, before headphone output EQ. Stable frequency-dependent windowing and smoothing reduce correction of high-frequency reflections and narrow dips. A matching omni measurement is required for every corrected direction.\n\nBass replacement matches one common level around the crossover, shared across channels and ears. ITD-only keeps the aligned timing differences, not measured level differences. Common head centre also removes bass ITD. Original BRIR files remain unchanged.", juce::dontSendNotification);
        if (config.destination == spatial::RenderDestination::headphones && config.headphoneVoicing.mode != 0)
            explanation.setText (explanation.getText() + "\n\nBRIR sound profile is active: the legacy bass replacement above is retained but inactive.", juce::dontSendNotification);
        explanation.setJustificationType (juce::Justification::topLeft);
        for (auto* button : { &accept, &cancel }) addAndMakeVisible (*button);
        ui::stylePrimaryButton (accept);
        ui::styleSecondaryButton (cancel);
        accept.setTooltip ("Use these correction settings in the Renderer configuration.");
        cancel.setTooltip ("Close without accepting the values in this dialog.");
        mode.onChange = [this]
        {
            if (mode.getSelectedId() == 2 && upper.getValue() > 500.0) upper.setValue (200.0, juce::dontSendNotification);
            if (mode.getSelectedId() == 3) upper.setValue (20000.0, juce::dontSendNotification);
            updateAvailability();
        };
        bass.onChange = [this] { updateAvailability(); };
        accept.onClick = [this]
        {
            if (owner != nullptr && owner->setCorrectionOptions (mode.getSelectedId()-1, upper.getValue(), cycles.getValue(), bass.getSelectedId()-1, bassFrequency.getValue())) close();
        };
        cancel.onClick = [this] { close(); };
        setSize (640, config.destination == spatial::RenderDestination::headphones && config.headphoneVoicing.mode != 0 ? 570 : 500); updateAvailability();
    }
    void paint (juce::Graphics& g) override { g.fillAll (ui::bodyColour()); }
    void resized() override
    {
        auto area = getLocalBounds().reduced (18); heading.setBounds (area.removeFromTop (36));
        const auto row = [&area] (juce::Label& label, juce::Component& control)
        { auto line = area.removeFromTop (38); label.setBounds (line.removeFromLeft (166)); control.setBounds (line.reduced (3, 4)); };
        row (modeLabel, mode); row (upperLabel, upper); row (cyclesLabel, cycles); row (bassLabel, bass); row (bassFrequencyLabel, bassFrequency);
        auto actions = area.removeFromBottom (34); cancel.setBounds (actions.removeFromRight (110)); actions.removeFromRight (8); accept.setBounds (actions.removeFromRight (150));
        area.removeFromTop (12); explanation.setBounds (area);
    }
private:
    void close() { dismissFeature(*this); }
    void updateAvailability()
    {
        const auto enabled = mode.getSelectedId() > 1;
        const auto legacyActive = owner == nullptr || owner->configuration.destination != spatial::RenderDestination::headphones
            || owner->configuration.headphoneVoicing.mode == 0;
        upper.setEnabled (enabled); cycles.setEnabled (enabled);
        bass.setEnabled (legacyActive); bassFrequency.setEnabled (legacyActive && bass.getSelectedId() > 1);
        bass.setTooltip (legacyActive ? "Legacy bass replacement" : "Retained but inactive while a BRIR sound profile is enabled.");
    }
    juce::Component::SafePointer<SpatializerComponent> owner;
    juce::Label heading, modeLabel { {}, "Correction" }, upperLabel { {}, "Upper frequency" }, cyclesLabel { {}, "Direct-sound window" }, bassLabel { {}, "Bass replacement" }, bassFrequencyLabel { {}, "Bass crossover" }, explanation;
    juce::ComboBox mode, bass;
    juce::Slider upper, cycles, bassFrequency;
    juce::TextButton accept { "Use these settings" }, cancel { "Cancel" };
};

class SpatializerComponent::EtcPopup final : public juce::Component
{
public:
    explicit EtcPopup(SpatializerComponent& parent, bool embedded = false):owner(&parent),inlinePanel(embedded)
    {
        raw = parent.configuration.rawBrirPlayback;
        setComponentID(raw ? "spatial.room.editor" : "spatial.etc.editor");
        removePrefix.setButtonText("Remove recording start offset (keep 256 samples before validated onset)");
        noiseTail.setButtonText("Attenuate linked-ear late noise (protect first 100 ms)");
        for(auto* b:{&removePrefix,&noiseTail})addAndMakeVisible(*b);
        removePrefix.setComponentID("spatial.cleanup.prefix");noiseTail.setComponentID("spatial.cleanup.noise");
        removePrefix.setToggleState(spatial::modePolicy(parent.configuration).removePreOnset,juce::dontSendNotification);
        prefixRequired=spatial::modePolicy(parent.configuration).voicing;
        removePrefix.setEnabled(!prefixRequired);
        if(prefixRequired)removePrefix.setButtonText("Recording offset removal required by BRIR sound profile (stored cleanup choice retained)");
        noiseTail.setToggleState(parent.configuration.headphoneNoiseTail,juce::dontSendNotification);
        noiseTail.setTooltip("Tail statistics can include real room decay. This optional stage attenuates both ears with the same gain and never boosts. Disabled by default.");
        enabled.setButtonText(juce::String::fromUTF8("주파수별 감쇠 목표 따르기"));enabled.setComponentID("spatial.etc.enabled");
        addAndMakeVisible(enabled);enabled.setToggleState(raw ? parent.configuration.headphoneRoom.decayEnabled : parent.configuration.headphoneEtc.enabled,juce::dontSendNotification);
        for(auto* toggle:{&enabled,&removePrefix,&noiseTail,&limitAttenuation})
        {
            toggle->setColour(juce::ToggleButton::textColourId,ui::textColour());
            toggle->setColour(juce::ToggleButton::tickColourId,ui::textColour());
            toggle->setColour(juce::ToggleButton::tickDisabledColourId,ui::textColour().withAlpha(.4f));
        }
        addAndMakeVisible(limitAttenuation);limitAttenuation.setComponentID("spatial.etc.limitAttenuation");
        limitAttenuation.setToggleState(parent.configuration.headphoneEtc.limitAttenuation,juce::dontSendNotification);
        limitAttenuation.setTooltip(juce::String::fromUTF8("‘적용 강도’를 곱하기 전의 감쇠량에 상한을 둡니다. 끄면 상한 없이 목표를 따릅니다. 예전에 저장한 설정은 원래 상한과 강도를 유지합니다."));
        removePrefix.setVisible(!raw);noiseTail.setVisible(!raw);
        for(auto* l:{&strengthLabel,&protectLabel,&cutLabel,&targetLabel,&explanation}){addAndMakeVisible(*l);labelStyle(*l);}
        for(auto* s:{&strength,&protect,&cut})addAndMakeVisible(*s);
        numberStyle(strength,0,100,1," %");numberStyle(protect,1,80,.5," ms");numberStyle(cut,0,60,.5," dB");
        strength.setComponentID("spatial.etc.strength");protect.setComponentID("spatial.etc.protect");cut.setComponentID("spatial.etc.cut");
        strength.setValue(100*parent.configuration.headphoneEtc.strength);protect.setValue(parent.configuration.headphoneEtc.protectMs);cut.setValue(parent.configuration.headphoneEtc.maximumCutDb);
        addAndMakeVisible(targetSource);targetSource.setComponentID("spatial.etc.targetSource");
        targetSource.addItem(juce::String::fromUTF8("내장: DTU 무향실 HATS"),1);targetSource.addItem(juce::String::fromUTF8("계산식 감쇠 모델"),2);targetSource.addItem(juce::String::fromUTF8("사용자 측정 WAV / ETC CSV"),3);
        targetSource.setTooltip(juce::String::fromUTF8("내장 실측 목표는 125–20000 Hz에 적용되며 목표 하한은 −70 dB입니다. 사용자 WAV는 48 kHz 모노 또는 스테레오여야 합니다. CSV는 파일에 적힌 주파수·시간 목표를 그대로 씁니다."));
        addAndMakeVisible(target);target.setComponentID("spatial.etc.targetCsv");setTargetSource(parent.configuration.headphoneEtcTargetCsv);
        targetSource.onChange=[this]{target.setText(targetSource.getSelectedId()==1?juce::String::fromUTF8("DTU 정면 HATS | 125 Hz–20 kHz"):targetSource.getSelectedId()==2?juce::String::fromUTF8("주파수별 계산식 모델"):customTarget,false);updateAvailability();};
        target.onTextChange=[this]{if(targetSource.getSelectedId()==3)customTarget=target.getText().trim();updateAvailability();};
        ui::styleSingleLineTextEditor(target);
        target.setTextToShowWhenEmpty(juce::String::fromUTF8("측정 기준 WAV 또는 ETC CSV를 선택하세요"),ui::textColour());
        target.setTooltip(juce::String::fromUTF8("WAV: 48 kHz 모노 또는 스테레오. 조용한 앞부분 뒤에 직접음을 찾을 수 있어야 합니다. CSV: frequencyHz,timeMs,levelDb 열. 주파수마다 0 ms부터 시작하는 시간점이 두 개 이상 필요합니다. 파일 내용은 필터를 준비할 때 검사합니다."));
        for(auto* button:{&browse,&clear,&accept,&cancel})addAndMakeVisible(*button);
        ui::styleSecondaryButton(browse);ui::styleSecondaryButton(cancel);
        ui::styleDangerButton(clear);ui::stylePrimaryButton(accept);
        clear.setTooltip(juce::String::fromUTF8("감쇠 기준을 계산식 감쇠 모델로 바꿉니다. ‘이 설정 사용’을 눌러야 반영됩니다."));
        accept.setTooltip(juce::String::fromUTF8("이 감쇠 설정을 렌더러 설정에 반영합니다."));
        cancel.setTooltip(juce::String::fromUTF8("이 창의 값을 반영하지 않고 닫습니다."));
        accept.setComponentID("spatial.etc.accept");cancel.setComponentID("spatial.etc.cancel");
        browse.onClick=[this]{chooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("측정 기준 WAV 또는 ETC 목표 CSV"),juce::File(),"*.wav;*.wave;*.csv;*.txt");
            const auto safe=juce::Component::SafePointer<EtcPopup>(this);
            chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe](const juce::FileChooser& fc){if(safe!=nullptr&&fc.getResult().existsAsFile()){safe->targetSource.setSelectedId(3,juce::dontSendNotification);safe->target.setText(fc.getResult().getFullPathName(),false);safe->customTarget=fc.getResult().getFullPathName();safe->updateAvailability();}});};
        clear.onClick=[this]{targetSource.setSelectedId(2,juce::sendNotificationSync);};
        enabled.onClick=[this]{updateAvailability();};limitAttenuation.onClick=[this]{updateAvailability();};
        accept.onClick=[this]
        {
            if(owner!=nullptr)
            {
                if(enabled.getToggleState()&&targetSource.getSelectedId()==3&&target.getText().trim().isEmpty())
                {owner->setStatus(juce::String::fromUTF8("측정 WAV나 ETC CSV를 고르거나 ‘계산식 감쇠 모델’을 선택하세요."));return;}
                auto settings=owner->configuration.headphoneEtc;
                settings.strength=strength.getValue()/100;settings.protectMs=protect.getValue();settings.maximumCutDb=cut.getValue();settings.limitAttenuation=limitAttenuation.getToggleState();
                if(raw)
                {
                    auto room=owner->configuration.headphoneRoom;
                    if(room.mode==2)room.mode=0;
                    room.decayEnabled=enabled.getToggleState();
                    if(!owner->setHeadphoneRoomOptions(room,settings,targetSpecification()))return;
                }
                else
                {
                    settings.enabled=enabled.getToggleState();
                    if(!owner->setHeadphoneEtcOptions(settings,targetSpecification()))return;
                    owner->setHeadphoneCleanupOptions(prefixRequired?owner->configuration.headphoneRemovePreOnset:removePrefix.getToggleState(),noiseTail.getToggleState());
                }
            }
            close();
        };
        cancel.onClick=[this]{if(inlinePanel){configKey.clear();syncFromConfiguration();}else close();};
        explanation.setJustificationType(juce::Justification::topLeft);
        explanation.setComponentID("spatial.etc.explanation");
        explanation.setText(raw
            ? juce::String::fromUTF8("직접음 정렬과 저역 교체를 먼저 처리한 뒤 기준이 유효한 대역(내장 기준 125–20000 Hz)에서 감쇠를 적용합니다. 직접음 구간은 보호합니다. 양귀 저역 MIMO나 가상 소스 MIMO는 그다음에 적용합니다. 처리한 BRIR로 헤드폰 공간을 재생합니다. 처리 내용은 준비 보고서에서 확인하세요.")
            : juce::String::fromUTF8("내장 실측 기준, 사용자 WAV / ETC CSV, 계산식 모델 중에서 고르세요. 양 귀에 같은 감쇠를 적용하고 직접음 구간은 보호합니다. 측정 목표와 적용 대역은 준비 보고서에서 확인하세요."),juce::dontSendNotification);
        addChildComponent(inlineHeading);labelStyle(inlineHeading);inlineHeading.setFont(juce::FontOptions(22.0f,juce::Font::bold));inlineHeading.setVisible(inlinePanel);
        updateAvailability();setSize(820,520);
        if(inlinePanel){cancel.setButtonText("Reset draft");cancel.setTooltip("Restore the accepted decay settings without changing playback or the installed processing selection.");accept.setButtonText("Apply decay settings");}
        syncFromConfiguration();
        if(!inlinePanel)setSize(getWidth(),preferredHeight());
    }
    void syncFromConfiguration()
    {
        if(owner==nullptr)return;
        const auto& c=owner->configuration;const auto& e=c.headphoneEtc;
        const auto key=juce::String((int)c.headphoneRoom.decayEnabled)+"|"+juce::String((int)e.enabled)+"|"
            +juce::String(e.strength,17)+"|"+juce::String(e.protectMs,17)+"|"+juce::String(e.maximumCutDb,17)
            +"|"+juce::String((int)e.limitAttenuation)+"|"+c.headphoneEtcTargetCsv;
        if(key==configKey)return;
        configKey=key;
        enabled.setToggleState(raw?c.headphoneRoom.decayEnabled:e.enabled,juce::dontSendNotification);
        strength.setValue(e.strength*100,juce::dontSendNotification);
        protect.setValue(e.protectMs,juce::dontSendNotification);
        cut.setValue(e.maximumCutDb,juce::dontSendNotification);
        limitAttenuation.setToggleState(e.limitAttenuation,juce::dontSendNotification);
        setTargetSource(c.headphoneEtcTargetCsv); updateAvailability(); resized();
    }
    int preferredHeight() const {return 426;}
    void paint(juce::Graphics& g)override{if(inlinePanel)ui::paintCard(g,getLocalBounds());else g.fillAll(ui::bodyColour());}
    void resized()override
    {
        auto r=getLocalBounds().reduced(18);
        if(inlinePanel){inlineHeading.setBounds(r.removeFromTop(32));}
        if(!raw){removePrefix.setBounds(r.removeFromTop(32));noiseTail.setBounds(r.removeFromTop(32));r.removeFromTop(8);}
        else{removePrefix.setBounds({});noiseTail.setBounds({});}
        enabled.setBounds(r.removeFromTop(32));
        const auto row=[&](juce::Label& label,juce::Slider& slider){auto line=r.removeFromTop(34);label.setBounds(line.removeFromLeft(220));slider.setBounds(line.removeFromLeft(200).reduced(2));};
        row(strengthLabel,strength);row(protectLabel,protect);limitAttenuation.setBounds(r.removeFromTop(32));row(cutLabel,cut);
        targetLabel.setBounds(r.removeFromTop(24));targetSource.setBounds(r.removeFromTop(34).reduced(2));auto file=r.removeFromTop(32);clear.setBounds(file.removeFromRight(72).reduced(2));browse.setBounds(file.removeFromRight(86).reduced(2));target.setBounds(file.reduced(2));
        auto buttons=r.removeFromBottom(34);cancel.setBounds(buttons.removeFromRight(inlinePanel?130:100).reduced(2));accept.setBounds(buttons.removeFromRight(inlinePanel?250:170).reduced(2));explanation.setBounds(r.reduced(0,8));
    }
private:
    void close(){if(!inlinePanel)dismissFeature(*this);}
    juce::String targetSpecification()const{return targetSource.getSelectedId()==1?juce::String(spatial::builtInAnechoicTarget):targetSource.getSelectedId()==2?juce::String():target.getText().trim();}
    void setTargetSource(const juce::String& source){const int id=source==spatial::builtInAnechoicTarget?1:source.isEmpty()?2:3;targetSource.setSelectedId(id,juce::dontSendNotification);if(id==3)customTarget=source;target.setText(id==1?juce::String::fromUTF8("DTU 정면 HATS | 125 Hz–20 kHz"):id==2?juce::String::fromUTF8("주파수별 계산식 모델"):source,false);}
    void updateAvailability(){const bool on=enabled.getToggleState(),user=targetSource.getSelectedId()==3;strength.setEnabled(on);protect.setEnabled(on);limitAttenuation.setEnabled(on);cut.setEnabled(on&&limitAttenuation.getToggleState());targetSource.setEnabled(on);target.setEnabled(on&&user);target.setReadOnly(!user);browse.setEnabled(on&&user);clear.setEnabled(on);accept.setEnabled(!on||!user||target.getText().trim().isNotEmpty());}
    juce::Component::SafePointer<SpatializerComponent> owner;
    bool prefixRequired=false,raw=false,inlinePanel=false;
    juce::String customTarget,configKey; juce::ComboBox targetSource;
    juce::Label inlineHeading{{},"E. Room decay"};
    juce::ToggleButton enabled,removePrefix,noiseTail,limitAttenuation{juce::String::fromUTF8("감쇠량 제한 (선택)")};
    juce::Label strengthLabel{{},juce::String::fromUTF8("적용 강도")},protectLabel{{},juce::String::fromUTF8("직접음 보호 구간")},cutLabel{{},juce::String::fromUTF8("감쇠 상한")},targetLabel{{},juce::String::fromUTF8("감쇠 기준")},explanation;
    juce::Slider strength,protect,cut;juce::TextEditor target;
    juce::TextButton browse{juce::String::fromUTF8("찾아보기...")},clear{juce::String::fromUTF8("지우기")},accept{juce::String::fromUTF8("이 설정 사용")},cancel{juce::String::fromUTF8("취소")};
    std::unique_ptr<juce::FileChooser> chooser;
};

class SpatializerComponent::LatencyPopup final : public juce::Component
{
public:
    explicit LatencyPopup(SpatializerComponent& parent, bool embedded = false,bool expanded = false):owner(&parent),inlinePanel(embedded),alwaysExpanded(expanded)
    {
        setComponentID("spatial.latency.editor");
        for(auto* label:{&recommendation,&heading,&policyLabel,&brirLabel,&targetLabel,&manualBrirLabel,&manualTargetLabel,&help,&reportLabel})
        {addAndMakeVisible(*label);labelStyle(*label);}
        heading.setText(juce::String::fromUTF8("기록 앞부분 · 프리링잉"),juce::dontSendNotification);heading.setFont(juce::FontOptions(22.0f,juce::Font::bold));
        addAndMakeVisible(targetPolicy);ui::styleComboBox(targetPolicy);targetPolicy.setComponentID("spatial.latency.targetPolicy");
        addAndMakeVisible(targetPolicyLabel);labelStyle(targetPolicyLabel);
        targetPolicy.addItem(juce::String::fromUTF8("응답 분석 · 유의한 프리링잉 보존"),2);
        targetPolicy.addItem(juce::String::fromUTF8("기존 고정 피크 앞 구간"),1);
        targetPolicy.setSelectedId(parent.configuration.filterLatency.targetPrefixPolicy+1,juce::dontSendNotification);
        targetPolicy.onChange=[this]{updateAvailability();};
        addAndMakeVisible(policy);ui::styleComboBox(policy);policy.setComponentID("spatial.latency.policy");
        policy.addItem(juce::String::fromUTF8("기록 앞부분 유지"),1);policy.addItem(juce::String::fromUTF8("제안만 확인 · 제거 안 함"),2);
        policy.addItem(juce::String::fromUTF8("자동 공통 앞부분 제거"),3);policy.addItem(juce::String::fromUTF8("수동 공통 앞부분 제거"),4);
        const auto& timing=parent.configuration.filterLatency;
        policy.setSelectedId(timing.mode+1,juce::dontSendNotification);
        for(auto* slider:{&brirPrePeak,&targetPrePeak,&manualBrir,&manualTarget})addAndMakeVisible(*slider);
        numberStyle(brirPrePeak,0,1000,.1," ms");numberStyle(targetPrePeak,0,1000,.1," ms");
        numberStyle(manualBrir,0,10000,.1," ms");numberStyle(manualTarget,0,10000,.1," ms");
        brirPrePeak.setComponentID("spatial.latency.brirPrePeak");targetPrePeak.setComponentID("spatial.latency.targetPrePeak");
        manualBrir.setComponentID("spatial.latency.manualBrir");manualTarget.setComponentID("spatial.latency.manualTarget");
        brirPrePeak.setValue(timing.brirPrePeakMs,juce::dontSendNotification);targetPrePeak.setValue(timing.targetPrePeakMs,juce::dontSendNotification);
        manualBrir.setValue(timing.manualBrirTrimMs,juce::dontSendNotification);manualTarget.setValue(timing.manualTargetTrimMs,juce::dontSendNotification);
        // Slider display keeps its existing 0.1 ms increment. Quiet projection
        // must not quantise accepted precision or an untouched field in a draft.
        brirPrePeak.onValueChange=[this]{rawBrirPrePeak=brirPrePeak.getValue();};
        targetPrePeak.onValueChange=[this]{rawTargetPrePeak=targetPrePeak.getValue();};
        manualBrir.onValueChange=[this]{rawManualBrir=manualBrir.getValue();};
        manualTarget.onValueChange=[this]{rawManualTarget=manualTarget.getValue();};
        addChildComponent(advanced);advanced.setVisible(inlinePanel&&!alwaysExpanded);advanced.setComponentID("spatial.latency.advanced");
        recommendation.setComponentID("spatial.latency.recommendation");recommendation.setVisible(inlinePanel);recommendation.setJustificationType(juce::Justification::topLeft);
        help.setJustificationType(juce::Justification::topLeft);
        help.setText(juce::String::fromUTF8("BRIR 원본과 저역 교체 응답의 제거 에너지·응답 오차를 분석하며 유의한 프리링잉을 보존합니다. 적용은 준비된 사본만 바꿉니다. 기록 앞부분과 저역 FIR의 21.33 ms 지연은 별개입니다."),juce::dontSendNotification);
        addAndMakeVisible(report);report.setComponentID("spatial.latency.result");report.setMultiLine(true);report.setReadOnly(true);report.setScrollbarsShown(true);
        ui::styleTextEditor(report);
        report.setColour(juce::TextEditor::backgroundColourId,ui::bodyColour());report.setColour(juce::TextEditor::textColourId,ui::textColour());
        setResult(parent.appliedStatus);
        for(auto* button:{&analyse,&applyAutomatic,&apply,&closeButton})addAndMakeVisible(*button);
        ui::styleSecondaryButton(analyse);ui::styleSecondaryButton(closeButton);
        ui::stylePrimaryButton(applyAutomatic);ui::stylePrimaryButton(apply);
        analyse.setTooltip(juce::String::fromUTF8("미적용 초안을 분석해 제안만 확인합니다. 재생과 저장된 설정은 바꾸지 않습니다."));
        applyAutomatic.setTooltip(juce::String::fromUTF8("자동 앞부분 제거 정책을 선택하고 변경 필터를 준비해 적용합니다."));
        apply.setTooltip(juce::String::fromUTF8("현재 앞부분 정책과 값을 반영해 필터를 준비합니다."));
        closeButton.setTooltip(juce::String::fromUTF8("미적용 초안을 버리고 닫습니다. 반영된 설정은 유지합니다."));
        analyse.setComponentID("spatial.latency.analyse");applyAutomatic.setComponentID("spatial.latency.applyAutomatic");apply.setComponentID("spatial.latency.apply");closeButton.setComponentID("spatial.latency.close");
        policy.onChange=[this]{updateAvailability();};advanced.onClick=[this]{updateAvailability();resized();if(inlinePanel&&owner!=nullptr){owner->resized();if(owner->onContentHeightChanged)owner->onContentHeightChanged();}};
        analyse.onClick=[this]{analyseDraft();};
        applyAutomatic.onClick=[this]{policy.setSelectedId(3,juce::dontSendNotification);updateAvailability();commit();};
        apply.onClick=[this]{commit();};closeButton.onClick=[this]{if(inlinePanel){hasAcceptedTiming=false;syncFromConfiguration();return;}dismissFeature(*this);};
        updateAvailability();setSize(820,640);
        if(inlinePanel){
            heading.setText(juce::String::fromUTF8("기록 앞부분 · 프리링잉"),juce::dontSendNotification);closeButton.setButtonText(juce::String::fromUTF8("초안 초기화"));closeButton.setTooltip(juce::String::fromUTF8("현재 초안을 마지막 수락된 값으로 되돌립니다. 재생은 바꾸지 않습니다."));apply.setVisible(false);applyAutomatic.setVisible(false);closeButton.setVisible(false);}
        syncFromConfiguration();
    }
    void syncFromConfiguration()
    {
        if(owner==nullptr)return;
        const auto& t=owner->configuration.filterLatency;
        if(!hasAcceptedTiming||!sameTiming(t,acceptedTiming)){
            acceptedTiming=t;hasAcceptedTiming=true;
            rawBrirPrePeak=t.brirPrePeakMs;rawTargetPrePeak=t.targetPrePeakMs;
            rawManualBrir=t.manualBrirTrimMs;rawManualTarget=t.manualTargetTrimMs;
            policy.setSelectedId(t.mode+1,juce::dontSendNotification);targetPolicy.setSelectedId(t.targetPrefixPolicy+1,juce::dontSendNotification);brirPrePeak.setValue(t.brirPrePeakMs,juce::dontSendNotification);targetPrePeak.setValue(t.targetPrePeakMs,juce::dontSendNotification);
            manualBrir.setValue(t.manualBrirTrimMs,juce::dontSendNotification);manualTarget.setValue(t.manualTargetTrimMs,juce::dontSendNotification);        }
        updateAvailability();resized();
    }
    void setRecommendation(std::shared_ptr<const spatial::SpatialPreparationAnalysis> value)
    {
        analysisSnapshot=std::move(value);
        updateAvailability();if(analysisSnapshot)setResult(spatial::spatialReportText(analysisSnapshot->report));
    }
    int preferredHeight(int width=0) const
    {
        if(!inlinePanel||!alwaysExpanded)return advanced.getToggleState()?700:450;
        if(width<=0)width=std::max(1,getWidth());
        const int textWidth=std::max(1,width-44);
        const auto font=recommendation.getFont().withHeight(std::max(ui::secondaryFontSize,recommendation.getFont().getHeight()));
        const int context=std::max(36,(int)std::ceil(ui::calculateTextHeight(recommendation.getText(),(float)textWidth,font))+8);
        int rows=0;for(const auto* control:std::initializer_list<const juce::Component*>{&policy,&brirPrePeak,&targetPolicy,&targetPrePeak,&manualBrir,&manualTarget})if(control->isVisible())++rows;
        return 36+30+context+rows*(width<760?58:32)+(width<766?76:36)+26+134;
    }
    void setResult(const juce::String& text)
    {
        report.setText(text.isNotEmpty()?text:juce::String::fromUTF8("아직 준비된 결과가 없습니다. 위 값은 초안이며 실제 검출·적용된 제거량이 아닙니다. 분석으로 재생 변경 없이 제안을 확인하세요."),false);
    }
    void paint(juce::Graphics& g)override{if(inlinePanel)ui::paintCard(g,getLocalBounds());else g.fillAll(ui::bodyColour());}
    void resized()override
    {
        auto area=getLocalBounds().reduced(18);heading.setBounds(area.removeFromTop(30));
        const auto row=[&](juce::Label& label,juce::Component& control){if(!control.isVisible())return;const bool stacked=getWidth()<760;auto line=area.removeFromTop(stacked?58:32);if(stacked){label.setBounds(line.removeFromTop(22));control.setBounds(line.removeFromTop(34).reduced(2));}else{label.setBounds(line.removeFromLeft(juce::jmin(300,line.getWidth()*2/5)));control.setBounds(line.reduced(2));}};
        if(inlinePanel)
        {
            const auto font=recommendation.getFont().withHeight(std::max(ui::secondaryFontSize,recommendation.getFont().getHeight()));
            const int context=alwaysExpanded?std::max(36,(int)std::ceil(ui::calculateTextHeight(recommendation.getText(),(float)std::max(1,area.getWidth()-8),font))+8):62;
            recommendation.setBounds(area.removeFromTop(context));advanced.setBounds(alwaysExpanded?juce::Rectangle<int>{}:area.removeFromTop(30));
            if(alwaysExpanded||advanced.getToggleState()){row(policyLabel,policy);row(brirLabel,brirPrePeak);row(targetPolicyLabel,targetPolicy);row(targetLabel,targetPrePeak);row(manualBrirLabel,manualBrir);row(manualTargetLabel,manualTarget);}
            help.setVisible(!alwaysExpanded);heading.setTooltip(help.getText());
            help.setBounds(alwaysExpanded?juce::Rectangle<int>{}:area.removeFromTop(68));
        }
        else
        {
            row(policyLabel,policy);row(brirLabel,brirPrePeak);row(targetPolicyLabel,targetPolicy);row(targetLabel,targetPrePeak);row(manualBrirLabel,manualBrir);row(manualTargetLabel,manualTarget);
            help.setBounds(area.removeFromTop(94));
        }
        if(area.getWidth()<730)
        {
            auto actions=area.removeFromBottom(76);auto inspect=actions.removeFromTop(36);actions.removeFromTop(4);
            analyse.setBounds(inspect.removeFromLeft(inspect.getWidth()/2).reduced(2));applyAutomatic.setBounds(inspect.reduced(2));
            apply.setBounds(actions.removeFromLeft(actions.getWidth()/2).reduced(2));closeButton.setBounds(actions.reduced(2));
        }
        else
        {
            auto actions=area.removeFromBottom(36);closeButton.setBounds(actions.removeFromRight(inlinePanel?130:100).reduced(2));apply.setBounds(actions.removeFromRight(inlinePanel?210:110).reduced(2));
            analyse.setBounds(actions.removeFromLeft(190).reduced(2));applyAutomatic.setBounds(actions.removeFromLeft(190).reduced(2));
        }
        reportLabel.setBounds(area.removeFromTop(26));report.setBounds(area.reduced(0,3));
    }
private:
    void updateAvailability()
    {
        const int mode=policy.getSelectedId()-1;
        brirPrePeak.setEnabled(mode==1||mode==2);targetPrePeak.setEnabled((mode==1||mode==2)&&targetPolicy.getSelectedId()==1);
        targetPolicy.setEnabled(mode==1||mode==2);
        manualBrir.setEnabled(mode==3);manualTarget.setEnabled(mode==3);
        const bool showAdvanced=!inlinePanel||alwaysExpanded||advanced.getToggleState();
        for(auto* control:std::array<juce::Component*,12>{&policyLabel,&policy,&brirLabel,&brirPrePeak,&targetPolicyLabel,&targetPolicy,&targetLabel,&targetPrePeak,&manualBrirLabel,&manualBrir,&manualTargetLabel,&manualTarget})control->setVisible(showAdvanced);
        if(alwaysExpanded)
        {
            const bool legacy=showAdvanced&&(mode==1||mode==2)&&targetPolicy.getSelectedId()==1;
            targetLabel.setVisible(legacy);targetPrePeak.setVisible(legacy);
            for(auto* control:std::initializer_list<juce::Component*>{&manualBrirLabel,&manualBrir,&manualTargetLabel,&manualTarget})control->setVisible(showAdvanced&&mode==3);
            resized();
        }
        if(inlinePanel&&owner)
        {
            if(owner->onBrirSourceEdited)
            {
                apply.setTooltip(juce::String::fromUTF8("현재 앞부분 정책과 값을 반영합니다. 현재 응답의 Armed와 실제 재생 적용은 별도입니다."));
                applyAutomatic.setTooltip(juce::String::fromUTF8("자동 공통 앞부분 제거 정책을 반영합니다. 실제 재생은 바꾸지 않습니다."));
            }
            const auto& prep=owner->configuration.brirPreparation;
            const auto name=prep.bassTargetFile==spatial::builtInBassTarget?juce::String(juce::String::fromUTF8("내장 Surrey FC"))
                :juce::File::isAbsolutePath(prep.bassTargetFile)?juce::File(prep.bassTargetFile).getFileName():prep.bassTargetFile;
            recommendation.setText(juce::String::fromUTF8("BRIR: 모든 귀·방향의 공통 앞부분. 저역 응답: ")
                +(prep.bassEnabled?name+juce::String::fromUTF8(" (채널 ")+juce::String(prep.bassTargetChannel+1)+")":juce::String(juce::String::fromUTF8("저역 교체 꺼짐"))),juce::dontSendNotification);
            recommendation.setTooltip(prep.bassTargetFile);
            if(owner->onBrirPreparationLayoutChanged)owner->onBrirPreparationLayoutChanged();
        }
    }
public:
    bool readDraft(spatial::FilterLatencySettings& timing,spatial::HeadphoneRoomSettings& room)
    {
        if(owner==nullptr)return false;
        timing=owner->configuration.filterLatency;room=owner->configuration.headphoneRoom;
        timing.mode=policy.getSelectedId()-1;timing.brirPrePeakMs=rawBrirPrePeak;timing.targetPrePeakMs=rawTargetPrePeak;
        timing.targetPrefixPolicy=targetPolicy.getSelectedId()-1;
        timing.manualBrirTrimMs=rawManualBrir;timing.manualTargetTrimMs=rawManualTarget;
        if(spatial::validFilterLatencySettings(timing)&&spatial::validHeadphoneRoomSettings(room))return true;
        setResult(juce::String::fromUTF8("앞부분 설정이 유효하지 않습니다. 변경을 적용하지 않았습니다."));return false;
    }
private:
    void analyseDraft()
    {
        spatial::FilterLatencySettings timing;spatial::HeadphoneRoomSettings room;
        if(!readDraft(timing,room))return;
        if(!owner->onAnalyseLatency){setResult(juce::String::fromUTF8("현재 분석을 사용할 수 없습니다. 재생과 설정은 유지됩니다."));return;}
        setResult(juce::String::fromUTF8("앞부분 초안을 분석 중입니다. 재생과 저장된 설정은 유지됩니다."));
        owner->onAnalyseLatency(timing,room);
    }
    void commit()
    {
        spatial::FilterLatencySettings timing;spatial::HeadphoneRoomSettings room;
        if(!readDraft(timing,room))return;
        if(owner->setFilterLatencyOptions(timing,room))setResult((owner->onBrirSourceEdited
            ?juce::String::fromUTF8("앞부분 설정을 반영했습니다. 현재 응답은 다시 Arm해야 합니다. 실제 재생은 유지됩니다.\n\n최근 처리 기록:\n")
            :juce::String::fromUTF8("선택한 앞부분 정책으로 준비 중입니다. 새 결과가 준비될 때까지 현재 재생을 유지합니다.\n\n마지막 적용 결과:\n"))+owner->appliedStatus);
        else setResult(juce::String::fromUTF8("앞부분 설정이 유효하지 않습니다. 변경을 적용하지 않았습니다."));
    }
    static bool sameTiming(const spatial::FilterLatencySettings& a,const spatial::FilterLatencySettings& b) noexcept
    {
        const auto same=[](double x,double y){return std::memcmp(&x,&y,sizeof(double))==0;};
        return a.mode==b.mode&&a.targetPrefixPolicy==b.targetPrefixPolicy
            &&same(a.brirPrePeakMs,b.brirPrePeakMs)&&same(a.targetPrePeakMs,b.targetPrePeakMs)
            &&same(a.manualBrirTrimMs,b.manualBrirTrimMs)&&same(a.manualTargetTrimMs,b.manualTargetTrimMs);
    }
    juce::Component::SafePointer<SpatializerComponent> owner;bool inlinePanel=false,alwaysExpanded=false,hasAcceptedTiming=false;
    spatial::FilterLatencySettings acceptedTiming;
    double rawBrirPrePeak=0,rawTargetPrePeak=0,rawManualBrir=0,rawManualTarget=0;
    std::shared_ptr<const spatial::SpatialPreparationAnalysis> analysisSnapshot;
    juce::Label recommendation,heading,policyLabel{{},juce::String::fromUTF8("기록 앞부분 정책")},brirLabel{{},juce::String::fromUTF8("BRIR 직접음 피크 앞 보존")},targetLabel{{},juce::String::fromUTF8("기존 저역 피크 앞 보존")},
        manualBrirLabel{{},juce::String::fromUTF8("BRIR 앞부분 수동 제거")},manualTargetLabel{{},juce::String::fromUTF8("저역 응답 앞부분 수동 제거")},targetPolicyLabel{{},juce::String::fromUTF8("저역 프리링잉 분석")},help,reportLabel{{},juce::String::fromUTF8("최근 결과 · 검출 제안과 적용 제거량")};
    juce::ComboBox policy,targetPolicy;juce::Slider brirPrePeak,targetPrePeak,manualBrir,manualTarget;
    juce::ToggleButton advanced{juce::String::fromUTF8("고급 · 기록 앞부분")};
    juce::TextEditor report;juce::TextButton analyse{juce::String::fromUTF8("분석 · 제안 확인")},applyAutomatic{juce::String::fromUTF8("자동 제거 적용")},apply{juce::String::fromUTF8("설정 적용")},closeButton{juce::String::fromUTF8("닫기")};
};

class SpatializerComponent::SourcePreparationPopup final : public juce::Component
{
public:
    explicit SourcePreparationPopup(SpatializerComponent& parent, bool embedded = false,
                                    bool separateDecayPanel = false):owner(&parent),inlinePanel(embedded),hideDecay(separateDecayPanel)
    {
        setComponentID("spatial.preparation.editor");
        for(auto* label:{&heading,&chain,&lowLabel,&highLabel,&channelLabel,&sourceNote,&status})
        {addAndMakeVisible(*label);labelStyle(*label);}
        heading.setText(juce::String::fromUTF8("BRIR 소스 전처리"),juce::dontSendNotification);heading.setFont(juce::FontOptions(22.0f,juce::Font::bold));
        chain.setText(juce::String::fromUTF8("BRIR 전처리 → 가상 소스 MIMO → HRIR·공간 재구성"),juce::dontSendNotification);
        for(auto* toggle:{&align,&bass,&binaural})
        {
            addAndMakeVisible(*toggle);toggle->setColour(juce::ToggleButton::textColourId,ui::textColour());
            toggle->setColour(juce::ToggleButton::tickColourId,ui::textColour());
            toggle->setColour(juce::ToggleButton::tickDisabledColourId,ui::textColour().withAlpha(.4f));
        }
        binaural.setComponentID("spatial.preparation.binauralMimo");
        binaural.setTooltip(juce::String::fromUTF8("48 kHz 측정 BRIR 2~16방향의 양쪽 귀를 함께 계산해 저역 잔향을 줄입니다. LFE는 유지합니다. 가상 소스 ORIR 보정과 함께 쓸 수 없습니다."));
        binaural.onClick=[this]{updateAvailability();};
        align.setComponentID("spatial.preparation.align");
        align.setTooltip(juce::String::fromUTF8("부호를 포함한 초기 파형 특징과 동측 에너지를 맞추고 반대쪽 타이밍을 평균합니다. 게인과 전체 잔향은 유지하며 불확실한 대응은 상세 보고서에 표시합니다. 정렬된 파일은 끄세요. 저역 교체와 가상 소스 MIMO 전에 적용됩니다."));
        bass.setComponentID("spatial.preparation.bass");
        const auto& settings=parent.configuration.brirPreparation;
        align.setEnabled(true);align.setToggleState(settings.alignDirectSound,juce::dontSendNotification);bass.setToggleState(settings.bassEnabled,juce::dontSendNotification);
        for(auto* slider:{&low,&high,&channel})addAndMakeVisible(*slider);
        numberStyle(low,20,1000,0," Hz");numberStyle(high,20,2000,0," Hz");numberStyle(channel,1,1024,1);
        low.setNumDecimalPlacesToDisplay(2);high.setNumDecimalPlacesToDisplay(2);
        low.setComponentID("spatial.preparation.low");high.setComponentID("spatial.preparation.high");channel.setComponentID("spatial.preparation.targetChannel");
        low.setValue(settings.crossoverLowHz,juce::dontSendNotification);high.setValue(settings.crossoverHighHz,juce::dontSendNotification);channel.setValue(settings.bassTargetChannel+1,juce::dontSendNotification);
        addAndMakeVisible(targetSource);targetSource.setComponentID("spatial.preparation.targetSource");targetSource.addItem(juce::String::fromUTF8("내장: Surrey 청취실 저역"),1);targetSource.addItem(juce::String::fromUTF8("사용자 목표 WAV"),2);
        addAndMakeVisible(target);target.setComponentID("spatial.preparation.target");setTargetSource(settings.bassTargetFile);
        targetSource.onChange=[this]{target.setText(targetSource.getSelectedId()==1?juce::String::fromUTF8("Surrey 저역 관리 FC | 피크 앞 2 ms"):customTarget,false);updateAvailability();};
        ui::styleSingleLineTextEditor(target);
        target.setTextToShowWhenEmpty(juce::String::fromUTF8("목표 공간 임펄스 WAV"),ui::textColour());
        target.setTooltip(juce::String::fromUTF8("저역 교체에 사용할 목표 공간 임펄스입니다. 준비 작업에서 WAV 내용과 채널을 검사합니다. 채널 번호는 1부터 시작합니다."));
        for(auto* button:{&attach,&decay,&latency,&browse,&clear,&accept,&cancel})addAndMakeVisible(*button);
        for(auto* button:{&attach,&decay,&latency,&browse,&cancel})ui::styleSecondaryButton(*button);
        ui::styleDangerButton(clear);ui::stylePrimaryButton(accept);
        clear.setTooltip(juce::String::fromUTF8("이 편집기의 저역 목표 경로를 지웁니다. WAV 파일은 유지합니다."));
        accept.setTooltip(juce::String::fromUTF8("이 소스 전처리 설정을 렌더러 구성에 반영합니다."));
        cancel.setTooltip(juce::String::fromUTF8("이 편집기의 변경을 반영하지 않고 닫습니다. 다른 편집기에서 반영한 값은 유지합니다."));
        attach.setComponentID("spatial.preparation.attach");decay.setComponentID("spatial.preparation.decay");
        latency.setComponentID("spatial.preparation.latency");latency.onClick=[this]{if(owner!=nullptr)owner->showLatencyPopup();};
        accept.setComponentID("spatial.preparation.accept");cancel.setComponentID("spatial.preparation.cancel");
        sourceNote.setJustificationType(juce::Justification::topLeft);status.setJustificationType(juce::Justification::topLeft);
        sourceNote.setText(juce::String::fromUTF8("선택한 주파수 의존 무향 감쇠로 ORIR 직접음을 추출하고 귀 쌍마다 공통 보정을 설계합니다. 실제 재생 공간의 출력 보정과는 별도입니다."),juce::dontSendNotification);
        attach.onClick=[this]{if(owner!=nullptr)owner->showImpulseBatchImport();};
        decay.onClick=[this]{if(owner!=nullptr)owner->showEtcPopup();};
        bass.onClick=[this]{updateAvailability();};
        low.onValueChange=[this]{updateAvailability();};high.onValueChange=[this]{updateAvailability();};target.onTextChange=[this]{if(targetSource.getSelectedId()==2)customTarget=target.getText().trim();updateAvailability();};
        browse.onClick=[this]
        {
            chooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("저역 목표 공간 임펄스"),juce::File(),"*.wav;*.wave");
            const juce::Component::SafePointer<SourcePreparationPopup> safe(this);
            chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
                [safe](const juce::FileChooser& selected){if(safe!=nullptr&&selected.getResult()!=juce::File()){safe->targetSource.setSelectedId(2,juce::dontSendNotification);safe->customTarget=selected.getResult().getFullPathName();safe->target.setText(safe->customTarget,false);safe->updateAvailability();}});
        };
        clear.onClick=[this]{targetSource.setSelectedId(2,juce::dontSendNotification);customTarget.clear();target.clear();updateAvailability();};
        accept.onClick=[this]
        {
            if(owner==nullptr){close();return;}
            if(!owner->isEnabled()||owner->configuration.correctionMode==1||owner->configuration.correctionMode==2)return;
            const auto settings=draftSettings();
            if(owner->setBrirPreparationOptions(settings))close();
            else status.setText(juce::String::fromUTF8("적용 전에 목표 채널과 크로스오버 주파수를 확인하세요."),juce::dontSendNotification);
        };
        cancel.onClick=[this]{if(inlinePanel){configKey.clear();syncFromConfiguration();}else close();};updateAvailability();setSize(820,714);
        if(inlinePanel){heading.setText(juce::String::fromUTF8("정렬·저역 교체·양귀 MIMO"),juce::dontSendNotification);for(auto* b:{&attach,&latency,&cancel})b->setVisible(false);chain.setVisible(false);sourceNote.setVisible(false);decay.setVisible(!separateDecayPanel);decay.setButtonText(juce::String::fromUTF8("직접음 추출..."));accept.setVisible(false);}
        syncFromConfiguration();
    }
    spatial::BrirSourcePreparationSettings draftSettings() const
    {
        auto settings=owner->configuration.brirPreparation;
        settings.binauralMimo=binaural.getToggleState();if(owner->configuration.measuredYawPoses.empty())settings.alignDirectSound=align.getToggleState();settings.bassEnabled=bass.getToggleState();
        settings.crossoverLowHz=low.getValue();settings.crossoverHighHz=high.getValue();
        settings.bassTargetFile=targetSpecification();settings.bassTargetChannel=targetSource.getSelectedId()==1?0:(int)channel.getValue()-1;
        return settings;
    }
    void syncFromConfiguration()
    {
        if(owner==nullptr)return;
        const auto& t=owner->configuration.brirPreparation;
        const auto key=juce::String((int)owner->configuration.measuredYawPoses.empty())+"|"+juce::String((int)t.binauralMimo)+"|"+juce::String((int)t.alignDirectSound)+"|"+juce::String((int)t.bassEnabled)+"|"+juce::String(t.crossoverLowHz,17)+"|"+juce::String(t.crossoverHighHz,17)+"|"+t.bassTargetFile+"|"+juce::String(t.bassTargetChannel)+"|"+juce::String(owner->configuration.correctionMode)+"|"+juce::String(owner->configuration.correctionUpperHz,17)+"|"+juce::String(owner->configuration.fdwCycles,17)+"|"+juce::String((int)owner->configuration.sourceMimoSharedReference)+"|"+owner->configuration.sourceMimoFile+"|"+owner->configuration.sourceMimoSha256;
        if(key==configKey)return;configKey=key;
        binaural.setToggleState(t.binauralMimo,juce::dontSendNotification);
        align.setEnabled(true);align.setToggleState(owner->configuration.measuredYawPoses.empty()&&t.alignDirectSound,juce::dontSendNotification);bass.setToggleState(t.bassEnabled,juce::dontSendNotification);
        low.setValue(t.crossoverLowHz,juce::dontSendNotification);high.setValue(t.crossoverHighHz,juce::dontSendNotification);channel.setValue(t.bassTargetChannel+1,juce::dontSendNotification);setTargetSource(t.bassTargetFile);updateAvailability();
    }
    int preferredHeight(int width) const
    {
        const auto font=status.getFont().withHeight(std::max(ui::secondaryFontSize,status.getFont().getHeight()));
        return 370+(status.getText().isEmpty()?0:(int)std::ceil(ui::calculateTextHeight(status.getText(),(float)std::max(1,width-44),font))+10);
    }
    void paint(juce::Graphics& g)override{if(inlinePanel)ui::paintCard(g,getLocalBounds());else g.fillAll(ui::bodyColour());}
    void resized()override
    {
        auto area=getLocalBounds().reduced(18);heading.setBounds(area.removeFromTop(30));chain.setBounds(inlinePanel?juce::Rectangle<int>{}:area.removeFromTop(28));
        const auto row=[&](juce::Label& label,juce::Slider& slider){auto line=area.removeFromTop(32);label.setBounds(line.removeFromLeft(240));slider.setBounds(line.removeFromLeft(210).reduced(2));};
        sourceNote.setBounds(inlinePanel?juce::Rectangle<int>{}:area.removeFromTop(72));
        align.setBounds(area.removeFromTop(32));binaural.setBounds(area.removeFromTop(32));bass.setBounds(area.removeFromTop(32));
        auto crossover=area.removeFromTop(34);
        auto lower=crossover.removeFromLeft((crossover.getWidth()-14)/2);crossover.removeFromLeft(14);
        lowLabel.setBounds(lower.removeFromLeft(125));low.setBounds(lower.reduced(2));
        highLabel.setBounds(crossover.removeFromLeft(125));high.setBounds(crossover.reduced(2));
        targetSource.setBounds(area.removeFromTop(34).reduced(2));auto file=area.removeFromTop(34);clear.setBounds(file.removeFromRight(72).reduced(2));browse.setBounds(file.removeFromRight(90).reduced(2));target.setBounds(file.reduced(2));row(channelLabel,channel);
        auto actions=area.removeFromBottom(36);if(!inlinePanel)cancel.setBounds(actions.removeFromRight(100).reduced(2));accept.setBounds(actions.removeFromRight(inlinePanel?220:170).reduced(2));
        auto tools=area.removeFromTop(38);
        if(!inlinePanel)attach.setBounds(tools.removeFromLeft(240).reduced(2));
        decay.setBounds(tools.removeFromLeft(185).reduced(2));
        if(!inlinePanel)latency.setBounds(tools.removeFromLeft(150).reduced(2));
        status.setBounds(area.reduced(0,5));
    }
private:
    void close(){if(!inlinePanel)dismissFeature(*this);}
    void updateAvailability()
    {
        if(owner==nullptr)return;
        const bool mimo=owner->configuration.correctionMode>=3;
        const bool retired=owner->configuration.correctionMode==1||owner->configuration.correctionMode==2;
        // MIMO owns its own editor and apply operation. This page never edits
        // its recipe, artifact identity, mode, or shared-reference admission.
        const bool yaw=!owner->configuration.measuredYawPoses.empty();
        align.setEnabled(!yaw);bass.setEnabled(true);
        align.setTooltip(yaw?juce::String::fromUTF8("각도별 실측의 양귀 시간 차이를 유지하기 위해 정렬을 껐습니다."):
            juce::String::fromUTF8("직접음의 대응 피크를 맞추고 반대쪽 귀의 타이밍을 평균합니다. 이미 정렬한 파일은 끄세요."));
        binaural.setEnabled(binaural.getToggleState()||(!mimo&&!retired));
        chain.setText(juce::String::fromUTF8("BRIR 전처리 → 가상 소스 MIMO → HRIR·공간 재구성"),juce::dontSendNotification);
        sourceNote.setText(mimo
            ?juce::String::fromUTF8("전처리한 BRIR에 가상 소스 MIMO를 적용합니다. 전처리를 바꾸면 해당 응답으로 MIMO를 다시 생성·검토·적용하세요. 재검증이 끝날 때까지 마지막 정상 재생을 유지합니다.")
            :juce::String::fromUTF8("헤드폰용 측정 BRIR의 정렬과 저역 교체를 설정합니다. 가상 소스 MIMO의 설계·적용과 실제 출력 채널 보정은 각각의 편집 화면에서 관리합니다."),juce::dontSendNotification);
        heading.setTooltip(sourceNote.getText());
        decay.setVisible(!hideDecay);
        const bool on=bass.getToggleState(),user=targetSource.getSelectedId()==2;
        for(auto* slider:{&low,&high})slider->setEnabled(on);
        channel.setEnabled(on&&user);targetSource.setEnabled(on);
        target.setEnabled(on&&user);target.setReadOnly(!user);browse.setEnabled(on&&user);clear.setEnabled(on);
        const bool valid=!on||(low.getValue()<high.getValue()&&targetSpecification().isNotEmpty());
        accept.setEnabled(!retired&&valid&&!(mimo&&binaural.getToggleState()));
        status.setText(retired
            ?juce::String::fromUTF8("저장된 소스 보정은 지원 종료 상태입니다. 마지막 정상 재생 결과를 유지합니다.")
            :mimo
            ?juce::String::fromUTF8("가상 소스 MIMO 연결됨 · 양귀 저역 MIMO를 쓰려면 가상 소스 보정을 먼저 끄세요.")
            :valid?(inlinePanel?juce::String{}:juce::String::fromUTF8("설정 반영 뒤 원본을 준비합니다. 재생 적용과 프로젝트 저장은 별도입니다."))
            :juce::String::fromUTF8("목표 WAV를 선택하고 크로스오버 시작 주파수를 끝 주파수보다 낮게 설정하세요."),juce::dontSendNotification);
        resized();
        if(inlinePanel&&owner->onBrirPreparationLayoutChanged)owner->onBrirPreparationLayoutChanged();
    }
    juce::String targetSpecification()const{return targetSource.getSelectedId()==1?juce::String(spatial::builtInBassTarget):target.getText().trim();}
    void setTargetSource(const juce::String& source){const bool built=source==spatial::builtInBassTarget;targetSource.setSelectedId(built?1:2,juce::dontSendNotification);if(!built)customTarget=source;target.setText(built?juce::String::fromUTF8("Surrey 저역 관리 FC | 피크 앞 2 ms"):source,false);}
    juce::Component::SafePointer<SpatializerComponent> owner;bool inlinePanel=false,hideDecay=false;juce::String configKey,customTarget;juce::ComboBox targetSource;
    juce::Label heading,chain,
        lowLabel{{},juce::String::fromUTF8("크로스오버 시작")},highLabel{{},juce::String::fromUTF8("크로스오버 끝")},channelLabel{{},juce::String::fromUTF8("목표 WAV 채널")},sourceNote,status;
    juce::ToggleButton binaural{juce::String::fromUTF8("양귀 저역 MIMO · 20–150 Hz 잔향 보정")};
    juce::ToggleButton align{juce::String::fromUTF8("대응 피크·귀 쌍 ITD 정렬")},bass{juce::String::fromUTF8("저역을 목표 공간 응답으로 교체")};
    juce::Slider low,high,channel;juce::TextEditor target;
    juce::TextButton attach{juce::String::fromUTF8("BRIR·ORIR 연결...")},decay{juce::String::fromUTF8("감쇠...")},latency{juce::String::fromUTF8("지연...")},browse{juce::String::fromUTF8("찾아보기...")},clear{juce::String::fromUTF8("지우기")},accept{juce::String::fromUTF8("설정 반영")},cancel{juce::String::fromUTF8("취소")};
    std::unique_ptr<juce::FileChooser> chooser;
};

// A separate source-domain surface keeps MIMO state/actions out of the
// headphone-only preparation worksheet while retaining the real designer.
class SpatializerComponent::SourceMimoPanel final : public juce::Component, public ui::InlineContentHeight
{
public:
    SourceMimoPanel(SpatializerComponent& parent,std::unique_ptr<MimoDesigner> content,bool embedded)
        :owner(&parent),designer(std::move(content))
    {
        setComponentID("spatial.sourceMimo.panel");
        addAndMakeVisible(summary);labelStyle(summary);
        summary.setJustificationType(juce::Justification::topLeft);
        summary.setMinimumHorizontalScale(1.f);summary.setComponentID("spatial.sourceMimo.summary");
        addAndMakeVisible(disable);ui::styleSecondaryButton(disable);
        disable.setComponentID("spatial.sourceMimo.disable");
        disable.setTooltip(juce::String::fromUTF8("소스 MIMO를 해제한 BRIR을 준비합니다. 설계 설정과 생성 파일은 유지하며 공간 구성 적용 전까지 현재 재생을 유지합니다."));
        disable.onClick=[this]
        {
            if(!owner||!owner->isEnabled()||!owner->sourceMimoEnvironmentAvailable())return;
            const auto safeOwner=owner;const juce::Component::SafePointer<SourceMimoPanel> safePanel(this);
            safeOwner->configuration.correctionMode=0;safeOwner->edited(false,true);
            if(safeOwner)safeOwner->prepareBrirSource();
            if(safePanel)safePanel->refresh();
        };
        designer->setEmbeddedMode(embedded);
        if(embedded)designer->setPreferredContentSizeChangedCallback([this]
        {
            if(auto* host=findParentComponentOfClass<ui::InlineFeatureHost>())host->resized();
        });
        addAndMakeVisible(*designer);refresh();setSize(420,980);
    }
    void refresh()
    {
        if(!owner)return;
        const auto& c=owner->configuration;
        auto detail=(c.correctionMode>=3
            ?juce::String::fromUTF8("소스 MIMO 구성: 켜짐 · ")+(c.correctionMode==4?juce::File(c.sourceMimoFile).getFileName():juce::String::fromUTF8("기존 빠른 설계"))
            :c.correctionMode==0?juce::String::fromUTF8("소스 MIMO 구성: 꺼짐")
            :juce::String::fromUTF8("저장된 소스 보정: 지원 종료 · 새 MIMO 설계 또는 해제 필요"))
            +juce::String::fromUTF8("\n생성·검토 뒤 명시적으로 적용하세요. 실제 설치 완료는 공간·재생 상태에서 확인합니다. 물리 출력 보정은 별도입니다.");
        if(c.correctionMode==4)
            detail+=juce::String::fromUTF8("\nArtifact: ")+c.sourceMimoFile+"\nSHA-256: "+c.sourceMimoSha256;
        summary.setText(c.correctionMode>=3?juce::String::fromUTF8("소스 MIMO: 켜짐")
            :c.correctionMode==0?juce::String::fromUTF8("소스 MIMO: 꺼짐")
            :juce::String::fromUTF8("소스 MIMO: 교체 필요"),juce::dontSendNotification);
        disable.setEnabled(owner->isEnabled()&&owner->sourceMimoEnvironmentAvailable()&&c.correctionMode!=0);
        summary.setTooltip(detail);summary.setDescription(detail);
        if(getWidth()>0)resized();
    }
    int preferredInlineHeight(int width) const override
    {
        const int areaWidth=std::max(1,width-16);
        const bool stacked=areaWidth<360;
        const int textWidth=std::max(1,areaWidth-(stacked?0:164)-summary.getBorderSize().getLeftAndRight());
        const int headingHeight=std::max(34,(int)std::ceil(ui::calculateTextHeight(summary.getText(),(float)textWidth,summary.getFont()))+summary.getBorderSize().getTopAndBottom()+6);
        return 16+headingHeight+(stacked?40:0)+4+designer->getPreferredContentHeight(areaWidth);
    }
    void resized()override
    {
        if(getWidth()<=0||getHeight()<=0)return;
        auto area=getLocalBounds().reduced(8);
        const bool stacked=area.getWidth()<360;
        const int summaryWidth=std::max(1,area.getWidth()-(stacked?0:164));
        const auto border=summary.getBorderSize();
        const int summaryHeight=std::max(34,(int)std::ceil(ui::calculateTextHeight(summary.getText(),
            (float)std::max(1,summaryWidth-border.getLeftAndRight()),summary.getFont()))+border.getTopAndBottom()+6);
        auto top=area.removeFromTop(summaryHeight);
        if(stacked)
        {
            summary.setBounds(top);area.removeFromTop(6);
            disable.setBounds(area.removeFromTop(34).removeFromLeft(152));
        }
        else
        {
            disable.setBounds(top.removeFromRight(152).withHeight(34));top.removeFromRight(12);summary.setBounds(top);
        }
        area.removeFromTop(4);designer->setBounds(area);
    }
private:
    juce::Component::SafePointer<SpatializerComponent> owner;
    std::unique_ptr<MimoDesigner> designer;juce::Label summary;
    juce::TextButton disable{juce::String::fromUTF8("소스 MIMO 해제")};
};

class SpatializerComponent::PreparationPanel final : public juce::Component
{
public:
    explicit PreparationPanel(SpatializerComponent& owner):source(owner,true),prefix(owner,true,true)
    {
        setComponentID("spatial.preparation.panel");
        addAndMakeVisible(source);addAndMakeVisible(prefix);
    }
    void select(bool)
    {
        resized();
        // Retained callers can reveal this one surface without selecting,
        // rebuilding or committing either independent draft.
    }
    int preferredHeight(int width) const
    {
        if(width>=1536){const int column=(width-16)/2;return std::max(source.preferredHeight(column),prefix.preferredHeight(column));}
        return source.preferredHeight(width)+16+prefix.preferredHeight(width);
    }
    bool acceptDraft(SpatializerComponent& owner)
    {
        auto settings=source.draftSettings();
        if(settings.binauralMimo&&owner.configuration.correctionMode!=0)
        {
            setResult(juce::String::fromUTF8("양귀 저역 MIMO와 가상 소스 ORIR 보정 중 하나만 선택하세요."));
            return false;
        }
        settings.bassTargetFile=settings.bassTargetFile.trim();
        spatial::FilterLatencySettings timing;
        spatial::HeadphoneRoomSettings room;
        if(!prefix.readDraft(timing,room))return false;
        if(!spatial::validBrirSourcePreparationSettings(settings)||settings.bassTargetFile.length()>32768
            ||(settings.bassEnabled&&settings.bassTargetFile.isEmpty())||owner.configuration.correctionMode==1
            ||owner.configuration.correctionMode==2)
        {
            setResult(juce::String::fromUTF8("적용할 수 없습니다. 저역 목표와 크로스오버 설정을 확인하세요."));
            return false;
        }
        const auto prior=spatial::brirSourceRecipe(owner.configuration);
        owner.configuration.brirPreparation=settings;
        owner.configuration.filterLatency=timing;
        if(prior!=spatial::brirSourceRecipe(owner.configuration))
        {
            if(owner.onBrirSourceEdited)owner.onBrirSourceEdited();
            else owner.edited(false,true);
        }
        return true;
    }
    void sync(){source.syncFromConfiguration();prefix.syncFromConfiguration();}
    void setResult(const juce::String& text){prefix.setResult(text);}
    void setAnalysis(std::shared_ptr<const spatial::SpatialPreparationAnalysis> data){prefix.setRecommendation(std::move(data));}
    void resized() override
    {
        auto area=getLocalBounds();
        if(getWidth()>=1536)
        {
            auto left=area.removeFromLeft((area.getWidth()-16)/2);area.removeFromLeft(16);
            source.setBounds(left.withHeight(source.preferredHeight(left.getWidth())));
            prefix.setBounds(area.withHeight(prefix.preferredHeight(area.getWidth())));
        }
        else
        {
            source.setBounds(area.removeFromTop(source.preferredHeight(area.getWidth())));area.removeFromTop(16);
            prefix.setBounds(area.withHeight(prefix.preferredHeight(area.getWidth())));
        }
    }
private:
    SourcePreparationPopup source;
    LatencyPopup prefix;
};


ui::InlineFeaturePresenter* SpatializerComponent::inlineEditorHost() const
{
    // The mounted preparation panel identifies its presenter. Cross-casting the
    // header-only interface keeps independent diagnostics free of Renderer symbols.
    for(juce::Component* parent=rendererPreparation.getComponent();parent;parent=parent->getParentComponent())
        if(auto* host=dynamic_cast<ui::InlineFeaturePresenter*>(parent);host&&host->isInlineFeatureMode())return host;
    return nullptr;
}
bool SpatializerComponent::showInlineEditor(std::unique_ptr<juce::Component>& content,const juce::String& title)
{
    if(auto* host=inlineEditorHost())
    {
        if(isEnabled())host->showFeatureEditor(std::move(content),title);
        content.reset();return true; // A locked B host must never fall back to a popup.
    }
    return false;
}
void SpatializerComponent::closeMimoDesigner()
{
    mimoWindow.reset();
    if(inlineMimoEditor)if(auto* host=inlineEditorHost())host->invalidateFeatureEditors();
}

class SpatializerComponent::VoicingPopup final : public juce::Component
{
public:
    explicit VoicingPopup (SpatializerComponent& parent) : owner (&parent)
    {
        setComponentID ("spatial.voicing.editor");
        for (auto* label : { &heading, &modeLabel, &cutoffLabel, &windowLabel, &bassGainLabel,
                             &ambienceGainLabel, &decayLabel, &donorLabel, &explanation })
        { addAndMakeVisible (*label); labelStyle (*label); }
        heading.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        heading.setText ("Headphone BRIR sound", juce::dontSendNotification);
        addAndMakeVisible (mode); ui::styleComboBox (mode); mode.setComponentID ("spatial.voicing.mode");
        mode.addItem ("Off - original BRIR processing", 1);
        mode.addItem ("Tight virtual bass", 2);
        mode.addItem ("Original-room bass ambience", 3);
        mode.addItem ("Donor-room bass ambience", 4);
        addAndMakeVisible (phase); phase.setComponentID ("spatial.voicing.phase");
        const auto& setting = parent.configuration.headphoneVoicing;
        mode.setSelectedId (setting.mode + 1, juce::dontSendNotification);
        phase.setToggleState (setting.directMinimumPhase, juce::dontSendNotification);
        for (auto* slider : { &cutoff, &window, &bassGain, &ambienceGain, &decay }) addAndMakeVisible (*slider);
        numberStyle (cutoff, 40, 250, 1, " Hz"); numberStyle (window, 1, 10, .1, " ms");
        numberStyle (bassGain, -12, 12, .5, " dB"); numberStyle (ambienceGain, -24, 6, .5, " dB");
        numberStyle (decay, 100, 2000, 10, " ms");
        cutoff.setComponentID ("spatial.voicing.cutoff"); window.setComponentID ("spatial.voicing.window");
        bassGain.setComponentID ("spatial.voicing.bassGain"); ambienceGain.setComponentID ("spatial.voicing.ambienceGain");
        decay.setComponentID ("spatial.voicing.decay");
        cutoff.setValue (setting.bassHz, juce::dontSendNotification); window.setValue (setting.directWindowMs, juce::dontSendNotification);
        bassGain.setValue (setting.bassGainDb, juce::dontSendNotification); ambienceGain.setValue (setting.ambienceGainDb, juce::dontSendNotification);
        decay.setValue (setting.decayMs, juce::dontSendNotification);
        bassGain.setTooltip ("One virtual direct-bass level is shared across directions and both ears; this is not per-ear EQ.");
        phase.setTooltip ("Only the short direct-sound window is a minimum-phase candidate. Unsafe candidates are rejected; later measured reflections remain.");
        addAndMakeVisible (donor); donor.setComponentID ("spatial.voicing.donor");
        donor.setText (parent.configuration.headphoneVoicingDonorFile, false);
        donor.setTextToShowWhenEmpty ("Choose a stereo 48 kHz room impulse WAV", ui::textColour());
        donor.setTooltip ("Validated on the generation worker. One common donor normalization preserves stereo tail differences.");
        for (auto* button : { &browse, &clear, &accept, &cancel }) addAndMakeVisible (*button);
        ui::styleSecondaryButton (browse); ui::styleSecondaryButton (cancel);
        ui::styleDangerButton (clear); ui::stylePrimaryButton (accept);
        clear.setTooltip ("Clear the donor-room path in this dialog. The WAV file is kept.");
        accept.setTooltip ("Use this BRIR sound profile in the Renderer configuration.");
        cancel.setTooltip ("Close without accepting the values in this dialog.");
        accept.setComponentID ("spatial.voicing.accept"); cancel.setComponentID ("spatial.voicing.cancel");
        browse.setComponentID ("spatial.voicing.browse");
        browse.onClick = [this]
        {
            if (chooser != nullptr) return;
            chooser = std::make_unique<juce::FileChooser> ("Donor-room stereo IR (48 kHz)", juce::File(), "*.wav");
            const juce::Component::SafePointer<VoicingPopup> safe (this);
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [safe] (const juce::FileChooser& selected)
                {
                    if (safe == nullptr) return;
                    const auto file = selected.getResult();
                    safe->chooser.reset();
                    if (safe != nullptr && file != juce::File()) safe->donor.setText (file.getFullPathName(), true);
                });
        };
        clear.onClick = [this] { donor.clear(); updateAvailability(); };
        mode.onChange = [this] { updateAvailability(); };
        phase.onClick = [this] { updateAvailability(); };
        donor.onTextChange = [this] { updateAvailability(); };
        accept.onClick = [this]
        {
            if (owner == nullptr) { close(); return; }
            auto settings = owner->configuration.headphoneVoicing;
            settings.mode = mode.getSelectedId() - 1; settings.directMinimumPhase = phase.getToggleState();
            settings.bassHz = cutoff.getValue(); settings.directWindowMs = window.getValue();
            settings.bassGainDb = bassGain.getValue(); settings.ambienceGainDb = ambienceGain.getValue(); settings.decayMs = decay.getValue();
            if (owner->setHeadphoneVoicingOptions (settings, donor.getText().trim())) close();
        };
        cancel.onClick = [this] { close(); };
        explanation.setComponentID ("spatial.voicing.explanation");
        explanation.setJustificationType (juce::Justification::topLeft);
        ui::applyThemeRecursively (*this);
        updateAvailability(); setSize (780, 650);
    }
    void paint (juce::Graphics& g) override { g.fillAll (ui::bodyColour()); }
    void resized() override
    {
        auto area = getLocalBounds().reduced (18); heading.setBounds (area.removeFromTop (34));
        const auto row = [&area] (juce::Label& label, juce::Component& control)
        { auto line = area.removeFromTop (35); label.setBounds (line.removeFromLeft (232)); control.setBounds (line.reduced (2, 3)); };
        row (modeLabel, mode); phase.setBounds (area.removeFromTop (32));
        row (windowLabel, window); row (cutoffLabel, cutoff); row (bassGainLabel, bassGain);
        row (ambienceGainLabel, ambienceGain); row (decayLabel, decay);
        donorLabel.setBounds (area.removeFromTop (24)); auto file = area.removeFromTop (32);
        clear.setBounds (file.removeFromRight (72).reduced (2)); browse.setBounds (file.removeFromRight (90).reduced (2)); donor.setBounds (file.reduced (2));
        auto actions = area.removeFromBottom (34); cancel.setBounds (actions.removeFromRight (100).reduced (2));
        accept.setBounds (actions.removeFromRight (170).reduced (2)); explanation.setBounds (area.reduced (0, 8));
    }
private:
    void close() { dismissFeature(*this); }
    void updateAvailability()
    {
        const int profile = mode.getSelectedId() - 1;
        const bool enabled = profile > 0, ambience = profile >= 2, external = profile == 3;
        phase.setEnabled (enabled); window.setEnabled (enabled);
        cutoff.setEnabled (enabled); bassGain.setEnabled (enabled);
        ambienceGain.setEnabled (ambience); decay.setEnabled (ambience);
        donor.setEnabled (external); browse.setEnabled (external); clear.setEnabled (external);
        accept.setEnabled (! external || donor.getText().trim().isNotEmpty());
        juce::String text = "Profiles replace direct bass with one common-level virtual pulse per direction, retaining aligned ITD. "
            "Optional phase reconstruction affects only the direct window; measured mid/high reflections remain. "
            "Onset-based recording offset removal is automatic; this is not an anatomical head estimate.\n\n"
            "The causal bass crossover has frequency-dependent group delay. It does not imply zero latency. "
            "System correction, timing and ETC precede this stage; headphone EQ follows it. "
            "Legacy bass replacement is inactive while a profile is on. Generate and apply to audition; inspect Result details for measured tradeoffs.";
        if (external && donor.getText().trim().isEmpty()) text = "Select a stereo 48 kHz donor IR before accepting this profile.\n\n" + text;
        explanation.setText (text, juce::dontSendNotification);
    }
    juce::Component::SafePointer<SpatializerComponent> owner;
    juce::Label heading, modeLabel {{}, "BRIR sound profile"}, cutoffLabel {{}, "Bass crossover"},
        windowLabel {{}, "Direct / ambience guard window"}, bassGainLabel {{}, "Common virtual bass gain"},
        ambienceGainLabel {{}, "Bass ambience gain"}, decayLabel {{}, "Bass ambience decay"},
        donorLabel {{}, "Donor stereo WAV (48 kHz)"}, explanation;
    juce::ComboBox mode;
    juce::ToggleButton phase { "Reconstruct direct-window minimum phase" };
    juce::Slider cutoff, window, bassGain, ambienceGain, decay;
    juce::TextEditor donor;
    juce::TextButton browse { "Browse..." }, clear { "Clear" }, accept { "Use these settings" }, cancel { "Cancel" };
    std::unique_ptr<juce::FileChooser> chooser;
};

SpatializerComponent::SpatializerComponent (spatial::SpatialConfiguration& state) : configuration (state)
{
    ui::usePassivePageFocus(*this);
    configuration.rawBrirPlayback=true;
    for (auto* label : { &title, &description, &destinationLabel, &modelLabel, &listeningLabel, &speakerLabel,
                         &earLabel, &distanceLabel, &regularizationLabel, &itdPolicyLabel, &responseHeading, &columnHeading, &correctionSummary, &status })
    { addAndMakeVisible (*label); labelStyle (*label); }
    title.setFont (juce::FontOptions (24.0f, juce::Font::bold));
    for(auto* label:{&secondLayoutLabel,&runtimeStatus}){addAndMakeVisible(*label);labelStyle(*label);}
    runtimeStatus.setComponentID("spatial.runtimeState");runtimeStatus.setFont(juce::FontOptions(18.0f,juce::Font::bold));
    for (auto* label : { &playbackDetail, &processingLabel, &sourceHeading, &sourceFeedback, &levelHeading, &assignmentsHeading })
    { addChildComponent (*label); labelStyle (*label); }
    playbackDetail.setComponentID ("spatial.playbackDetail");
    playbackDetail.setText ("Choose an output and processing mode. Settings prepare automatically.", juce::dontSendNotification);
    playbackDetail.setJustificationType (juce::Justification::topLeft);
    sourceHeading.setComponentID ("spatial.section.source");
    sourceFeedback.setComponentID ("spatial.sourceFeedback");
    sourceFeedback.setText ("Changes prepare automatically. Original WAV files are kept.", juce::dontSendNotification);
    levelHeading.setComponentID ("spatial.section.level");
    assignmentsHeading.setComponentID ("spatial.section.assignments");
    for (auto* heading : { &sourceHeading, &levelHeading, &assignmentsHeading })
        heading->setFont (juce::FontOptions (20.0f, juce::Font::bold));
    addAndMakeVisible(stageBypass);stageBypass.setComponentID("spatial.stageBypass");
    stageBypass.setColour(juce::ToggleButton::textColourId,ui::textColour());
    stageBypass.setColour(juce::ToggleButton::tickColourId,ui::textColour());
    stageBypass.setTooltip("Bypass BUS1 to BUS2 processing. The selected mode and its settings are retained.");
    stageBypass.onClick=[this]
    {
        if(updating)return;
        const bool enabled=!stageBypass.getToggleState();
        if(configuration.enabled==enabled)return;
        configuration.enabled=enabled;
        edited();
    };
    addChildComponent(speakerPlaceholder);labelStyle(speakerPlaceholder);
    speakerPlaceholder.setComponentID("spatial.speakerContentPlaceholder");
    addAndMakeVisible(secondListening);ui::styleComboBox(secondListening);
    addAndMakeVisible(lengthLabel);labelStyle(lengthLabel);
    addAndMakeVisible(playbackLength);ui::styleComboBox(playbackLength);
    playbackLength.setComponentID("spatial.firLength");
    for(const int taps:{8192,16384,32768,65536,131072})
        playbackLength.addItem(juce::String(taps)+" taps / "+juce::String(taps/48.0,1)+" ms",taps);
    playbackLength.setTooltip("Maximum samples imported from the beginning of each BRIR or low-band target WAV at 48 kHz. Longer source tails are cut without fading; shorter files stay unchanged. Preparation can produce longer filters; Result details reports their actual support. Original WAV files and L/R timing are preserved. Changes prepare automatically.");
    lengthLabel.setTooltip(playbackLength.getTooltip());
    playbackLength.onChange=[this]{if(!updating)setBrirPlaybackTaps(playbackLength.getSelectedId());};
    addChildComponent(headphoneRendering);labelStyle(headphoneRendering);
    headphoneRendering.setComponentID("spatial.headphone.renderer");
    headphoneRendering.setTooltip("Render room speakers through their BRIRs, followed by Headphone EQ. Source correction is in D; room decay is in E. XTC is available in Speaker mode.");
    addChildComponent(speakerSource);speakerSource.setComponentID("spatial.speaker.source");
    speakerSource.addItem("Personal",1);speakerSource.addItem("Shared",2);
    speakerSource.setSelectedId(1,juce::dontSendNotification);
    destination.setExplicitFocusOrder(1);speakerSource.setExplicitFocusOrder(2);
    stageBypass.setExplicitFocusOrder(3);resultButton.setExplicitFocusOrder(4);
    speakerSource.setTooltip("Personal uses your measured BRIR. Shared uses the shared head model. Choose Static or Tracking in BRIR sources.");
    speakerSource.onChange=[this]{if(!updating&&onSpeakerSourceChanged)onSpeakerSourceChanged(speakerSource.getSelectedId()==2);};
    description.setComponentID("spatial.room.chain");
    addChildComponent(latencyButton);ui::styleSecondaryButton(latencyButton);latencyButton.setComponentID("spatial.latency");
    latencyButton.setTooltip("Inspect recording-prefix suggestions, choose automatic or manual removal, and configure inverse modelling delay. Applied results are reported separately from draft values.");
    latencyButton.onClick=[this]{showLatencyPopup();};
    addAndMakeVisible(autoGain);autoGain.setComponentID("spatial.autoGain");
    autoGain.setColour(juce::ToggleButton::textColourId,ui::textColour());autoGain.setColour(juce::ToggleButton::tickColourId,ui::textColour());
    autoGain.setTooltip("Match estimated listening level to Renderer bypass using K-weighted pink-reference energy. One fixed gain for both ears; not clipping protection or playback AGC. Use Playback input-volume guidance and final-output peaks.");
    for(auto* label:{&trimLabel,&gainRuntimeStatus,&peakStatus,&headphoneEqStatus}){addAndMakeVisible(*label);labelStyle(*label);}
    addAndMakeVisible(gainTrim);numberStyle(gainTrim,-24,24,.1," dB");gainTrim.setComponentID("spatial.gainTrim");
    addAndMakeVisible(bypassGainLabel);labelStyle(bypassGainLabel);
    addAndMakeVisible(bypassGain);numberStyle(bypassGain,-24,12,.1," dB");bypassGain.setComponentID("spatial.bypassGain");
    for(auto* slider:{&gainTrim,&bypassGain})slider->setTextBoxStyle(juce::Slider::TextBoxLeft,false,104,32);
    bypassGain.setTooltip("Common Headphone / Speaker offset while BUS1 -> BUS2 is bypassed. Active processing gain is unchanged. Changes fade in automatically.");
    bypassGain.onValueChange=[this]{if(!updating)setBypassGain(bypassGain.getValue());};
    gainTrim.setTooltip("Added to Auto Gain, or used alone when Auto Gain is off. Changes prepare automatically.");
    autoGain.onClick=[this]{if(!updating)setSpatialGain(autoGain.getToggleState(),gainTrim.getValue());};
    gainTrim.onValueChange=[this]{if(!updating)setSpatialGain(autoGain.getToggleState(),gainTrim.getValue());};
    gainRuntimeStatus.setComponentID("spatial.gainRuntime");peakStatus.setComponentID("spatial.peak");headphoneEqStatus.setComponentID("spatial.headphoneEqStatus");
    peakStatus.setTooltip("Final output after routing and hardware DSP, before protection; all main and auxiliary outputs. Same meter as Speaker, including bypass and sessions without BRIR. Maximum, clipping and protection history remain until Reset.");
    addAndMakeVisible(resetPeak);ui::styleSecondaryButton(resetPeak);resetPeak.setComponentID("spatial.resetPeak");
    resetPeak.setTooltip("Reset the common final-output peak, clipping, protection and invalid-sample history shown in both Headphone and Speaker. Audio continues unchanged.");
    resetPeak.onClick=[this]{if(onResetPeak)onResetPeak();};
    addChildComponent(exportInstalled);ui::styleSecondaryButton(exportInstalled);exportInstalled.setComponentID("spatial.exportInstalled");
    exportInstalled.setTooltip("Export the installed BUS1-to-ear FIRs including BRIR processing, gain and Headphone EQ. Excludes Upmix and downstream hardware processing; unapplied drafts are not exported.");
    exportInstalled.onClick=[this]{if(onExportInstalledHeadphone)onExportInstalledHeadphone();};
    setGainRuntimeState(false,0,0);setRuntimePeak({},0,false);
    listening.setComponentID("spatial.layout1");secondListening.setComponentID("spatial.layout2");
    secondListening.addItem("None",1000);
    for(auto* header:{&directionHeader,&brirHeader,&leftHeader,&rightHeader,&clearHeader})
    {content.addAndMakeVisible(*header);labelStyle(*header);}
    directionHeader.setComponentID("spatial.header.direction");brirHeader.setComponentID("spatial.header.brir");
    leftHeader.setComponentID("spatial.header.left");rightHeader.setComponentID("spatial.header.right");
    for (auto* label : { &description, &correctionSummary, &status }) label->setJustificationType (juce::Justification::topLeft);
    for (auto* box : { &destination, &model, &listening, &speakers, &itdPolicy }) { addAndMakeVisible (*box); ui::styleComboBox (*box); }
    itdPolicy.setComponentID("spatial.headphoneItdPolicy");
    itdPolicy.addItem("Measured L/R mean",1);itdPolicy.addItem("Head-model-assisted L/R mean",2);
    itdPolicy.setTooltip("Measured mean preserves the existing paired ITDs. Model-assisted mean uses other reliable measured pairs to supplement inconsistent means, by at most 50%. Missing pairs use the head-model fallback in both modes. Generate and apply after changing.");
    itdPolicy.onChange=[this]{if(!updating)setHeadphoneItdPolicy((spatial::HeadphoneItdPolicy)(itdPolicy.getSelectedId()-1));};
    destination.addItem ("Headphone", 2); destination.addItem ("Speaker", 1);
    model.addItem ("Shared head model", 1); model.addItem ("Measured BRIR", 2);
    for (const auto kind:spatial::selectableLayouts())
    {
        if(!selectableLayout(kind))continue;
        const auto label=juce::String(spatial::makeLayout(kind).label);
        listening.addItem(label,(int)kind+1);secondListening.addItem(label,(int)kind+1);
    }
    speakers.addItem ("Stereo ground speakers", 1); speakers.addItem ("5-channel ground bed", 2);
    speakers.addItem ("7-channel ground bed", 3); speakers.addItem ("9-channel ground bed", 6);
    for (auto* slider : { &earSpacing, &distance, &regularization }) addAndMakeVisible (*slider);
    numberStyle (earSpacing, 8, 30, .1, " cm"); numberStyle (distance, .4, 7, .01, " m"); numberStyle (regularization, .0001, 1, .0001);
    earSpacing.setTooltip ("Headphones: fallback equivalent head size if measured ITDs cannot fit it. Mirror pairs use their measured ITD magnitude mean. Speakers: head-centre estimate and Shared geometry.");
    distance.setTooltip ("Shared physical speaker distance from head centre. Measured BRIR directions retain their individual distances.");
    regularization.setTooltip ("Larger values reduce loudspeaker filter effort but may reduce crosstalk cancellation.");
    for (auto* button : { &correctionButton, &applyButton, &legacyButton, &resultButton, &postEqButton, &importButton, &impulseImportButton, &estimateButton, &etcButton, &voicingButton })
        addAndMakeVisible (*button);
    for (auto* button : { &correctionButton, &resultButton, &postEqButton, &importButton, &impulseImportButton, &estimateButton, &etcButton, &voicingButton })
        ui::styleSecondaryButton (*button);
    ui::stylePrimaryButton (applyButton);
    ui::stylePrimaryButton (legacyButton);
    applyButton.setVisible (false);
    voicingButton.setComponentID ("spatial.voicing"); voicingButton.onClick = [this] { showVoicingPopup(); };
    etcButton.setComponentID("spatial.etc");etcButton.onClick=[this]{if(configuration.rawBrirPlayback)showBrirPreparationPopup();else showEtcPopup();};
    addAndMakeVisible(speakerXtc);speakerXtc.setComponentID("spatial.speakerXtc");
    speakerXtc.setColour(juce::ToggleButton::textColourId,ui::textColour());
    speakerXtc.setColour(juce::ToggleButton::tickColourId,ui::textColour());
    speakerXtc.onClick=[this]{if(!updating){configuration.speakerXtcEnabled=speakerXtc.getToggleState();edited(true);}};
    postEqButton.setComponentID("spatial.postEq");importButton.setComponentID("spatial.importSweeps");
    impulseImportButton.setComponentID ("spatial.importImpulses");
    impulseImportButton.onClick = [this] { showImpulseImport(); };estimateButton.setComponentID("spatial.estimateHead");
    postEqButton.onClick=[this]{showPostEq();};importButton.onClick=[this]{showSweepImport();};estimateButton.onClick=[this]{estimateHeadSize();};
    applyButton.setComponentID ("spatial.apply"); legacyButton.setComponentID ("spatial.legacy");
    destination.setComponentID ("spatial.mode"); model.setComponentID ("spatial.source");
    destination.setTooltip("Headphone: Speaker Virtualization followed by Headphone EQ, with optional room decay. Speaker: physical stereo XTC.");
    status.setComponentID ("spatial.status");
    resultButton.setComponentID ("spatial.resultDetails");
    resultButton.setEnabled (false);
    resultButton.onClick = [this] { showResultDetails(); };
    addAndMakeVisible (viewport); viewport.setViewedComponent (&content, false); viewport.setScrollBarsShown (true, true);
    viewport.setComponentID("spatial.assignments");
    destination.onChange = [this] { if (! updating) setDestination ((spatial::RenderDestination) (destination.getSelectedId()-1)); };
    model.onChange = [this] { if (! updating) setSharedModel (model.getSelectedId() == 1); };
    listening.onChange = [this] { if (! updating) setListeningLayout ((spatial::LayoutKind) (listening.getSelectedId()-1)); };
    secondListening.onChange=[this]{if(!updating)setSecondaryListeningLayout(secondListening.getSelectedId()==1000
        ?std::optional<spatial::LayoutKind>{}:std::optional<spatial::LayoutKind>{(spatial::LayoutKind)(secondListening.getSelectedId()-1)});};
    speakers.onChange = [this] { if (! updating) setSpeakerLayout ((spatial::LayoutKind) (speakers.getSelectedId()-1)); };
    earSpacing.onValueChange = [this] { if (! updating) { configuration.earSpacingCm = earSpacing.getValue(); edited(); } };
    distance.onValueChange = [this] { if (! updating) { configuration.speakerDistanceMetres = distance.getValue(); edited(); } };
    regularization.setComponentID ("spatial.levelOrRegularization");
    regularization.onValueChange = [this] { if (! updating) {
        if (configuration.destination == spatial::RenderDestination::headphones) configuration.headphoneGainDb = regularization.getValue();
        else configuration.relativeRegularization = regularization.getValue();
        edited(); } };
    correctionButton.onClick = [this] { showCorrectionPopup(); };
    applyButton.onClick = [this] { if (onApply) onApply(); };
    legacyButton.onClick = [this] {
        if(configuration.rawBrirPlayback&&!runtimeActive){if(onApply)onApply();}
        else if(onLegacyRequested)onLegacyRequested(); };
    inlinePreparation=std::make_unique<SourcePreparationPopup>(*this,true,true);
    inlineDecay=std::make_unique<EtcPopup>(*this,true);
    inlineLatency=std::make_unique<LatencyPopup>(*this,true);
    for(juce::Component* panel:{static_cast<juce::Component*>(inlinePreparation.get()),static_cast<juce::Component*>(inlineDecay.get()),static_cast<juce::Component*>(inlineLatency.get())})addChildComponent(*panel);
    addChildComponent(omniImportButton);ui::styleSecondaryButton(omniImportButton);omniImportButton.setComponentID("spatial.importOrir");
    omniImportButton.onClick=[this]{showOrirImport();};
    refreshFromConfiguration();
}

SpatializerComponent::~SpatializerComponent()
{
    if(speakerContent!=nullptr&&speakerContent->getParentComponent()==this)
        removeChildComponent(speakerContent.getComponent());
    ++*headEstimateGeneration;
    chooser.reset();
    if(voicingWindow!=nullptr)delete voicingWindow.getComponent();
    if(etcWindow!=nullptr)delete etcWindow.getComponent();
    if(preparationWindow!=nullptr)delete preparationWindow.getComponent();
    if(latencyWindow!=nullptr)delete latencyWindow.getComponent();
    if(postEqWindow!=nullptr)delete postEqWindow.getComponent();
    if(importWindow!=nullptr)delete importWindow.getComponent();
    if(impulseImportWindow!=nullptr)delete impulseImportWindow.getComponent();
    if (correctionWindow != nullptr) delete correctionWindow.getComponent();
    if (resultWindow != nullptr) delete resultWindow.getComponent();
    viewport.setViewedComponent (nullptr, false);
}

void SpatializerComponent::setSpeakerContent(juce::Component* page)
{
    if(speakerContent.getComponent()==page)return;
    if(speakerContent!=nullptr&&speakerContent->getParentComponent()==this)
    {
        speakerContent->setVisible(false);
        removeChildComponent(speakerContent.getComponent());
    }
    speakerContent=page;
    if(speakerContent!=nullptr)
    {speakerContent->setExplicitFocusOrder(10);addChildComponent(speakerContent.getComponent());}
    updateControls();
    resized();
}

void SpatializerComponent::refreshFromConfiguration()
{
    ++*headEstimateGeneration;
    const juce::ScopedValueSetter<bool> guard (updating, true);
    destination.setSelectedId ((int) configuration.destination+1, juce::dontSendNotification);
    model.setSelectedId (configuration.sharedModel ? 1 : 2, juce::dontSendNotification);
    itdPolicy.setSelectedId((int)configuration.headphoneItdPolicy+1,juce::dontSendNotification);
    const auto preserveLegacySelection=[](juce::ComboBox& box,spatial::LayoutKind kind)
    {if(box.indexOfItemId((int)kind+1)<0&&selectableLayout(kind))box.addItem("Saved: "+juce::String(spatial::makeLayout(kind).label),(int)kind+1);};
    preserveLegacySelection(listening,configuration.listeningLayout);
    if(configuration.secondaryListeningLayout)preserveLegacySelection(secondListening,*configuration.secondaryListeningLayout);
    listening.setSelectedId ((int) configuration.listeningLayout+1, juce::dontSendNotification);
    secondListening.setSelectedId(configuration.secondaryListeningLayout?(int)*configuration.secondaryListeningLayout+1:1000,juce::dontSendNotification);
    playbackLength.setSelectedId(configuration.brirPlaybackTaps,juce::dontSendNotification);
    speakers.setSelectedId ((int) configuration.speakerLayout+1, juce::dontSendNotification);
    earSpacing.setValue (configuration.earSpacingCm, juce::dontSendNotification);
    distance.setValue (configuration.speakerDistanceMetres, juce::dontSendNotification);
    updateControls(); rebuildAssignments(); resized();
}

void SpatializerComponent::setRuntimeState(bool active,int fault)
{
    runtimeActive=active;runtimeFault=fault;
    if (!hasPlaybackSummary)
        runtimeStatus.setText(fault!=0?"BUS1 -> BUS2: FAULT":active?"BUS1 -> BUS2: ACTIVE":"BUS1 -> BUS2: BYPASSED",juce::dontSendNotification);
    runtimeStatus.setColour(juce::Label::textColourId,ui::textColour());
}

void SpatializerComponent::setSpeakerSourceShared(bool shared)
{
    speakerSource.setSelectedId(shared?2:1,juce::dontSendNotification);
}

bool SpatializerComponent::setBypassGain(double gainDb)
{
    if(!std::isfinite(gainDb)||gainDb< -24.0||gainDb>12.0)return false;
    if(configuration.spatialBypassGainDb==gainDb)return true;
    configuration.spatialBypassGainDb=gainDb;
    bypassGain.setValue(gainDb,juce::dontSendNotification);
    if(onBypassGainEdited)onBypassGainEdited();else edited();
    return true;
}

bool SpatializerComponent::setSpatialGain(bool automatic,double trimDb)
{
    if(!within(trimDb,-24,24))return false;
    if(configuration.spatialAutoGain==automatic&&configuration.spatialGainTrimDb==trimDb)return true;
    configuration.spatialAutoGain=automatic;configuration.spatialGainTrimDb=trimDb;
    {const juce::ScopedValueSetter<bool> guard(updating,true);autoGain.setToggleState(automatic,juce::dontSendNotification);gainTrim.setValue(trimDb,juce::dontSendNotification);}
    edited();return true;
}

void SpatializerComponent::setGainRuntimeState(bool hasEstimate,double suggestedDb,double appliedDb)
{
    const auto value=hasEstimate&&std::isfinite(suggestedDb)&&std::isfinite(appliedDb)
        ?"Installed: Auto estimate "+juce::String(suggestedDb,1)+" dB | Applied gain "+juce::String(appliedDb,1)+" dB"
        :juce::String("Installed gain: no estimate yet. A change will prepare it automatically.");
    if(gainRuntimeStatus.getText()!=value)
    {
        gainRuntimeStatus.setText(value,juce::dontSendNotification);
        gainTrim.setTooltip("Manual trim added to Auto Gain when enabled. " + value);
        autoGain.setTooltip("Estimated listening-level match to Renderer bypass; not clipping protection or playback AGC. " + value);
    }
}

void SpatializerComponent::setRuntimePeak(RuntimePeakSnapshot snapshot,std::uint32_t nowMs,bool monitoring)
{
    const auto age=static_cast<std::int32_t>(nowMs-snapshot.updatedMs);
    const bool fresh=monitoring&&snapshot.hasData&&age>=-20&&age<500;
    currentPeakDb = fresh ? snapshot.peakDb : -90.0f;
    maximumPeakDb = snapshot.hasData ? snapshot.maximumDb : -90.0f;
    peakClipped = snapshot.clippedSamples != 0 || snapshot.nonFiniteSamples != 0;
    const auto db=[](float value){return std::isfinite(value)&&value>-160.0f?juce::String(value,1)+" dBFS":juce::String("-inf dBFS");};
    const auto current=fresh?db(snapshot.peakDb):juce::String::fromUTF8("— (신호 없음)");
    const auto maximum=snapshot.hasData?db(snapshot.maximumDb):juce::String::fromUTF8("—");
    const auto value=juce::String::fromUTF8("피크 ")+current+juce::String::fromUTF8(" · 최대 ")+maximum+juce::String::fromUTF8(" · 클리핑 ")
        +juce::String((juce::int64)snapshot.clippedSamples)+juce::String::fromUTF8(" · 잘못된 값 ")+juce::String((juce::int64)snapshot.nonFiniteSamples)
        +juce::String::fromUTF8(" · 출력 보호 ")+juce::String((juce::int64)snapshot.protectedSamples);
    if(peakStatus.getText()!=value)
    {
        peakStatus.setText(value,juce::dontSendNotification);
        resetPeak.setTooltip(juce::String::fromUTF8("헤드폰과 스피커가 함께 쓰는 최종 출력 기록을 지웁니다.\n") + value);
    }
    const auto colour=ui::textColour();
    if(peakStatus.findColour(juce::Label::textColourId)!=colour)peakStatus.setColour(juce::Label::textColourId,colour);
    if (!peakBarBounds.isEmpty()) repaint (peakBarBounds);
}

void SpatializerComponent::setPlaybackSummary (const juce::String& summaryTitle, const juce::String& detail)
{
    hasPlaybackSummary = true;
    if (runtimeStatus.getText() != summaryTitle)
        runtimeStatus.setText (summaryTitle, juce::dontSendNotification);
    if (playbackDetail.getText() != detail)
        playbackDetail.setText (detail, juce::dontSendNotification);
    playbackDetail.setTooltip (detail);
    runtimeStatus.setTooltip (summaryTitle);
}

void SpatializerComponent::setSpeakerLayout (std::function<int(int)> preferredHeight,
                                               std::function<juce::Rectangle<int>(int)> headerBounds)
{
    speakerPreferredHeight = std::move (preferredHeight);
    speakerHeaderBounds = std::move (headerBounds);
    resized();
    if (onContentHeightChanged) onContentHeightChanged();
}

std::array<int, 7> SpatializerComponent::headphoneCardHeights() const
{
    const int assignmentHeight = std::clamp (86 + (int) rows.size() * 40, 220, 470);
    return { 200, 210, 206, 610,
             inlineDecay ? inlineDecay->preferredHeight() : 426,
             inlineLatency ? inlineLatency->preferredHeight() : 450, assignmentHeight };
}

int SpatializerComponent::getPreferredContentHeight (int availableHeight) const noexcept
{
    return getPreferredContentHeight (availableHeight, std::max (800, getWidth()));
}

int SpatializerComponent::getPreferredContentHeight (int availableHeight, int width) const
{
    if (configuration.rawBrirPlayback)
    {
        if (configuration.destination == spatial::RenderDestination::headphones)
            return std::max (availableHeight, ui::layoutCards (width, headphoneCardHeights()).contentHeight);
        if (speakerContent != nullptr && speakerPreferredHeight)
            return std::max (availableHeight, speakerPreferredHeight (width));
    }
    return std::max (440, availableHeight);
}

void SpatializerComponent::setPreparationAnalysis(std::shared_ptr<const spatial::SpatialPreparationAnalysis> data)
{
    if(rendererPreparation)rendererPreparation->setAnalysis(data);
    if(inlineLatency)inlineLatency->setRecommendation(std::move(data));
}

void SpatializerComponent::setStatus (juce::String value, bool sessionReport)
{
    appliedStatus = spatial::spatialReportText (value);
    if (!sessionReport && configuration.rawBrirPlayback)
    {
        sourceFeedback.setText (appliedStatus.upToFirstOccurrenceOf ("\n", false, false), juce::dontSendNotification);
        sourceFeedback.setTooltip (appliedStatus);
    }
    status.setText (appliedStatus, juce::dontSendNotification);
    if (!hasPlaybackSummary)
    {
        playbackDetail.setText (appliedStatus, juce::dontSendNotification);
        playbackDetail.setTooltip (appliedStatus);
    }
    resultButton.setEnabled (appliedStatus.isNotEmpty());
    if (resultWindow != nullptr)
        if (auto* editor = dynamic_cast<juce::TextEditor*> (resultWindow->getContentComponent()))
            editor->setText (appliedStatus, false);
    if(inlineLatency)inlineLatency->setResult(appliedStatus);
    if(rendererPreparation)rendererPreparation->setResult(appliedStatus);
    if(latencyWindow!=nullptr)
        if(auto* editor=dynamic_cast<LatencyPopup*>(latencyWindow->getContentComponent()))editor->setResult(appliedStatus);
}

bool SpatializerComponent::setBrirPlaybackTaps(int taps)
{
    if(!spatial::validBrirPlaybackTaps(taps))return false;
    if(configuration.brirPlaybackTaps==taps)return true;
    configuration.brirPlaybackTaps=taps;
    playbackLength.setSelectedId(taps,juce::dontSendNotification);
    edited(false,true);return true;
}

void SpatializerComponent::edited (bool rebuildRows,bool brirSource)
{
    ++*headEstimateGeneration;
    if (updating) return;
    updateControls();
    if (rebuildRows) rebuildAssignments();
    const bool sourceOnly=brirSource&&configuration.rawBrirPlayback&&onBrirSourceEdited;
    const auto detail=sourceOnly?juce::String::fromUTF8("BRIR 준비 설정을 저장했습니다. BRIR 준비에서 현재 설정을 준비하세요. 현재 재생은 유지됩니다.")
        :juce::String::fromUTF8("변경한 설정을 준비하는 중입니다. 기존 재생을 유지합니다.");
    status.setText (detail + (appliedStatus.isNotEmpty() ? juce::String::fromUTF8("\n최근 결과: ") + appliedStatus : juce::String()), juce::dontSendNotification);
    if (!hasPlaybackSummary)
        playbackDetail.setText (detail, juce::dontSendNotification);
    resized();
    const auto callback=sourceOnly?onBrirSourceEdited:onEdited;
    if(callback)callback();
}

void SpatializerComponent::prepareBrirSource()
{
    const auto callback=onBrirSourceApply?onBrirSourceApply:onApply;
    if(callback)callback();
}

bool SpatializerComponent::setHeadphoneVoicingOptions (const acoustic::BrirVoicingSettings& settings, const juce::String& donorFile)
{
    std::string error;
    const auto path = donorFile.trim();
    if (! acoustic::validBrirVoicingSettings (settings, error) || path.length() > 32768
        || (settings.mode == 3 && path.isEmpty())) return false;
    configuration.headphoneVoicing = settings; configuration.headphoneVoicingDonorFile = path;
    edited(); return true;
}
std::unique_ptr<juce::Component> SpatializerComponent::createHeadphoneVoicingEditor()
{
    return std::make_unique<VoicingPopup> (*this);
}
void SpatializerComponent::showVoicingPopup()
{
    if (configuration.destination != spatial::RenderDestination::headphones || configuration.sharedModel) return;
    if(inlineEditorHost()){std::unique_ptr<juce::Component> content=createHeadphoneVoicingEditor();showInlineEditor(content,juce::String::fromUTF8("BRIR 음색"));return;}
    if (voicingWindow != nullptr) { voicingWindow->toFront (true); return; }
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (createHeadphoneVoicingEditor().release()); options.dialogTitle = "Headphone BRIR sound";
    options.dialogBackgroundColour = ui::bodyColour(); options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true; options.resizable = true; options.componentToCentreAround = this;
    voicingWindow = options.launchAsync();
}

bool SpatializerComponent::setHeadphoneCleanupOptions(bool removePreOnset,bool noiseTail)
{
    configuration.headphoneRemovePreOnset=removePreOnset;configuration.headphoneNoiseTail=noiseTail;edited();return true;
}

bool SpatializerComponent::setHeadphoneEtcOptions(const acoustic::EtcSettings& value,const juce::String& targetCsv)
{
    if(!within(value.strength,0,1)||!within(value.protectMs,1,80)||!within(value.transitionMs,1,100)||!within(value.maximumCutDb,0,60)||targetCsv.length()>32768)return false;
    configuration.headphoneEtc=value;configuration.headphoneEtc.target.clear();configuration.headphoneEtcTargetCsv=targetCsv;
    edited(false,configuration.headphoneRoom.decayEnabled);return true;
}
bool SpatializerComponent::setHeadphoneRoomOptions(const spatial::HeadphoneRoomSettings& value)
{
    auto candidate=configuration;candidate.headphoneRoom=value;
    if(value.mode!=0&&!spatial::isVirtualXtc(candidate))return false;
    if(!spatial::validHeadphoneRoomSettings(value))return false;
    if(configuration.headphoneRoom.mode==value.mode&&configuration.headphoneRoom.decayEnabled==value.decayEnabled
        &&configuration.headphoneRoom.relativeRegularization==value.relativeRegularization
        &&configuration.headphoneRoom.designDelayMs==value.designDelayMs
        &&configuration.headphoneRoom.automaticDelay==value.automaticDelay
        &&configuration.headphoneRoom.matchReferenceLevel==value.matchReferenceLevel
        &&configuration.headphoneRoom.useSpeakerGenerator==value.useSpeakerGenerator
        &&configuration.headphoneRoom.generator==value.generator)return true;
    const auto sourceBefore=spatial::brirSourceRecipe(configuration);
    configuration.headphoneRoom=value;edited(true,sourceBefore!=spatial::brirSourceRecipe(configuration));return true;
}
bool SpatializerComponent::setHeadphoneRoomOptions(const spatial::HeadphoneRoomSettings& room,
    const acoustic::EtcSettings& value,const juce::String& targetCsv)
{
    auto candidate=configuration;candidate.headphoneRoom=room;
    if(room.mode!=0&&!spatial::isVirtualXtc(candidate))return false;
    if(!spatial::validHeadphoneRoomSettings(room)
        ||!within(value.strength,0,1)||!within(value.protectMs,1,80)||!within(value.transitionMs,1,100)
        ||!within(value.maximumCutDb,0,60)||targetCsv.length()>32768)return false;
    const auto sourceBefore=spatial::brirSourceRecipe(configuration);
    configuration.headphoneRoom=room;
    configuration.headphoneEtc=value;configuration.headphoneEtc.target.clear();
    configuration.headphoneEtcTargetCsv=targetCsv.trim();
    // One edit publishes a coherent recipe snapshot. The legacy ETC enable flag
    // and cleanup choices do not control this opt-in raw playback path.
    edited(false,sourceBefore!=spatial::brirSourceRecipe(configuration));return true;
}
std::unique_ptr<juce::Component> SpatializerComponent::createHeadphoneRoomEditor()
{
    return std::make_unique<EtcPopup>(*this);
}
bool SpatializerComponent::setBrirPreparationOptions(const spatial::BrirSourcePreparationSettings& value)
{
    if(!isEnabled())return false;
    if(!spatial::validBrirSourcePreparationSettings(value)||value.bassTargetFile.length()>32768
        ||(value.bassEnabled&&value.bassTargetFile.trim().isEmpty()))return false;
    configuration.brirPreparation=value;configuration.brirPreparation.bassTargetFile=value.bassTargetFile.trim();edited(false,true);return true;
}
std::unique_ptr<juce::Component> SpatializerComponent::createBrirPreparationEditor()
{
    return std::make_unique<SourcePreparationPopup>(*this);
}
bool SpatializerComponent::acceptBrirPreparationDraft()
{
    if(!isEnabled() || !rendererPreparation)return false;
    return rendererPreparation->acceptDraft(*this);
}
void SpatializerComponent::refreshPreparationPanel()
{
    if(rendererPreparation)rendererPreparation->sync();
}
void SpatializerComponent::selectBrirPreparationSection(bool prefix)
{
    if(rendererPreparation)rendererPreparation->select(prefix);
}
int SpatializerComponent::currentBrirPreparationPanelHeight(int width) const
{
    return rendererPreparation?rendererPreparation->preferredHeight(width):brirPreparationPanelHeight(width);
}
std::unique_ptr<juce::Component> SpatializerComponent::createBrirPreparationPanel()
{
    auto panel=std::make_unique<PreparationPanel>(*this);rendererPreparation=panel.get();return panel;
}
void SpatializerComponent::showBrirPreparationPopup()
{
    if(configuration.destination!=spatial::RenderDestination::headphones)return;
    if(inlineEditorHost()){std::unique_ptr<juce::Component> content=createBrirPreparationEditor();showInlineEditor(content,juce::String::fromUTF8("BRIR 전처리"));return;}
    if(preparationWindow!=nullptr){preparationWindow->toFront(true);return;}
    juce::DialogWindow::LaunchOptions options;options.content.setOwned(createBrirPreparationEditor().release());
    options.dialogTitle="Headphone BRIR preparation";options.dialogBackgroundColour=ui::bodyColour();
    options.escapeKeyTriggersCloseButton=true;options.useNativeTitleBar=true;options.resizable=true;options.componentToCentreAround=this;
    preparationWindow=options.launchAsync();if(preparationWindow!=nullptr)preparationWindow->setResizeLimits(760,600,1200,900);
}
bool SpatializerComponent::setFilterLatencyOptions(const spatial::FilterLatencySettings& timing,const spatial::HeadphoneRoomSettings& room)
{
    if(!isEnabled())return false;
    auto candidate=configuration;candidate.headphoneRoom=room;
    if(room.mode!=0&&!spatial::isVirtualXtc(candidate))return false;
    if(!spatial::validFilterLatencySettings(timing)||!spatial::validHeadphoneRoomSettings(room))return false;
    const auto sourceBefore=spatial::brirSourceRecipe(configuration);
    configuration.filterLatency=timing;configuration.headphoneRoom=room;
    edited(false,sourceBefore!=spatial::brirSourceRecipe(configuration));return true;
}
std::unique_ptr<juce::Component> SpatializerComponent::createFilterLatencyEditor()
{return std::make_unique<LatencyPopup>(*this);}
void SpatializerComponent::showLatencyPopup()
{
    if(configuration.destination!=spatial::RenderDestination::headphones)return;
    if(inlineEditorHost()){std::unique_ptr<juce::Component> content=createFilterLatencyEditor();showInlineEditor(content,juce::String::fromUTF8("기록 앞부분 · 프리링잉"));return;}
    if(latencyWindow!=nullptr){latencyWindow->toFront(true);return;}
    juce::DialogWindow::LaunchOptions options;options.content.setOwned(createFilterLatencyEditor().release());
    options.dialogTitle="Headphone filter latency";options.dialogBackgroundColour=ui::bodyColour();
    options.escapeKeyTriggersCloseButton=true;options.useNativeTitleBar=true;options.resizable=true;options.componentToCentreAround=this;
    latencyWindow=options.launchAsync();if(latencyWindow!=nullptr)latencyWindow->setResizeLimits(760,620,1200,1000);
}
void SpatializerComponent::showEtcPopup()
{
    if(configuration.destination!=spatial::RenderDestination::headphones
       &&!(inlineEditorHost()&&spatial::requiresMeasuredBrirPreparation(configuration)))return;
    if(inlineEditorHost()){std::unique_ptr<juce::Component> content=createHeadphoneRoomEditor();showInlineEditor(content,juce::String::fromUTF8("직접음 추출 · 감쇠"));return;}
    if(etcWindow!=nullptr){etcWindow->toFront(true);return;}
    juce::DialogWindow::LaunchOptions options;options.content.setOwned(createHeadphoneRoomEditor().release());
    options.dialogTitle=configuration.rawBrirPlayback?"Headphone BRIR decay":"Headphone BRIR cleanup and ETC";options.dialogBackgroundColour=ui::bodyColour();
    options.escapeKeyTriggersCloseButton=true;options.useNativeTitleBar=true;options.resizable=true;options.componentToCentreAround=this;
    etcWindow=options.launchAsync();
}
bool SpatializerComponent::setHeadphoneItdPolicy(spatial::HeadphoneItdPolicy value)
{
    if(!spatial::validHeadphoneItdPolicy(value))return false;
    configuration.headphoneItdPolicy=value;
    itdPolicy.setSelectedId((int)value+1,juce::dontSendNotification);edited();return true;
}
bool SpatializerComponent::setDestination (spatial::RenderDestination value)
{
    if (value != spatial::RenderDestination::speakers && value != spatial::RenderDestination::headphones) return false;
    if(configuration.destination==value)return true;
    spatial::selectDestination(configuration,value);
    { const juce::ScopedValueSetter<bool> guard (updating, true); destination.setSelectedId ((int) value+1, juce::dontSendNotification); model.setSelectedId (configuration.sharedModel ? 1 : 2, juce::dontSendNotification); }
    if(onModeChanged)onModeChanged(value);
    edited (true); return true;
}
bool SpatializerComponent::setSharedModel (bool value)
{
    if (value && configuration.destination == spatial::RenderDestination::headphones) return false;
    configuration.sharedModel = value;
    if(configuration.destination==spatial::RenderDestination::speakers)configuration.speakerSharedModel=value;
    model.setSelectedId (value ? 1 : 2, juce::dontSendNotification); edited (true); return true;
}
bool SpatializerComponent::setListeningLayout (spatial::LayoutKind value)
{
    if (! selectableLayout (value)) return false;
    if(listening.indexOfItemId((int)value+1)<0)listening.addItem("Saved: "+juce::String(spatial::makeLayout(value).label),(int)value+1);
    configuration.listeningLayout = value; listening.setSelectedId ((int) value+1, juce::dontSendNotification); edited (true); return true;
}
bool SpatializerComponent::setSecondaryListeningLayout(std::optional<spatial::LayoutKind> value)
{
    if(value&&!selectableLayout(*value))return false;
    if(value&&secondListening.indexOfItemId((int)*value+1)<0)
        secondListening.addItem("Saved: "+juce::String(spatial::makeLayout(*value).label),(int)*value+1);
    configuration.secondaryListeningLayout=value;
    secondListening.setSelectedId(value?(int)*value+1:1000,juce::dontSendNotification);edited(true);return true;
}
bool SpatializerComponent::setSpeakerLayout (spatial::LayoutKind value)
{
    if (value != spatial::LayoutKind::stereo && value != spatial::LayoutKind::surround51
        && value != spatial::LayoutKind::surround71 && value != spatial::LayoutKind::atmos916) return false;
    configuration.speakerLayout = value; speakers.setSelectedId ((int) value+1, juce::dontSendNotification); edited (true); return true;
}
spatial::BrirAssignment SpatializerComponent::assignmentFor (bool physical, const std::string& id) const
{
    const auto& assignments = physical ? configuration.speakerBrirs : configuration.virtualBrirs;
    const auto found = std::find_if (assignments.begin(), assignments.end(), [&] (const auto& b) { return b.channelId == id; });
    if (found != assignments.end()) return *found;
    spatial::BrirAssignment result; result.channelId = id; result.distanceMetres = configuration.speakerDistanceMetres; return result;
}
bool SpatializerComponent::setBrirAssignment (bool physical, const spatial::BrirAssignment& value)
{
    const auto known = spatial::channelCatalogue();
    const auto index = spatial::findChannel (known, value.channelId);
    if (index < 0 || value.leftChannel < 0 || value.leftChannel > 63 || value.rightChannel < 0 || value.rightChannel > 63
        || value.leftChannel == value.rightChannel || value.omniChannel < 0 || value.omniChannel > 63
        || ! within (value.distanceMetres, .1, 20)) return false;
    if (physical && (known.channels[(size_t) index].isLfe || std::abs (known.channels[(size_t) index].elevationDegrees) > .001)) return false;
    // Preserve previously stored inactive metadata, but never create or change
    // an omni association for the measured physical inverse plant.
    if (physical && value.omniFile.isNotEmpty() && value.omniFile != assignmentFor (true, value.channelId).omniFile) return false;
    auto& assignments = physical ? configuration.speakerBrirs : configuration.virtualBrirs;
    const auto found = std::find_if (assignments.begin(), assignments.end(), [&] (const auto& b) { return b.channelId == value.channelId; });
    if (found == assignments.end()) { if (assignments.size() >= 32) return false; assignments.push_back (value); }
    else *found = value;
    if(!physical)spatial::reconcileMeasuredYaw(configuration);
    edited(false,!physical); return true;
}
bool SpatializerComponent::setCorrectionOptions (int mode, double upperHz, double cycles, int bassMode, double bassHz)
{
    if (mode != 0 || ! within (upperHz, 20, 20000) || ! within (cycles, 2, 24)
        || bassMode < 0 || bassMode > 2 || ! within (bassHz, 20, 300)) return false;
    const auto sourceBefore=spatial::brirSourceRecipe(configuration);
    configuration.correctionMode = mode; configuration.correctionUpperHz = upperHz; configuration.fdwCycles = cycles;
    configuration.bassReplacementMode = bassMode; configuration.bassReplacementHz = bassHz;
    edited(false,sourceBefore!=spatial::brirSourceRecipe(configuration)); return true;
}

void SpatializerComponent::updateControls()
{
    const bool raw=configuration.rawBrirPlayback;
    const bool headphone=configuration.destination==spatial::RenderDestination::headphones;
    const bool rawHeadphone=raw&&headphone;
    const bool rawSpeaker=raw&&!headphone;
    const std::array<juce::Component*,26> legacyControls{&destinationLabel,&destination,&modelLabel,&model,
        &speakerLabel,&speakers,&earLabel,&earSpacing,&distanceLabel,&distance,&regularizationLabel,&regularization,
        &itdPolicyLabel,&itdPolicy,&correctionButton,&postEqButton,&speakerXtc,&importButton,&estimateButton,
        &voicingButton,&etcButton,&columnHeading,&correctionSummary,&responseHeading,&secondLayoutLabel,&secondListening};
    for(auto* control:legacyControls)control->setVisible(!raw);
    for(auto* header:{&directionHeader,&brirHeader,&leftHeader,&rightHeader,&clearHeader})header->setVisible(rawHeadphone);
    secondLayoutLabel.setVisible(rawHeadphone);secondListening.setVisible(rawHeadphone);runtimeStatus.setVisible(raw);
    lengthLabel.setVisible(rawHeadphone);playbackLength.setVisible(rawHeadphone);
    headphoneRendering.setVisible(rawHeadphone);speakerSource.setVisible(rawSpeaker);
    bypassGainLabel.setVisible(rawHeadphone);bypassGain.setVisible(rawHeadphone);
    bypassGain.setValue(configuration.spatialBypassGainDb,juce::dontSendNotification);
    latencyButton.setVisible(false);omniImportButton.setVisible(rawHeadphone);
    if(inlinePreparation){inlinePreparation->setVisible(rawHeadphone);inlinePreparation->syncFromConfiguration();}
    if(rendererPreparation)rendererPreparation->sync();
    if(inlineDecay){inlineDecay->setVisible(rawHeadphone);inlineDecay->syncFromConfiguration();}
    if(inlineLatency){inlineLatency->setVisible(rawHeadphone);inlineLatency->syncFromConfiguration();}
    for(juce::Component* control:std::initializer_list<juce::Component*>{&autoGain,&trimLabel,&gainTrim,&peakStatus,&resetPeak,&headphoneEqStatus})control->setVisible(rawHeadphone);
    exportInstalled.setVisible(rawHeadphone && !ui::usesCanonicalNavigation(*this));
    gainRuntimeStatus.setVisible(false); // Installed gain remains in the gain tooltip / details.
    stageBypass.setVisible(raw);
    {const juce::ScopedValueSetter<bool> guard(updating,true);stageBypass.setToggleState(!configuration.enabled,juce::dontSendNotification);}
    applyButton.setVisible(false);legacyButton.setVisible(!raw);
    if(speakerContent!=nullptr)speakerContent->setVisible(rawSpeaker);
    speakerPlaceholder.setVisible(rawSpeaker&&speakerContent==nullptr);
    listeningLabel.setVisible(!rawSpeaker);listening.setVisible(!rawSpeaker);
    viewport.setVisible(!rawSpeaker);impulseImportButton.setVisible(!rawSpeaker);
    resultButton.setVisible(!rawSpeaker);status.setVisible(!raw);
    playbackDetail.setVisible(raw);processingLabel.setVisible(raw);
    processingLabel.setText(rawSpeaker?"Source":"Renderer",juce::dontSendNotification);sourceFeedback.setVisible(rawHeadphone);
    for (auto* heading : { &sourceHeading, &levelHeading, &assignmentsHeading }) heading->setVisible(rawHeadphone);
    if(raw)
    {
        destinationLabel.setVisible(true);destination.setVisible(true);
        destinationLabel.setText("Output",juce::dontSendNotification);
        if(rawSpeaker)
        {
            description.setFont(juce::FontOptions(16.0f));
            description.setText("Stereo XTC for speaker playback. Changes take effect automatically.",juce::dontSendNotification);
            setRuntimeState(runtimeActive,runtimeFault);
            return;
        }
        {const juce::ScopedValueSetter<bool> guard(updating,true);autoGain.setToggleState(configuration.spatialAutoGain,juce::dontSendNotification);gainTrim.setValue(configuration.spatialGainTrimDb,juce::dontSendNotification);}
        etcButton.setVisible(false);etcButton.setEnabled(true);
        const bool preparation=configuration.headphoneRoom.decayEnabled||configuration.brirPreparation.binauralMimo||configuration.brirPreparation.bassEnabled||spatial::effectiveBrirPreparation(configuration).alignDirectSound;
        etcButton.setButtonText(preparation?"BRIR prep: ON...":"BRIR prep: OFF...");
        etcButton.setTooltip("ORIR direct-response correction, target-room low-band replacement, linked-ear room decay. Choose Use these settings to prepare changes.");
        postEqButton.setVisible(true);postEqButton.setEnabled(true);postEqButton.setButtonText("Headphone EQ...");
        postEqButton.setTooltip("Manual EQ and inverse correction for headphones or in-ear earphones. Applied after BRIR rendering; SUB/TR are unchanged.");
        headphoneEqStatus.setText(configuration.rawHeadphoneEqEnabled?"EQ draft: ON":"EQ draft: OFF",juce::dontSendNotification);
        listeningLabel.setText("Layout 1",juce::dontSendNotification);listening.setEnabled(true);secondListening.setEnabled(true);
        listening.setTooltip("Directions from both selected layouts are combined once. Existing BRIR assignments are retained.");
        secondListening.setTooltip("Add the directions missing from Layout 1; duplicated directions are used only once.");
        impulseImportButton.setButtonText("Import BRIR WAV...");applyButton.setEnabled(true);
        applyButton.setTooltip("Changes prepare and install automatically.");
        description.setFont(juce::FontOptions(16.0f));
        description.setText("Multichannel -> BRIR -> Headphone EQ\nRecording timing follows the selected prefix policy.",juce::dontSendNotification);
        description.setTooltip(headphoneRendering.getTooltip()+" Source preparation is opt-in; leave ORIR EQ off for already corrected D27 WAVs.");
        setRuntimeState(runtimeActive,runtimeFault);
        if(status.getText().isEmpty())status.setText("Choose BRIR files; the latest valid change installs automatically.",juce::dontSendNotification);
        return;
    }
    destinationLabel.setText("Mode",juce::dontSendNotification);
    listeningLabel.setText("Listening / downmix layout",juce::dontSendNotification);
    description.setFont(juce::FontOptions(16.0f));
    postEqButton.setButtonText("Post EQ...");
    legacyButton.setButtonText("Activate stereo XTC");impulseImportButton.setButtonText("Import BRIR / ORIR...");
    const auto policy=spatial::modePolicy(configuration);
    itdPolicy.setVisible(headphone);itdPolicyLabel.setVisible(headphone);
    itdPolicy.setEnabled(headphone&&!configuration.sharedModel);
    model.setItemEnabled (1, ! headphone); speakers.setEnabled (! headphone); distance.setEnabled (! headphone && configuration.sharedModel);
    {
        const juce::ScopedValueSetter<bool> guard (updating, true);
        regularization.setRange (headphone ? -60.0 : .0001, headphone ? 72.0 : 1.0, headphone ? .5 : .0001);
        regularization.setTextValueSuffix (headphone ? " dB" : "");
        regularization.setValue (headphone ? configuration.headphoneGainDb : configuration.relativeRegularization, juce::dontSendNotification);
        regularizationLabel.setText (headphone ? "Headphone gain" : "Inverse strength", juce::dontSendNotification);
        regularization.setTooltip (headphone ? "Explicit common gain for both headphone ears. Recorded BRIR scale is retained; start at 0 dB. Physical LFE/TR feeds are separate. Generate and apply to change playback."
            : "Larger values reduce loudspeaker filter effort but may reduce crosstalk cancellation.");
    }
    const bool direct=policy.directSpeakers;
    speakerXtc.setVisible(!headphone);speakerXtc.setToggleState(configuration.speakerXtcEnabled,juce::dontSendNotification);
    model.setEnabled(!direct);listening.setEnabled(!direct);earSpacing.setEnabled(!direct);
    distance.setEnabled(!direct&&!headphone&&configuration.sharedModel);regularization.setEnabled(!direct);
    voicingButton.setVisible (headphone); voicingButton.setEnabled (headphone && ! configuration.sharedModel);
    static const char* voicingNames[] { "BRIR sound: off...", "BRIR sound: tight...", "BRIR sound: room...", "BRIR sound: donor..." };
    voicingButton.setButtonText (voicingNames[juce::jlimit (0, 3, configuration.headphoneVoicing.mode)]);
    etcButton.setVisible(headphone);etcButton.setEnabled(headphone&&!configuration.sharedModel);
    etcButton.setButtonText((configuration.headphoneEtc.enabled||configuration.headphoneNoiseTail||policy.removePreOnset)?"BRIR cleanup: on...":"BRIR cleanup: off...");
    estimateButton.setEnabled(headphone&&!configuration.sharedModel);
    correctionButton.setEnabled (policy.measured);
    const auto unavailable=spatial::modeUnavailableReason(configuration);
    applyButton.setEnabled(unavailable.isEmpty());applyButton.setTooltip(unavailable.isNotEmpty() ? unavailable
        : "Generate and install both tabs together: Upmix bypass / VST3 / routing, then Renderer speaker or headphone rendering.");
    listening.setTooltip(unavailable);
    description.setText (headphone
        ? "Measured headphones: mirror ITD mean first, fitted head for unpaired directions. System EQ precedes peak alignment. RC Headphone outputs or FL / FR fallback; LFE / TR remain available. Static rendering."
        : "Render virtual directions through your actual ground speakers. Shared uses the selected standard layout; measured mode uses your speaker BRIRs. Speaker combinations can vary by frequency. Static rendering; tracking remains in stereo XTC.", juce::dontSendNotification);
    responseHeading.setText (direct ? "Ordinary downmix - BRIR assignments retained but inactive" : policy.shared ? "Shared model selected - measured assignments are retained" : "Measured responses - file channels start at 0", juce::dontSendNotification);
    columnHeading.setText ("Direction                              BRIR file                                      L index      R index       Omni file                                      Index          Distance", juce::dontSendNotification);
    columnHeading.setVisible (! configuration.sharedModel&&!direct);
    if(direct)description.setText("XTC off: ordinary directional downmix to the actual ground speakers assigned in RC. BRIR and system correction are inactive. LFE/TR retain their auxiliary feeds. Generate and apply to switch.",juce::dontSendNotification);
    const auto details = description.getText();
    description.setText ("After Upmix: choose speakers / headphones and the rendering below.\nChanges prepare in the background and install together.", juce::dontSendNotification);
    description.setTooltip (details);
    correctionSummary.setText ((configuration.correctionMode == 0 ? "System correction: off" : configuration.correctionMode >= 3 ? "Source ORIR MIMO" : "Retired SISO settings: select MIMO explicitly")
        + (configuration.correctionMode == 3 ? " | upper "+juce::String(configuration.correctionUpperHz,0)+" Hz | full cross matrix | 10 ms source reference"
           :configuration.correctionMode == 4 ? " | complete RC matrix: "+juce::File(configuration.sourceMimoFile).getFileName() : juce::String())
        + (headphone && configuration.headphoneVoicing.mode != 0 ? " | BRIR sound profile active; legacy bass inactive"
            : configuration.bassReplacementMode == 0 ? " | measured bass retained" : configuration.bassReplacementMode == 1 ? " | bass replaced, ITD only retained" : " | bass replaced at common head centre"), juce::dontSendNotification);
    if (configuration.sharedModel) correctionSummary.setText ("Shared: measured-system correction and bass replacement are inactive. Current HRTF supports -30 / 0 / +30 degree elevations; use measured BRIR for Top / ceiling directions.", juce::dontSendNotification);
    if(direct)correctionSummary.setText("Ordinary downmix: BRIR, head alignment, system correction and bass replacement are inactive. Stored settings are retained.",juce::dontSendNotification);
    if(unavailable.isNotEmpty())correctionSummary.setText(unavailable,juce::dontSendNotification);
    correctionSummary.setComponentID("spatial.effectiveOptions");
    if (status.getText().isEmpty()) status.setText ("Choose settings, then generate and apply. Existing playback remains until the new result is ready.", juce::dontSendNotification);
}

void SpatializerComponent::rebuildAssignments()
{
    std::vector<std::pair<bool, spatial::SpeakerDirection>> desired;
    if(configuration.rawBrirPlayback)
    {
        for(const auto& d:assignmentLayout(configuration).channels)
            if(!d.isLfe)desired.emplace_back(false,d);
    }
    else if (! configuration.sharedModel && (configuration.destination==spatial::RenderDestination::headphones||configuration.speakerXtcEnabled))
    {
        for (const auto& d : spatial::makeLayout (configuration.listeningLayout).channels)
            if (! d.isLfe) desired.emplace_back (false, d);
        if (configuration.destination == spatial::RenderDestination::speakers)
            for (const auto& d : spatial::makeLayout (configuration.speakerLayout).channels)
                if (! d.isLfe && std::abs (d.elevationDegrees) <= .001) desired.emplace_back (true, d);
    }
    const auto unchanged = rows.size() == desired.size() && std::equal (rows.begin(), rows.end(), desired.begin(),
        [] (const auto& row, const auto& descriptor) { return row->matches (descriptor.first, descriptor.second.id); });
    if (unchanged)
    {
        for (auto& row : rows) row->refresh();
        return;
    }
    rows.clear();
    for (const auto& entry : desired)
    {
        rows.push_back (std::make_unique<AssignmentRow> (*this, entry.first, entry.second));
        content.addAndMakeVisible (*rows.back());
    }
    resized();
}

void SpatializerComponent::chooseImpulse (bool physical, std::string id, bool omni)
{
    if (chooser || (physical && omni)) return;
    const auto current = assignmentFor (physical, id);
    const auto path = omni ? current.omniFile : current.stereoFile;
    chooser = std::make_unique<juce::FileChooser> (omni ? "Attach matching omnidirectional response" : "Choose measured binaural response", juce::File (path), "*.wav;*.wave", true);
    const juce::Component::SafePointer<SpatializerComponent> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe, physical, id = std::move (id), omni] (const juce::FileChooser& selected)
        {
            if (safe == nullptr) return;
            const auto file = selected.getResult();
            // Release the chooser after its callback unwinds; no stale row is captured.
            juce::MessageManager::callAsync ([safe] { if (safe != nullptr) safe->chooser.reset(); });
            if (safe == nullptr || file == juce::File()) return;
            auto next = safe->assignmentFor (physical, id);
            if(safe->configuration.rawBrirPlayback&&!omni)
            {
                juce::AudioFormatManager formats;formats.registerBasicFormats();
                std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
                if(!reader||reader->numChannels<2||reader->numChannels>64)
                {safe->setStatus("Choose a BRIR WAV with 2 to 64 channels.");return;}
                if(reader->numChannels==2){next.leftChannel=0;next.rightChannel=1;}
                else if(next.leftChannel>=(int)reader->numChannels||next.rightChannel>=(int)reader->numChannels)
                {safe->setStatus("The saved ear channels are outside this WAV. Import the multichannel BRIR first or select a stereo BRIR.");return;}
            }
            if (omni) next.omniFile = file.getFullPathName(); else {next.stereoFile = file.getFullPathName();next.stereoSha256.clear();}
            if (safe->setBrirAssignment (physical, next))
            {
                safe->rebuildAssignments();
                if (omni) safe->showCorrectionPopup();
            }
        });
}

void SpatializerComponent::showCorrectionPopup()
{
    if(configuration.rawBrirPlayback){showBrirPreparationPopup();return;}
    if(inlineEditorHost()){std::unique_ptr<juce::Component> content=std::make_unique<CorrectionPopup>(*this);showInlineEditor(content,juce::String::fromUTF8("소스 공간 보정"));return;}
    if (correctionWindow != nullptr) { correctionWindow->toFront (true); return; }
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (new CorrectionPopup (*this));
    options.dialogTitle = "System correction"; options.dialogBackgroundColour = ui::bodyColour();
    options.escapeKeyTriggersCloseButton = true; options.useNativeTitleBar = true; options.resizable = false;
    options.componentToCentreAround = this;
    correctionWindow = options.launchAsync();
}

std::unique_ptr<juce::Component> SpatializerComponent::createPostEqEditor(const juce::File& headphoneMeasurement)
{
    const juce::Component::SafePointer<SpatializerComponent> safe(this);
    auto initial=configuration.postEq;if(configuration.rawBrirPlayback)initial.enabled=configuration.rawHeadphoneEqEnabled;
    const bool measured=headphoneMeasurement!=juce::File{};
    if(measured)
    {
        initial.enabled=true;initial.headphone.enabled=true;
        // This is already a personal measurement, not a site IEM response.
        // Retain reference assets, but do not apply their conversion twice.
        initial.headphone.referencePairEnabled=false;
        // The new WAV replaces the active response source in this draft only.
        initial.headphone.frontalReferenceEnabled=false;
        initial.headphone.ordinaryStereoInputConfirmed=false;
        if(initial.headphone.impulseFile.isEmpty())initial.headphone.managedPolicy=true;
        initial.headphone.impulseFile=headphoneMeasurement.getFullPathName();
        initial.headphone.leftChannel=0;initial.headphone.rightChannel=1;
    }
    auto expected=std::make_shared<juce::String>(postEqOwnerContext(configuration));
    auto editor=std::make_unique<SpatialPostEqComponent>(initial,measured||configuration.rawBrirPlayback||configuration.destination==spatial::RenderDestination::headphones,
        [safe,expected](const spatial::SpatialPostEqSettings& settings){if(safe==nullptr||!safe->isEnabled())return;safe->configuration.postEq=settings;
            if(safe->configuration.rawBrirPlayback)safe->configuration.rawHeadphoneEqEnabled=settings.enabled;
            safe->edited();
            if(safe)*expected=postEqOwnerContext(safe->configuration);
        },measured);
    editor->validateCommit=[safe,expected](juce::String& error)
    {
        if(!safe||!safe->isEnabled()||postEqOwnerContext(safe->configuration)!=*expected)
        {error=juce::String::fromUTF8("재생 구성이 바뀌었거나 편집이 잠겼습니다. 헤드폰 보정을 다시 연 뒤 적용하세요.");return false;}
        return true;
    };
    editor->onCancel=[safe,content=juce::Component::SafePointer<SpatialPostEqComponent>(editor.get())]
    {if(safe&&content&&safe->postEqWindow&&safe->postEqWindow->getContentComponent()==content.getComponent())safe->postEqWindow->exitModalState(0);};
    return editor;
}
void SpatializerComponent::showPostEq()
{
    if(inlineEditorHost()){std::unique_ptr<juce::Component> content=createPostEqEditor();showInlineEditor(content,juce::String::fromUTF8("헤드폰 보정"));return;}
    if(postEqWindow!=nullptr){postEqWindow->toFront(true);return;}
    juce::DialogWindow::LaunchOptions options;options.content.setOwned(createPostEqEditor().release());
    options.dialogTitle=configuration.rawBrirPlayback||configuration.destination==spatial::RenderDestination::headphones?"Headphone EQ":"Renderer post EQ";
    options.dialogBackgroundColour=ui::bodyColour();options.escapeKeyTriggersCloseButton=true;options.useNativeTitleBar=true;
    options.resizable=true;options.componentToCentreAround=this;postEqWindow=options.launchAsync();
}
bool SpatializerComponent::importBrirFile(const juce::File& file,juce::String& error)
{
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if(!reader||reader->sampleRate!=48000||reader->numChannels<2||reader->numChannels>64
        ||reader->lengthInSamples<64)
    {error="BRIR WAV must contain 2 to 64 channels at 48 kHz and at least 64 samples.";return false;}
    const auto layout=assignmentLayout(configuration);
    std::vector<std::string> canonical;
    for(const auto& token:juce::StringArray::fromTokens(spatial::impulseExportOrder(),",",""))
        canonical.push_back(token.trim().toStdString());
    std::vector<std::string> selected;
    for(const auto& direction:layout.channels)
    {
        if(direction.isLfe)continue;
        if(std::find(canonical.begin(),canonical.end(),direction.id)==canonical.end())
        {error="No legacy SPARC export position for "+juce::String(direction.id)+". Choose a stereo BRIR on that direction's row.";return false;}
        selected.push_back(direction.id);
    }
    if(selected.empty()){error="Select at least one BRIR direction.";return false;}
    const bool packed=reader->numChannels==canonical.size()*2;
    if(!packed&&reader->numChannels!=selected.size()*2)
    {error="WAV channel count does not match the selected layouts. Use the full 42-channel BRIR or a file with "
        +juce::String((int)selected.size()*2)+" channels in legacy SPARC export order with missing directions removed.";return false;}
    auto order=canonical;
    if(!packed)order.erase(std::remove_if(order.begin(),order.end(),[&](const auto& id)
        {return std::find(selected.begin(),selected.end(),id)==selected.end();}),order.end());
    auto assignments=configuration.virtualBrirs;
    for(const auto& id:selected)
    {
        const auto position=std::find(order.begin(),order.end(),id)-order.begin();
        auto entry=assignmentFor(false,id);entry.stereoFile=file.getFullPathName();entry.stereoSha256.clear();
        entry.leftChannel=(int)position*2;entry.rightChannel=entry.leftChannel+1;
        const auto found=std::find_if(assignments.begin(),assignments.end(),[&](const auto& a){return a.channelId==id;});
        if(found==assignments.end())assignments.push_back(std::move(entry));else *found=std::move(entry);
    }
    if(assignments.size()>32){error="Too many retained BRIR assignments.";return false;}
    configuration.virtualBrirs=std::move(assignments);
    configuration.measuredYawPoses.clear();
    edited(true,true);
    setStatus("BRIR attached: "+file.getFileName()+". Review the ear channels and prepare the BRIR source before spatial configuration."
        +(reader->lengthInSamples>configuration.brirPlaybackTaps?"\nTail will be cut from "+juce::String(reader->lengthInSamples)
            +" to "+juce::String(configuration.brirPlaybackTaps)+" samples; original WAV unchanged.":juce::String()));
    sourceFeedback.setText ("Attached: " + file.getFileName()
        + (reader->lengthInSamples > configuration.brirPlaybackTaps
            ? "\nTail cut: " + juce::String (reader->lengthInSamples) + " -> " + juce::String (configuration.brirPlaybackTaps) + " samples."
            : "\nReview the L/R channel assignments below."), juce::dontSendNotification);
    sourceFeedback.setTooltip (appliedStatus);
    error.clear();return true;
}

bool SpatializerComponent::importOrirFile(const juce::File& file,juce::String& error)
{
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if(!reader||reader->sampleRate!=48000||reader->numChannels<1||reader->numChannels>32||reader->lengthInSamples<64)
    {error="ORIR WAV must contain 1 to 32 channels at 48 kHz and at least 64 samples.";return false;}
    std::vector<std::string> canonical,selected;
    for(const auto& token:juce::StringArray::fromTokens(spatial::impulseExportOrder(),",",""))canonical.push_back(token.trim().toStdString());
    for(const auto& direction:assignmentLayout(configuration).channels)
    {
        if(direction.isLfe)continue;
        if(std::find(canonical.begin(),canonical.end(),direction.id)==canonical.end())
        {error="No legacy SPARC ORIR channel order for "+juce::String(direction.id)+".";return false;}
        const auto entry=assignmentFor(false,direction.id);
        if(entry.stereoFile.isEmpty())
        {error="Import the corresponding BRIR first: "+juce::String(direction.id)+". No ORIR assignments were changed.";return false;}
        selected.push_back(direction.id);
    }
    if(selected.empty()){error="Select at least one BRIR direction.";return false;}
    const bool packed=reader->numChannels==canonical.size();
    if(!packed&&reader->numChannels!=selected.size())
    {error="ORIR channel count does not match the selected directions. Use the full 21-channel ORIR or "
        +juce::String((int)selected.size())+" channels in legacy SPARC export order with missing directions removed.";return false;}
    auto order=canonical;
    if(!packed)order.erase(std::remove_if(order.begin(),order.end(),[&](const auto& id)
        {return std::find(selected.begin(),selected.end(),id)==selected.end();}),order.end());
    auto assignments=configuration.virtualBrirs;
    for(const auto& id:selected)
    {
        auto found=std::find_if(assignments.begin(),assignments.end(),[&](const auto& a){return a.channelId==id;});
        if(found==assignments.end()){error="Missing corresponding BRIR assignment. No changes applied.";return false;}
        found->omniFile=file.getFullPathName();found->omniChannel=(int)(std::find(order.begin(),order.end(),id)-order.begin());
    }
    configuration.virtualBrirs=std::move(assignments);spatial::reconcileMeasuredYaw(configuration);edited(true,true);
    setStatus("ORIR attached: "+file.getFileName()+". Matching direction channels retained; enable Source ORIR correction only when needed.");
    error.clear();return true;
}

void SpatializerComponent::showOrirImport()
{showImpulseBatchImport();}

bool SpatializerComponent::attachImpulseBatch (const spatial::ImpulseBatchResult& batch, juce::String& error)
{
    if (!spatial::applyImpulseBatch(configuration,batch,error)) return false;
    refreshFromConfiguration();
    edited(false,true);
    setStatus(configuration.rawBrirPlayback?"Attached responses; prepare the BRIR source before spatial configuration.\n"+batch.report
        :"Attached response draft; Generate and apply after reviewing assignments.\n"+batch.report);
    return true;
}
void SpatializerComponent::showImpulseImport()
{showImpulseBatchImport();}

void SpatializerComponent::showImpulseBatchImport()
{
    if(inlineImpulseEditor)return;
    if(impulseImportWindow!=nullptr){impulseImportWindow->toFront(true);return;}
    const juce::Component::SafePointer<SpatializerComponent> safe(this);
    const auto layout=configuration.listeningLayout;
    const auto editorLifetime=std::make_shared<juce::Component::SafePointer<juce::Component>>();
    auto* editor=new SpatialImpulseImportComponent(layout,configuration.speakerDistanceMetres,
        [safe,editorLifetime](const spatial::ImpulseBatchResult& result)
        {
            if(safe==nullptr||!safe->isEnabled()||!*editorLifetime)return;
            juce::String error;
            if(!safe->attachImpulseBatch(result,error))
            {
                if(*editorLifetime)
                {
                    auto* content=editorLifetime->getComponent();
                    if(auto* dialog=dynamic_cast<SpatialImpulseImportComponent*>(content))dialog->showAttachError(error);
                    if(auto* wrapper=dynamic_cast<ScrollableImpulseImport*>(content))wrapper->editor().showAttachError(error);
                }
                if(safe->impulseImportWindow!=nullptr)
                {
                    auto* content=safe->impulseImportWindow->getContentComponent();
                    if(auto* dialog=dynamic_cast<SpatialImpulseImportComponent*>(content))dialog->showAttachError(error);
                    if(auto* wrapper=dynamic_cast<ScrollableImpulseImport*>(content))wrapper->editor().showAttachError(error);
                }
                return;
            }
            dismissFeature(**editorLifetime);
        });
    std::unique_ptr<juce::Component> content(configuration.rawBrirPlayback?static_cast<juce::Component*>(new ScrollableImpulseImport(editor)):editor);
    *editorLifetime=content.get();
    if(inlineEditorHost()){inlineImpulseEditor=content.get();showInlineEditor(content,juce::String::fromUTF8("BRIR / ORIR 가져오기"));return;}
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(content.release());
    options.dialogTitle="Import BRIR / ORIR";
    options.dialogBackgroundColour=ui::bodyColour();options.escapeKeyTriggersCloseButton=true;options.useNativeTitleBar=true;
    options.resizable=true;options.componentToCentreAround=this;impulseImportWindow=options.launchAsync();
    if(impulseImportWindow!=nullptr)impulseImportWindow->setResizeLimits(configuration.rawBrirPlayback?800:1000,configuration.rawBrirPlayback?600:780,1800,1400);
}
void SpatializerComponent::showSweepImport()
{
    if(inlineSweepEditor)return;
    if(importWindow!=nullptr){importWindow->toFront(true);return;}
    const juce::Component::SafePointer<SpatializerComponent> safe(this);
    const auto editorLifetime=std::make_shared<juce::Component::SafePointer<juce::Component>>();
    auto* editor=new SpatialSweepImportComponent([safe,editorLifetime](const std::vector<spatial::BrirAssignment>& assignments,const juce::String& report){
        if(safe==nullptr||!safe->isEnabled()||!*editorLifetime)return;
        for(const auto& entry:assignments){auto& list=safe->configuration.virtualBrirs;
            const auto it=std::find_if(list.begin(),list.end(),[&](const auto& v){return v.channelId==entry.channelId;});
            if(it==list.end())list.push_back(entry);else *it=entry;}
        safe->configuration.measuredYawPoses.clear();
        safe->configuration.sharedModel=false;safe->configuration.virtualLayout=spatial::LayoutKind::combined;
        safe->configuration.listeningLayout=spatial::LayoutKind::combined;
        for(int kind=0;kind<=10;++kind){const auto layout=spatial::makeLayout((spatial::LayoutKind)kind);size_t count=0;bool matches=true;
            for(const auto& channel:layout.channels)if(!channel.isLfe){++count;matches &= std::any_of(assignments.begin(),assignments.end(),[&](const auto& a){return a.channelId==channel.id;});}
            if(matches&&count==assignments.size()){safe->configuration.listeningLayout=(spatial::LayoutKind)kind;break;}}
        safe->refreshFromConfiguration();safe->edited(true,true);if(safe)safe->setStatus("Imported draft; prepare the BRIR source after reviewing assignments.\n"+report);
        dismissFeature(**editorLifetime);
    });
    std::unique_ptr<juce::Component> content(editor);
    *editorLifetime=content.get();
    if(inlineEditorHost()){inlineSweepEditor=content.get();showInlineEditor(content,juce::String::fromUTF8("스윕 녹음 가져오기"));return;}
    juce::DialogWindow::LaunchOptions options;options.content.setOwned(content.release());options.dialogTitle="Import referenced sweeps";
    options.dialogBackgroundColour=ui::bodyColour();options.escapeKeyTriggersCloseButton=true;options.useNativeTitleBar=true;
    options.resizable=true;options.componentToCentreAround=this;importWindow=options.launchAsync();
}
void SpatializerComponent::estimateHeadSize()
{
    const auto snapshot=configuration;const auto generation=headEstimateGeneration;const auto token=++*generation;
    const juce::Component::SafePointer<SpatializerComponent> safe(this);
    setStatus("Estimating equivalent head size from measured ITDs...");
    std::thread([snapshot,generation,token,safe]{
        juce::String error;double fitted=0;bool valid=false;
        const auto cancelled=[generation,token]{return generation->load()!=token;};
        try{
            juce::AudioFormatManager formats;formats.registerBasicFormats();std::vector<spatial::StereoBrir> raw;
            for(const auto& direction:spatial::makeLayout(snapshot.listeningLayout).channels){if(direction.isLfe)continue;if(cancelled())return;
                const auto entry=std::find_if(snapshot.virtualBrirs.begin(),snapshot.virtualBrirs.end(),[&](const auto& a){return a.channelId==direction.id;});
                if(entry==snapshot.virtualBrirs.end()){error="Missing BRIR: "+juce::String(direction.id);break;}
                auto loaded=spatial::loadStereoBrir({juce::String(direction.id),direction.azimuthDegrees,direction.elevationDegrees,entry->distanceMetres,false},juce::File(entry->stereoFile),formats,entry->leftChannel,entry->rightChannel);
                if(!loaded){error=loaded.error;break;}
                if(snapshot.correctionMode!=0&&!spatial::loadOmnidirectionalImpulse(loaded.response,juce::File(entry->omniFile),formats,error,entry->omniChannel))break;
                raw.push_back(std::move(loaded.response));}
            if(error.isEmpty()){
                spatial::HeadCentreSettings settings;settings.earSpacingCm=snapshot.earSpacingCm;settings.itdPolicy=snapshot.headphoneItdPolicy;
                // Estimate physical head geometry from the original ear pair;
                // a source cross-matrix is not an anatomical measurement.
                spatial::SpatialOmniCorrectionSettings correction;correction.enabled=false; // Anatomical estimate uses original measured ears; retired ORIR SISO is never executed.
                correction.design.correctionHighHz=snapshot.correctionUpperHz;correction.design.stableFdwCycles=snapshot.fdwCycles;
                const auto result=spatial::prepareHeadphoneBrirs(raw,settings,correction,cancelled);
                if(!result)error=result.error;else if(!result.headModelFitted)error="No reliable equivalent-head fit. Existing spacing retained.";
                else{fitted=result.effectiveEarSpacingCm;valid=true;}}
        }catch(...){error="Head size estimation failed; existing spacing retained.";}
        if(cancelled())return;
        juce::MessageManager::callAsync([safe,generation,token,valid,fitted,error]{if(safe==nullptr||generation->load()!=token)return;
            if(valid){safe->configuration.earSpacingCm=fitted;safe->refreshFromConfiguration();safe->edited();safe->setStatus("Equivalent head diameter estimate: "+juce::String(fitted,2)+" cm. Not anatomical identification. Generate and apply to use this fallback.");}
            else safe->setStatus(error);});
    }).detach();
}

void SpatializerComponent::showResultDetails()
{
    if (appliedStatus.isEmpty()) return;
    if (resultWindow != nullptr) { resultWindow->toFront (true); return; }
    auto* editor = new juce::TextEditor();
    ui::styleTextEditor (*editor);
    editor->setMultiLine (true, true); editor->setReadOnly (true);
    editor->setScrollbarsShown (true); editor->setCaretVisible (false);
    editor->setText (appliedStatus, false); editor->setSize (820, 520);
    std::unique_ptr<juce::Component> content(editor);
    if(showInlineEditor(content,juce::String::fromUTF8("렌더러 결과 상세")))return;
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (content.release()); options.dialogTitle = "Renderer result details";
    options.dialogBackgroundColour = ui::bodyColour(); options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true; options.resizable = true; options.componentToCentreAround = this;
    resultWindow = options.launchAsync();
}

void SpatializerComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour());
    if (configuration.rawBrirPlayback)
        for (const auto& card : { playbackCard, sourceCard, levelCard, assignmentsCard })
            ui::paintCard (g, card);
    if (peakBarBounds.isEmpty()) return;
    const auto meter = peakBarBounds.toFloat();
    const auto xFor = [&] (float db)
    { return juce::jmap (juce::jlimit (-90.0f, 12.0f, db), -90.0f, 12.0f, meter.getX(), meter.getRight()); };
    g.setColour (ui::textColour().withAlpha (0.12f));
    g.fillRoundedRectangle (meter, 4.0f);
    g.setColour (peakClipped ? juce::Colour (0xffa83c35)
                 : currentPeakDb >= -6.0f ? juce::Colour (0xffad741e) : ui::accentColour());
    g.fillRoundedRectangle (meter.withRight (xFor (currentPeakDb)), 4.0f);
    g.setColour (juce::Colours::white);
    g.drawVerticalLine ((int) xFor (maximumPeakDb), meter.getY(), meter.getBottom());
    g.setColour (ui::textColour().withAlpha (0.7f));
    g.drawVerticalLine ((int) xFor (0.0f), meter.getY(), meter.getBottom());
}
void SpatializerComponent::resized()
{
    peakBarBounds = {};
    playbackCard = {}; sourceCard = {}; levelCard = {}; assignmentsCard = {};
    auto area = getLocalBounds().reduced (14);
    if(configuration.rawBrirPlayback)
    {
        const auto layout = ui::layoutCards (getWidth(), headphoneCardHeights());
        playbackCard = layout.cards[0];
        if (configuration.destination == spatial::RenderDestination::speakers && speakerHeaderBounds)
            playbackCard = speakerHeaderBounds (getWidth());
        auto playback = playbackCard.reduced (14, 10);
        auto headline = playback.removeFromTop (34);
        stageBypass.setBounds (headline.removeFromRight (216));
        if (configuration.destination == spatial::RenderDestination::headphones)
        {
            headline.removeFromRight (10);
            resultButton.setBounds (headline.removeFromRight (138));
        }
        title.setBounds (headline);
        runtimeStatus.setBounds (playback.removeFromTop (24));
        playbackDetail.setBounds (playback.removeFromTop (32));
        auto mode = playback.removeFromTop (38);
        destinationLabel.setBounds (mode.removeFromLeft (60));
        destination.setBounds (mode.removeFromLeft (180).reduced (0, 1));
        mode.removeFromLeft (18);
        if (configuration.destination == spatial::RenderDestination::headphones)
        {
            processingLabel.setBounds (mode.removeFromLeft (82));
            headphoneRendering.setBounds (mode.reduced (0, 1));
        }
        else
        {
            processingLabel.setBounds(mode.removeFromLeft(82));
            speakerSource.setBounds(mode.reduced(0,1));
        }
        description.setBounds (playback.removeFromTop (40));
        legacyButton.setBounds ({}); applyButton.setBounds ({}); status.setBounds ({});
        area.removeFromTop (12);
        if(configuration.destination==spatial::RenderDestination::speakers)
        {
            if(speakerContent!=nullptr)
                speakerContent->setBounds (speakerHeaderBounds ? getLocalBounds()
                    : getLocalBounds().withTrimmedTop (playbackCard.getBottom() + 12));
            speakerPlaceholder.setBounds(area.removeFromTop(32));
            return;
        }

        sourceCard = layout.cards[2];
        auto sources = sourceCard.reduced (14, 10);
        sourceHeading.setBounds (sources.removeFromTop (28));
        auto layouts = sources.removeFromTop (36);
        auto first = layouts.removeFromLeft (layouts.getWidth()/2);
        first.removeFromRight (14);
        listeningLabel.setBounds (first.removeFromLeft (66));
        listening.setBounds (first.reduced (0, 1));
        secondLayoutLabel.setBounds (layouts.removeFromLeft (132));
        secondListening.setBounds (layouts.reduced (0, 1));
        sources.removeFromTop (6);
        auto actions = sources.removeFromTop (34);
        impulseImportButton.setBounds (actions.removeFromLeft (210)); actions.removeFromLeft (12);
        omniImportButton.setBounds (actions.removeFromLeft (290));
        sources.removeFromTop (6);
        auto length=sources.removeFromTop(34);lengthLabel.setBounds(length.removeFromLeft(115));playbackLength.setBounds(length.removeFromLeft(260));
        sources.removeFromTop (6);
        auto preparation = sources.removeFromTop (34);
        etcButton.setBounds({});latencyButton.setBounds({});
        sourceFeedback.setBounds (preparation);
        area.removeFromTop (12);

        inlinePreparation->setBounds (layout.cards[3]);
        inlineDecay->setBounds (layout.cards[4]);
        inlineLatency->setBounds (layout.cards[5]);
        levelCard = layout.cards[1];
        auto levels = levelCard.reduced (14, 10);
        levelHeading.setBounds (levels.removeFromTop (28));
        auto gains = levels.removeFromTop (36);
        autoGain.setBounds (gains.removeFromLeft (116));
        trimLabel.setBounds (gains.removeFromLeft (80));
        gainTrim.setBounds (gains.removeFromLeft (210).reduced (0, 1));
        auto bypass = levels.removeFromTop (36);
        bypassGainLabel.setBounds(bypass.removeFromLeft(196));
        bypassGain.setBounds(bypass.removeFromLeft(210).reduced(0,1));
        auto correction = levels.removeFromTop (36);
        postEqButton.setBounds (correction.removeFromLeft (154).reduced (0, 1)); correction.removeFromLeft (10);
        headphoneEqStatus.setBounds (correction);
        gainRuntimeStatus.setBounds ({});
        auto peaks = levels.removeFromTop (32);
        resetPeak.setBounds (peaks.removeFromRight (96)); peakStatus.setBounds (peaks);
        levels.removeFromTop (6);
        peakBarBounds = levels.removeFromTop (12);
        area.removeFromTop (12);

        assignmentsCard = layout.cards[6];
        auto assignments = assignmentsCard.reduced (14, 10);
        auto assignmentActions=assignments.removeFromTop(36);
        if(exportInstalled.isVisible())
        {
            exportInstalled.setBounds(assignmentActions.removeFromRight(270).reduced(0,2));
            assignmentActions.removeFromRight(10);
        }
        assignmentsHeading.setBounds(assignmentActions);
        viewport.setBounds (assignments);
        const int width = std::max (700, viewport.getWidth()-viewport.getScrollBarThickness());
        content.setSize (width, 30+(int)rows.size()*40);
        auto header = juce::Rectangle<int>(0,0,width,30).reduced(2,4);
        directionHeader.setBounds(header.removeFromLeft(180));
        brirHeader.setBounds(header.removeFromLeft(std::max(160,header.getWidth()-250)).reduced(3,0));
        leftHeader.setBounds(header.removeFromLeft(90).reduced(3,0));rightHeader.setBounds(header.removeFromLeft(90).reduced(3,0));
        clearHeader.setBounds(header.removeFromLeft(70).reduced(3,0));
        for(size_t i=0;i<rows.size();++i)rows[i]->setBounds(0,30+(int)i*40,width,40);
        return;
    }
    auto headline = area.removeFromTop (34); legacyButton.setBounds (headline.removeFromRight (160)); title.setBounds (headline);
    description.setBounds (area.removeFromTop (48));
    const auto two = [&area] (juce::Label& a, juce::Component& x, juce::Label& b, juce::Component& y)
    {
        auto line = area.removeFromTop (38); auto left = line.removeFromLeft (line.getWidth()/2); left.removeFromRight (10);
        a.setBounds (left.removeFromLeft (170)); x.setBounds (left.reduced (2, 3)); b.setBounds (line.removeFromLeft (170)); y.setBounds (line.reduced (2, 3));
    };
    two (destinationLabel, destination, modelLabel, model); two (listeningLabel, listening, speakerLabel, speakers);
    auto geometry = area.removeFromTop (38);
    const int third = geometry.getWidth()/3;
    for (auto pair : { std::pair<juce::Label*,juce::Slider*> { &earLabel, &earSpacing }, { &distanceLabel, &distance }, { &regularizationLabel, &regularization } })
    { auto part = geometry.removeFromLeft (third); pair.first->setBounds (part.removeFromLeft (120)); pair.second->setBounds (part.reduced (2, 3)); }
    auto actions = area.removeFromTop (36); applyButton.setBounds ({}); correctionButton.setBounds (actions.removeFromLeft (180).reduced (2, 2));
    postEqButton.setBounds(actions.removeFromLeft(140).reduced(2,2));speakerXtc.setBounds(actions.removeFromLeft(150));
    if(configuration.destination==spatial::RenderDestination::headphones)
    {
        auto row=area.removeFromTop(34);itdPolicyLabel.setBounds(row.removeFromLeft(170));
        itdPolicy.setBounds(row.removeFromLeft(400).reduced(2,2));etcButton.setBounds(row.removeFromLeft(185).reduced(2,2));
    }
    auto tools=area.removeFromTop(36);    impulseImportButton.setBounds(tools.removeFromLeft(190).reduced(2,2));
    importButton.setBounds(tools.removeFromLeft(180).reduced(2,2));estimateButton.setBounds(tools.removeFromLeft(180).reduced(2,2));
    voicingButton.setBounds (tools.removeFromLeft (195).reduced (2, 2));
    correctionSummary.setBounds (area.removeFromTop (42));
    auto footer = area.removeFromBottom (58); resultButton.setBounds (footer.removeFromRight (150).reduced (2, 10)); status.setBounds (footer.reduced (0, 5));
    responseHeading.setBounds (area.removeFromTop (26)); columnHeading.setBounds (area.removeFromTop (24));
    viewport.setBounds (area);
    const auto width = std::max (1020, viewport.getWidth()-viewport.getScrollBarThickness());
    content.setSize (width, std::max (1, (int) rows.size()*40));
    for (size_t i = 0; i < rows.size(); ++i) rows[i]->setBounds (0, (int) i*40, width, 40);
}
} // namespace xtc

namespace xtc
{
bool SpatializerComponent::sourceMimoEnvironmentAvailable() const
{
    return configuration.destination==spatial::RenderDestination::headphones
        &&(!readSourceMimoEnvironment||readSourceMimoEnvironment());
}
void SpatializerComponent::showMimoDesigner()
{
    if(!isEnabled()||!sourceMimoEnvironmentAvailable()||inlineMimoEditor)return;
    if(mimoWindow&&mimoWindow->isVisible()){mimoWindow->toFront(true);return;}
    auto recipe=mimo::copy(configuration.sourceMimoRecipe);if(!recipe.isObject()||!mimo::validRecipe(recipe))recipe=mimo::emptyRecipe(true);
    const juce::Component::SafePointer<SpatializerComponent> safe(this);
    const auto context=std::make_shared<juce::String>(mimo::fingerprint(configuration.sourceMimoRecipe));
    const auto editorLifetime=std::make_shared<juce::Component::SafePointer<juce::Component>>();
    auto capture=[safe,editorLifetime]()->MimoDesigner::CaptureWork
    {if(!safe||!safe->isEnabled()||!safe->sourceMimoEnvironmentAvailable()||!*editorLifetime)return {};const auto snapshot=safe->configuration;return [snapshot](const juce::File& dir,const MimoDesigner::Cancel& cancel){return mimo::captureSource(snapshot,dir,cancel);};};
    auto draft=[safe,context,editorLifetime](juce::var r){if(!safe||!safe->isEnabled()||!safe->sourceMimoEnvironmentAvailable()||!*editorLifetime||mimo::fingerprint(safe->configuration.sourceMimoRecipe)!=*context)return;safe->configuration.sourceMimoRecipe=std::move(r);*context=mimo::fingerprint(safe->configuration.sourceMimoRecipe);if(safe->onMimoAuthoringEdited)safe->onMimoAuthoringEdited();};
    const auto panelIdentity=std::make_shared<juce::Component::SafePointer<SourceMimoPanel>>();
    auto apply=[safe,context,editorLifetime,panelIdentity](const juce::File& file,const juce::String& hash,MimoDesigner::Completion done)
    {
        if(!safe||!safe->isEnabled()||!*editorLifetime){done(false,juce::String::fromUTF8("편집 창이 닫혔거나 잠겨 있습니다."));return;}
        if(!safe->sourceMimoEnvironmentAvailable()){done(false,juce::String::fromUTF8("가상 소스 MIMO는 헤드폰 청취 환경에서 사용합니다. 스피커는 저역·룸 보정의 물리 출력 MIMO를 사용하세요."));return;}
        if(mimo::fingerprint(safe->configuration.sourceMimoRecipe)!=*context){done(false,juce::String::fromUTF8("프로젝트나 설계 설정이 바뀌었습니다. MIMO 설계를 다시 여세요."));return;}
        if(!safe->configuration.rawBrirPlayback||safe->configuration.sharedModel||safe->configuration.learnedHrtfEnabled){done(false,juce::String::fromUTF8("소스 MIMO를 적용하려면 측정한 BRIR을 사용하세요. 가져온 HRTF 모델에는 적용할 수 없습니다."));return;}
        const auto snapshot=safe->configuration;const auto identity=mimo::fingerprint(spatial::serialise(snapshot));
        juce::Thread::launch([safe,file,hash,snapshot,identity,editorLifetime,panelIdentity,done=std::move(done)]()mutable
        {
            auto candidate=snapshot;candidate.sourceMimoFile=file.getFullPathName();candidate.sourceMimoSha256=hash;
            const bool sharedReference=!mimo::hasAutomaticSourceReference(candidate.sourceMimoRecipe)
                &&(bool)candidate.sourceMimoRecipe["reference_confirmed"];
            candidate.sourceMimoSharedReference=sharedReference;candidate.correctionMode=4;
            const auto error=spatial::preflightSourceOrirMimoAdmission(candidate);
            juce::MessageManager::callAsync([safe,file,hash,identity,error,sharedReference,editorLifetime,panelIdentity,done=std::move(done)]()mutable
            {
                if(!safe||!safe->isEnabled()||!*editorLifetime){done(false,juce::String::fromUTF8("편집 창이 닫혔거나 잠겨 있습니다."));return;}
                if(!safe->sourceMimoEnvironmentAvailable()){done(false,juce::String::fromUTF8("청취 환경이 바뀌었습니다. 헤드폰 환경에서 가상 소스 MIMO를 다시 여세요."));return;}
                if(error.isNotEmpty()){done(false,spatial::spatialErrorText(error,"소스 MIMO를 적용할 수 없습니다. ORIR과 준비 설정을 확인하세요."));return;}
                if(mimo::fingerprint(spatial::serialise(safe->configuration))!=identity){done(false,juce::String::fromUTF8("확인하는 중에 프로젝트나 응답 설정이 바뀌었습니다. 다시 적용하세요."));return;}
                safe->configuration.sourceMimoFile=file.getFullPathName();safe->configuration.sourceMimoSha256=hash;
                safe->configuration.sourceMimoSharedReference=sharedReference;safe->configuration.correctionMode=4;
                safe->edited(false,true);if(safe)safe->prepareBrirSource();if(*panelIdentity)(*panelIdentity)->refresh();done(true,{});
            });
        });
    };
    auto designer=std::make_unique<MimoDesigner>(recipe,std::move(capture),std::move(draft),std::move(apply));
    *editorLifetime=designer.get();
    auto panel=std::make_unique<SourceMimoPanel>(*this,std::move(designer),inlineEditorHost()!=nullptr);*panelIdentity=panel.get();
    std::unique_ptr<juce::Component> editor=std::move(panel);
    if(inlineEditorHost()){inlineMimoEditor=editor.get();showInlineEditor(editor,juce::String::fromUTF8("가상 소스 ORIR MIMO 설계"));return;}
    class SourceMimoWindow final:public juce::DocumentWindow
    {
    public:
        explicit SourceMimoWindow(std::unique_ptr<juce::Component> content)
            :DocumentWindow(juce::String::fromUTF8("SPARC DSP · 가상 소스 MIMO"),ui::bodyColour(),allButtons)
        {setUsingNativeTitleBar(true);setResizable(true,true);setContentOwned(content.release(),true);centreWithSize(1080,800);setVisible(true);}
        void closeButtonPressed()override{setVisible(false);clearContentComponent();}
    };
    mimoWindow=std::make_unique<SourceMimoWindow>(std::move(editor));
}
}
