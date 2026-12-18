#include "RoutingToolbarComponents.h"
#include "PlaybackOutputControls.h"

#include "RoutingComponent.h"
#include "Audio/Engine/InputHeadroomAdvice.h"
#include "Audio/Spatial/SpatialGraph.h"
#include "Ui/Spatial/PlaybackReadiness.h"
#include "UiTheme.h"

#include <algorithm>

namespace xtc
{
namespace
{
const auto accentColour = ui::accentColour();

int wrappedButtonRows (int width, const std::vector<int>& buttonWidths)
{
    auto rows = 1;
    auto rowWidth = 0;
    for (const auto buttonWidth : buttonWidths)
    {
        const auto nextWidth = rowWidth == 0 ? buttonWidth : rowWidth + 8 + buttonWidth;
        if (rowWidth != 0 && nextWidth > width)
        {
            ++rows;
            rowWidth = buttonWidth;
        }
        else
        {
            rowWidth = nextWidth;
        }
    }
    return rows;
}

template <typename ButtonContainer>
void layoutWrappedButtons (juce::Rectangle<int> area, ButtonContainer& buttons, const std::vector<int>& buttonWidths)
{
    auto x = area.getX();
    auto y = area.getY();
    for (size_t index = 0; index < buttons.size(); ++index)
    {
        const auto buttonWidth = juce::jmin (buttonWidths[index], area.getWidth());
        if (x != area.getX() && x + buttonWidth > area.getRight())
        {
            x = area.getX();
            y += 38;
        }
        buttons[index]->setBounds (x, y, buttonWidth, 30);
        x += buttonWidth + 8;
    }
}
}

PlaybackStatusComponent::PlaybackStatusComponent (AudioEngine& source) : engine (source)
{
    setComponentID ("playback.status");
    int index = 0;
    for (auto* label : {&heading, &mode, &path, &readiness})
    {
        addAndMakeVisible (*label);
        label->setComponentID ("playback.status." + juce::String (index++));
        label->setColour (juce::Label::textColourId, ui::textColour());
        label->setFont (juce::FontOptions (15.0f));
        label->setJustificationType (juce::Justification::topLeft);
        label->setMinimumHorizontalScale(1.f);
    }
    details.setComponentID("playback.status.4");details.setMultiLine(true);details.setReadOnly(true);details.setScrollbarsShown(true);details.setFont(juce::FontOptions(15.f));addAndMakeVisible(details);
    heading.setText (juce::String::fromUTF8("재생 경로"), juce::dontSendNotification);
    heading.setFont (juce::FontOptions (20.0f, juce::Font::bold));
    mode.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    addChildComponent(recovery);ui::styleSecondaryButton(recovery);recovery.setComponentID("playback.recovery");
    recovery.onClick=[this]{refresh();if(recoveryAction!=PlaybackRecoveryAction::none&&onRecovery)onRecovery(recoveryAction);};
    detailsToggle.setButtonText(juce::String::fromUTF8("처리 상세 보기..."));detailsToggle.setComponentID("playback.processingDetails");
    ui::styleSecondaryButton(detailsToggle);addAndMakeVisible(detailsToggle);
    detailsToggle.onClick=[this]
    {
        detailsExpanded=!detailsExpanded;
        detailsToggle.setButtonText(detailsExpanded?juce::String::fromUTF8("상세 접기"):juce::String::fromUTF8("처리 상세 보기..."));
        details.setVisible(detailsExpanded);resized();
        if(onPreferredHeightChanged)onPreferredHeightChanged();
    };
    heading.setVisible(false);path.setVisible(false);details.setVisible(false);
    refresh();
}
void PlaybackStatusComponent::refresh()
{
    const auto summary = [&]
    {
        if (read) return read();
        const auto accepted = engine.getAcceptedSpatialState();
        const auto* installed = accepted.graph ? &accepted.graph->design().configuration : nullptr;
        return makePlaybackPresentation (installed ? *installed : spatial::SpatialConfiguration{}, installed,
            accepted.spatialEnabled, engine.getSpatialFault(), false, false, {}, {});
    }();
    const auto update = [] (auto& label, const juce::String& value)
    {
        if (label.getText() != value) label.setText (value, juce::dontSendNotification);
        label.setTooltip (value);
    };
    auto headline = summary.title;
    update (path, summary.signalPath);
    const auto diagnostic = engine.getRealtimeAudioDiagnostics();
    const bool stale = callbackProgress.stalled (diagnostic, juce::Time::getMillisecondCounter());
    bool inputDisconnected=false,renderBlocked=false;
    auto health = playbackReadiness (diagnostic, engine.isSystemPresetTransactionActive(), stale, engine.isFixedRmsCalibrationPending());
    if (engine.isUsingVirtualAvrInput())
    {
        const auto input = engine.getVirtualAvrDiagnostics();
        inputDisconnected=!input.connected;renderBlocked=input.renderBlocked;
        if (input.renderBlocked) health = juce::String::fromUTF8("AVR 렌더링 차단: ") + juce::String (input.renderBlockReason);
        else if (!input.connected) health += juce::String::fromUTF8(" AVR 입력: ") + juce::String (input.message);
    }
    const auto measurement=readMeasurementOwner?readMeasurementOwner():PlaybackMeasurementOwner::none;
    recoveryAction=playbackRecoveryAction(diagnostic,engine.isSystemPresetTransactionActive(),stale,
        engine.isFixedRmsCalibrationPending(),engine.getAcceptedSpatialState().graph!=nullptr,inputDisconnected,renderBlocked,measurement);
    if(recoveryAction==PlaybackRecoveryAction::roomMeasurement)
    {
        headline=juce::String::fromUTF8("재생: 실내 측정 진행 중");
        health=juce::String::fromUTF8("실내 측정이 진행 중입니다. 출력 선택과 청취 레벨은 잠겨 있습니다. 측정 화면에서 진행 상태를 확인하세요.");
    }
    else if(recoveryAction==PlaybackRecoveryAction::headphoneWornMeasurement)
    {
        headline=juce::String::fromUTF8("재생: 헤드폰 착용 측정 진행 중");
        health=juce::String::fromUTF8("헤드폰 착용 SUB 측정이 진행 중입니다. 출력 선택과 청취 레벨은 잠겨 있습니다. 해당 측정 화면에서 진행 상태를 확인하세요.");
    }
    else if(measurement==PlaybackMeasurementOwner::unknown&&diagnostic.audioRunning&&diagnostic.outputRateReady
        &&!diagnostic.spatialFaultCode&&!diagnostic.outputMatrixFaultCode&&!engine.isSystemPresetTransactionActive()&&!renderBlocked)
    {
        headline=juce::String::fromUTF8("재생: 측정 진행 중");
        health=juce::String::fromUTF8("측정이 진행 중입니다. 출력 선택과 청취 레벨은 잠겨 있습니다. 측정을 시작한 창에서 진행 상태를 확인하세요.");
    }
    if(recoveryAction==PlaybackRecoveryAction::outputReview&&readOutputRecovery)
    {
        recoveryAction=readOutputRecovery(recoveryAction);
        if(recoveryAction==PlaybackRecoveryAction::headphoneConnections)
            health=juce::String::fromUTF8("재생 보류: 환경 설정에서 헤드폰 L/R 채널을 확인하세요. 활성 SUB/TR와 겹치지 않는 서로 다른 채널을 선택하세요.");
        else if(recoveryAction==PlaybackRecoveryAction::outputAssignments)
            health=juce::String::fromUTF8("재생 보류: 배정된 스피커 출력이 없습니다. 출력 채널에서 스피커를 연결하세요.");
        else if(recoveryAction==PlaybackRecoveryAction::audioDevices)
            health=juce::String::fromUTF8("재생 보류: 포함된 출력을 사용할 수 없습니다. 오디오 장치와 활성 채널을 확인하거나 재생 화면에서 해당 SUB/TR를 제외하세요.");
        else if(recoveryAction==PlaybackRecoveryAction::renderer)
            health=juce::String::fromUTF8("재생 보류: 공간 처리 준비에 실패했습니다. 공간 편집기에서 결과를 확인하고 재시도하세요.");
    }
    if(recoveryAction==PlaybackRecoveryAction::renderer&&!diagnostic.playbackOutputHeld&&!engine.getAcceptedSpatialState().graph)health=juce::String::fromUTF8("설정 미완료: 선택한 출력의 공간 필터를 준비하세요.");
    update(mode,headline);
    update(readiness,health);
    update(details,summary.title+"\n\n"+summary.signalPath+"\n\n"+health+"\n\n"+summary.detail);
    const auto caption=playbackRecoveryCaption(recoveryAction);
    const bool showRecovery=recoveryAction!=PlaybackRecoveryAction::none;
    const bool layoutChanged=recovery.isVisible()!=showRecovery;
    if(recovery.getButtonText()!=caption)recovery.setButtonText(caption);
    recovery.setVisible(showRecovery);if(layoutChanged)resized();
}
void PlaybackStatusComponent::paint (juce::Graphics& g) { ui::paintCard (g, getLocalBounds()); }
void PlaybackStatusComponent::resized()
{
    auto area = getLocalBounds().reduced (14, 8);
    auto actions=area.removeFromBottom(32);
    detailsToggle.setBounds(actions.removeFromRight(190));actions.removeFromRight(8);
    recovery.setBounds(recovery.isVisible()?actions.removeFromLeft(juce::jmin(230,actions.getWidth())):juce::Rectangle<int>{});
    heading.setBounds({});path.setBounds({});
    if(detailsExpanded){details.setBounds(area.removeFromBottom(168));area.removeFromBottom(8);}
    else details.setBounds({});
    mode.setBounds(area.removeFromTop(getWidth()<850?40:28));
    readiness.setBounds(area);
}

PlaybackSettingsComponent::PlaybackSettingsComponent (RoutingComponent& ownerToUse) : owner (ownerToUse)
{
    setComponentID ("playback.settings");
    addAndMakeVisible(listening);
    listening.onPreferredHeightChanged=[this]{resized();if(onPreferredHeightChanged)onPreferredHeightChanged();};
    listening.read=[this]{return owner.readListening?owner.readListening():ListeningSelection{false,false,true,false,0};};
    listening.editWindowsFormat=[this](avr::WindowsInputFormat f){if(owner.editWindowsInput)owner.editWindowsInput(f);};
    listening.refreshWindowsFormat=[this]{if(owner.refreshWindowsInput)owner.refreshWindowsInput();};
    listening.editPresentation=[this](bool stereo,bool xtc){if(owner.editListening)owner.editListening(stereo,xtc);listening.refresh();};
    listening.editSpatialBypass=[this](bool bypass){if(owner.editSpatialBypass)owner.editSpatialBypass(bypass);listening.refresh();};
    listening.editStereoXtc=[this](bool stereo){if(owner.editStereoXtc)owner.editStereoXtc(stereo);listening.refresh();};
    listening.editDownmix=[this](bool enabled){if(owner.editDownmix)owner.editDownmix(enabled);listening.refresh();};
    listening.editConventionalPlayback=[this]{if(owner.editConventionalPlayback)owner.editConventionalPlayback();listening.refresh();};
    listening.editStereoTracking=[this](bool on){if(owner.editStereoTracking)owner.editStereoTracking(on);listening.refresh();};
    listening.editTrackingDistance=[this](double metres){if(owner.editTrackingDistance)owner.editTrackingDistance(metres);listening.refresh();};
    listening.editAtmos=[this](double db,juce::String& error){return owner.setAtmosGainDb(db,error);};
    title.setText (juce::String::fromUTF8("청취 제어"), juce::dontSendNotification);
    title.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    description.setText (juce::String::fromUTF8("설정 순서: 오디오 장치 > 출력 채널 > 청취 처리"), juce::dontSendNotification);
    description.setTooltip(juce::String::fromUTF8("입출력 장치를 고르고 채널을 배정한 뒤 청취 처리를 설정하세요. 아래 버튼으로 해당 설정을 엽니다. 실내 보정은 선택 사항이며 청취 설정 변경은 자동으로 준비됩니다."));
    const std::array<juce::String, 6> names { juce::String::fromUTF8("청취 처리 설정"), juce::String::fromUTF8("가상 응답 전처리"), juce::String::fromUTF8("헤드폰 보정"),
        juce::String::fromUTF8("출력 보정"), juce::String::fromUTF8("출력 채널"), juce::String::fromUTF8("오디오 장치") };
    const std::array<juce::String, 6> tips {
        juce::String::fromUTF8("일반 스피커 BED·객체 재생, 공간 처리, XTC와 독립 다운믹스를 설정합니다."),
        juce::String::fromUTF8("음장 소스의 EQ와 저음을 준비합니다. 전체 입력 EQ와 별도입니다."),
        juce::String::fromUTF8("헤드폰 렌더러에 사용할 목표 응답과 보정 필터를 설정합니다."),
        juce::String::fromUTF8("실내 목표 응답과 FIR 보정을 설계합니다. 출력별 수동 EQ는 실내 보정 > 출력에 있습니다."),
        juce::String::fromUTF8("사용할 장치 출력에 스피커, SUB, TR, 사용자 채널을 배정합니다. 헤드폰 채널은 환경 설정에 있습니다."),
        juce::String::fromUTF8("환경 설정에서 입력 소스, 출력 장치, 드라이버 버퍼 크기를 선택합니다.") };
    const std::array<RoutingComponent::PlaybackSetting,6> destinations {
        RoutingComponent::PlaybackSetting::renderer,RoutingComponent::PlaybackSetting::sourceTone,
        RoutingComponent::PlaybackSetting::headphone,RoutingComponent::PlaybackSetting::roomTone,
        RoutingComponent::PlaybackSetting::outputAssignments,RoutingComponent::PlaybackSetting::deviceBuffer };
    for (size_t i = 0; i < buttons.size(); ++i)
    {
        auto& button = buttons[i]; button.setButtonText (names[i]); button.setTooltip (tips[i]);
        button.setComponentID ("playback.setting." + juce::String ((int) i));
        ui::styleSecondaryButton (button); addAndMakeVisible (button);
        button.onClick = [this, target=destinations[i]] { if (!canonicalNavigation&&owner.onPlaybackSettingRequested)
            owner.onPlaybackSettingRequested (target); };
    }
    const juce::String groups[]={juce::String::fromUTF8("입출력 연결"),juce::String::fromUTF8("청취·공간"),juce::String::fromUTF8("보정 설계")};
    for(size_t i=0;i<shortcutGroups.size();++i)
    {
        auto& label=shortcutGroups[i];label.setText(groups[i],juce::dontSendNotification);
        label.setComponentID("playback.settingGroup."+juce::String((int)i));
        label.setFont(juce::FontOptions(16.f,juce::Font::bold));label.setBorderSize(juce::BorderSize<int>(0));
        label.setMinimumHorizontalScale(1.f);label.setJustificationType(juce::Justification::centredLeft);
        label.setColour(juce::Label::textColourId,ui::textColour());addAndMakeVisible(label);
    }
    trLabel.setText (juce::String::fromUTF8("TR / SUB 출력"), juce::dontSendNotification);
    ui::styleComboBox (trOutput); ui::styleSecondaryButton (trEdit);
    trFeeds.setButtonText(juce::String::fromUTF8("장면 믹스..."));ui::styleSecondaryButton(trFeeds);trFeeds.setComponentID("playback.trFeeds");
    trFeeds.setTooltip(juce::String::fromUTF8("공통 장면의 직접음·초기 반사·후기 잔향·LFE 비율을 정합니다. 그 뒤 출력 EQ/FIR와 TR 다이내믹스가 적용됩니다."));
    trFeeds.onClick=[this]{owner.showSceneEndpoint(trOutput.getSelectedId()-1,trFeeds);};
    trOutput.setComponentID ("playback.trOutput"); trEdit.setComponentID ("playback.trEdit");
    trGain.setComponentID("playback.trDeviceGain");trGain.setRange(-60,12,.1);trGain.setTextValueSuffix(" dB");
    trGain.setTextBoxStyle(juce::Slider::TextBoxRight,false,92,28);ui::styleSliderTextBox(trGain);
    trGainLabel.setText(juce::String::fromUTF8("TR 장치 레벨"),juce::dontSendNotification);
    addAndMakeVisible(trGain);addAndMakeVisible(trGainLabel);
    trGain.onValueChange=[this]
    {
        const int out=trOutput.getSelectedId()-1;if(!owner.isHardwareOutputTr(out))return;
        auto previous=owner.routingState;owner.routingState.outputChannels[(size_t)out].dsp.trDeviceGainDb=trGain.getValue();
        if(!owner.syncEngineToState())owner.routingState=std::move(previous);
        else {owner.saveState();owner.sendChangeMessage();}
    };
    trOutput.onChange=[this]{refreshFromState();};
    trOutput.setTextWhenNothingSelected (juce::String::fromUTF8("미배정 선택 출력 · TR / SUB"));
    trEdit.onClick=[this]
    {
        const auto output=trOutput.getSelectedId()-1;if(owner.getHardwareOutputRole(output)!=OutputRole::tr&&owner.getHardwareOutputRole(output)!=OutputRole::lfe)return;
        juce::PopupMenu menu;menu.addItem(1,juce::String::fromUTF8("EQ / 기울기 / 컴프레서"));menu.addItem(2,juce::String::fromUTF8("출력 FIR 불러오기..."));menu.addItem(3,juce::String::fromUTF8("출력 FIR 지우기"));
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&trEdit),
            [safe=juce::Component::SafePointer<PlaybackSettingsComponent>(this),output](int choice)
            {
                if(!safe||(safe->owner.getHardwareOutputRole(output)!=OutputRole::tr&&safe->owner.getHardwareOutputRole(output)!=OutputRole::lfe))return;
                if(choice==1)safe->owner.openHardwareOutputEq(output);
                else if(choice==2)safe->owner.chooseHardwareOutputConvolution(output);
                else if(choice==3)safe->owner.clearHardwareOutputConvolution(output);
            });
    };
    note.setText (juce::String::fromUTF8("출력 역할, 장치 EQ, 보정 FIR는 실내 보정에서 설정합니다. 위에서 SUB/TR를 조절하고 미배정 출력은 출력 채널에서 연결하세요."),
                  juce::dontSendNotification);
    note.setFont (juce::FontOptions (15.0f));
    note.setJustificationType(juce::Justification::topLeft);
    for (auto* component : std::initializer_list<juce::Component*> { &title, &description, &trLabel, &trOutput, &trEdit, &trFeeds, &note })
        addAndMakeVisible (*component);
    refreshFromState();
}

PlaybackSettingsComponent::~PlaybackSettingsComponent()=default;
void PlaybackSettingsComponent::setCanonicalNavigation(bool value)
{canonicalNavigation=value;if(outputs)outputs->setCanonicalNavigation(value);refreshFromState();}
void PlaybackSettingsComponent::showOutputReview(){if(outputs)outputs->showReview();}
void PlaybackSettingsComponent::detachOutputs(){outputs.reset();buttons[2].setVisible(true);description.setText(juce::String::fromUTF8("설정 순서: 오디오 장치 > 출력 채널 > 청취 처리"),juce::dontSendNotification);refreshFromState();}
void PlaybackSettingsComponent::attachOutputs(PlaybackOutputController& controller)
{
    outputs=std::make_unique<PlaybackOutputControls>(controller);
    outputs->readInstalledReview=[this]{return owner.readPlayback?owner.readPlayback().detail:juce::String("Open Renderer to inspect the installed correction.");};
    outputs->readReviewIdentity=[this]{if(!owner.readPlayback)return juce::String();const auto p=owner.readPlayback();return juce::String((juce::int64)p.editRevision)+"/"+p.installedText+"/"+p.changeText;};
    outputs->onPreferredHeightChanged=[this]{resized();if(onPreferredHeightChanged)onPreferredHeightChanged();};
    outputs->onOutputAssignments=[this]{if(owner.onPlaybackSettingRequested)owner.onPlaybackSettingRequested(RoutingComponent::PlaybackSetting::outputAssignments);};
    outputs->onHeadphoneConnections=[this]{if(owner.onPlaybackSettingRequested)owner.onPlaybackSettingRequested(RoutingComponent::PlaybackSetting::headphoneConnections);};
    addAndMakeVisible(*outputs);refreshFromState();if(onPreferredHeightChanged)onPreferredHeightChanged();
}
int PlaybackSettingsComponent::getPreferredHeight() const noexcept
{
    if(canonicalNavigation)return 70+(outputs?outputs->getPreferredHeight():0);
    const int outputHeight=outputs?outputs->getPreferredHeight()+8:0;
    const int trHeight=outputs||trOutputs.empty()?0:trGain.isVisible()?82:42;
    return 36+28+30+outputHeight+listening.getPreferredHeight()+8+2*(38+8)+trHeight+10+48;
}
void PlaybackSettingsComponent::refreshFromState()
{
    const auto previousHeight=getPreferredHeight();
    // Rebuild the standalone presentation before applying attached-output and
    // canonical exceptions. A mode round trip must not retain old hidden flags.
    listening.setVisible(!canonicalNavigation);note.setVisible(!canonicalNavigation);
    description.setVisible(!canonicalNavigation);
    for(auto& button:buttons)button.setVisible(!canonicalNavigation);
    for(auto& label:shortcutGroups)label.setVisible(!canonicalNavigation);
    buttons[2].setEnabled(true);
    if(!canonicalNavigation&&!outputs)
        description.setText(juce::String::fromUTF8("설정 순서: 오디오 장치 > 출력 채널 > 청취 처리"),juce::dontSendNotification);
    listening.refresh();
    std::vector<int> next;
    for (int i = 0; i < owner.getHardwareOutputCount(); ++i) if (owner.isHardwareOutputTr (i)||owner.getHardwareOutputRole(i)==OutputRole::lfe) next.push_back (i);
    if (next != trOutputs)
    {
        const auto selected = trOutput.getSelectedId(); trOutputs = next; trOutput.clear (juce::dontSendNotification);
        for (auto output : trOutputs) trOutput.addItem ("Output " + juce::String (output + 1) + (owner.isHardwareOutputTr(output)?" (TR)":" (SUB)"), output + 1);
        trOutput.setSelectedId (std::find (next.begin(), next.end(), selected - 1) != next.end()
            ? selected : next.empty() ? 0 : next.front() + 1, juce::dontSendNotification);
    }
    for(auto output:trOutputs)trOutput.changeItemText(output+1,"Output "+juce::String(output+1)+(owner.isHardwareOutputTr(output)?" (TR)":" (SUB)"));
    trOutput.setEnabled (!next.empty()); trEdit.setEnabled (!next.empty());
    trFeeds.setEnabled(!next.empty());
    const int selected=trOutput.getSelectedId()-1;trGain.setEnabled(owner.isHardwareOutputTr(selected));
    if(owner.isHardwareOutputTr(selected))trGain.setValue(owner.routingState.outputChannels[(size_t)selected].dsp.trDeviceGainDb,juce::dontSendNotification);
    for(auto* c:std::initializer_list<juce::Component*>{&trLabel,&trOutput,&trEdit,&trFeeds})c->setVisible(!next.empty());
    trGain.setVisible(owner.isHardwareOutputTr(selected));trGainLabel.setVisible(trGain.isVisible());
    if(outputs)
    {
        outputs->refresh();
        for(auto* c:std::initializer_list<juce::Component*>{&trLabel,&trOutput,&trEdit,&trFeeds,&trGain,&trGainLabel})c->setVisible(false);
        const bool phones=owner.playbackOutputs&&owner.playbackOutputs->state().selected==PlaybackOutputType::headphones;
        buttons[2].setEnabled(phones);
        buttons[2].setVisible(false); // The active headphone action is beside the output selector.
        description.setText(juce::String::fromUTF8("출력과 SUB/TR, 청취 음량을 선택하세요. 재생 전 보정 상태를 확인하세요."),juce::dontSendNotification);
    }
    if(canonicalNavigation)
    {
        listening.setVisible(false);for(auto& button:buttons)button.setVisible(false);
        for(auto& label:shortcutGroups)label.setVisible(false);note.setVisible(false);
        description.setText(juce::String::fromUTF8("출력 포함 여부와 보정을 확인하세요. 음량과 출력 선택은 상단 청취 영역에서 조절합니다."),juce::dontSendNotification);
    }
    resized();
    if(previousHeight!=getPreferredHeight()&&onPreferredHeightChanged)onPreferredHeightChanged();
}
void PlaybackSettingsComponent::paint (juce::Graphics& g) { ui::paintCard (g, getLocalBounds(), 18.0f); }
void PlaybackSettingsComponent::resized()
{
    auto area = getLocalBounds().reduced (18);
    title.setBounds (area.removeFromTop (28));
    if(description.isVisible())description.setBounds (area.removeFromTop (30));
    if(outputs){outputs->setBounds(area.removeFromTop(outputs->getPreferredHeight()));area.removeFromTop(8);}
    if(canonicalNavigation)return;
    // Keep every editor entry above the conditional format/tracking rows.
    // The grouped actions retain their 100px span and 38px button targets.
    auto shortcuts=area.removeFromTop(100);const int width=(shortcuts.getWidth()-16)/3;
    const int groups[3][2]={{5,4},{0,1},{2,3}};
    for(auto& button:buttons)if(!button.isVisible())button.setBounds({});
    for(size_t group=0;group<shortcutGroups.size();++group)
    {
        auto column=shortcuts.removeFromLeft(width);shortcuts.removeFromLeft(8);
        shortcutGroups[group].setBounds(column.removeFromTop(20));
        for(int index:groups[group])if(buttons[(size_t)index].isVisible())
        {buttons[(size_t)index].setBounds(column.removeFromTop(38));column.removeFromTop(4);}
    }
    listening.setBounds(area.removeFromTop(listening.getPreferredHeight()));
    if(trOutput.isVisible())
    {
        auto tr = area.removeFromTop (34); trLabel.setBounds (tr.removeFromLeft (130));
        trEdit.setBounds (tr.removeFromRight (144)); tr.removeFromRight (8);
        trFeeds.setBounds(tr.removeFromRight(120));tr.removeFromRight(8);trOutput.setBounds(tr);
        if(trGain.isVisible())
        {area.removeFromTop(8);auto level=area.removeFromTop(32);trGainLabel.setBounds(level.removeFromLeft(130));trGain.setBounds(level);}
    }
    area.removeFromTop (10); note.setBounds (area);
}

RoutingPresetCardComponent::RoutingPresetCardComponent (RoutingComponent& ownerToUse)
    : owner (ownerToUse)
{
    for (auto* component : { (juce::Component*) &presetBox, (juce::Component*) &newPresetButton,
                             (juce::Component*) &savePresetButton, (juce::Component*) &renamePresetButton,
                             (juce::Component*) &deletePresetButton, (juce::Component*) &validationConsole })
        addAndMakeVisible (*component);

    ui::styleComboBox (presetBox);
    presetBox.setEditableText (true);
    for (auto* button : { &newPresetButton, &savePresetButton, &renamePresetButton, &deletePresetButton })
        ui::styleSecondaryButton (*button);

    ui::stylePrimaryButton (savePresetButton);
    ui::styleDangerButton (deletePresetButton);
    presetBox.onChange = [this] { owner.loadSelectedPreset(); };
    newPresetButton.onClick = [this] { owner.savePresetAsNew(); };
    savePresetButton.onClick = [this] { owner.savePresetOverwrite(); };
    renamePresetButton.onClick = [this] { owner.renameSelectedPreset(); };
    deletePresetButton.onClick = [this] { owner.deleteSelectedPreset(); };

    validationConsole.setMultiLine (true);
    validationConsole.setReadOnly (true);
    validationConsole.setCaretVisible (false);
    validationConsole.setScrollbarsShown (true);
    validationConsole.setPopupMenuEnabled (true);
    ui::applyThemeRecursively (*this);
    validationConsole.setColour (juce::TextEditor::backgroundColourId, ui::controlBackgroundColour());
    validationConsole.setColour (juce::TextEditor::outlineColourId, ui::borderColour());
    validationConsole.setColour (juce::TextEditor::focusedOutlineColourId, ui::focusColour());
    validationConsole.setColour (juce::TextEditor::highlightColourId, ui::selectionColour());
    validationConsole.setColour (juce::TextEditor::highlightedTextColourId, ui::textColour());
    validationConsole.setColour (juce::CaretComponent::caretColourId, juce::Colours::transparentBlack);
    ui::restyleEditorContent (validationConsole, juce::FontOptions ("Consolas", 16.0f, juce::Font::plain));
}

void RoutingPresetCardComponent::refreshFromState()
{
    const auto currentName = getSelectedPresetName().trim();
    presetBox.clear (juce::dontSendNotification);
    int itemId = 1;
    for (const auto& preset : owner.presets)
        presetBox.addItem (preset.name, itemId++);

    if (currentName.isNotEmpty())
        setSelectedPresetName (currentName);
    else if (presetBox.getNumItems() > 0)
        presetBox.setSelectedId (1, juce::dontSendNotification);
}

void RoutingPresetCardComponent::refreshValidationLog (const juce::String& text, bool hasWarnings)
{
    const auto consoleTextColour = ui::textColour();
    validationConsole.setColour (juce::TextEditor::outlineColourId,
        hasWarnings ? ui::warningColour() : ui::borderColour());
    validationConsole.setColour (juce::TextEditor::textColourId, consoleTextColour);
    validationConsole.setColour (juce::TextEditor::highlightedTextColourId, consoleTextColour);
    validationConsole.setText (text, juce::dontSendNotification);
    ui::restyleEditorContent (validationConsole, juce::FontOptions ("Consolas", 16.0f, juce::Font::plain));
}

juce::String RoutingPresetCardComponent::getSelectedPresetName() const
{
    return presetBox.getSelectedId() > 0 ? presetBox.getItemText (presetBox.getSelectedItemIndex())
                                         : presetBox.getText();
}

void RoutingPresetCardComponent::setSelectedPresetName (const juce::String& name)
{
    for (int index = 0; index < presetBox.getNumItems(); ++index)
    {
        if (presetBox.getItemText (index) == name)
        {
            presetBox.setSelectedId (presetBox.getItemId (index), juce::dontSendNotification);
            return;
        }
    }

    presetBox.setText (name, juce::dontSendNotification);
}

int RoutingPresetCardComponent::getPreferredHeight (int width) const
{
    const auto actionWidths = std::vector<int> { 100, 100, 100, 100 };
    if (width >= 880)
        return 32 + 10 + 46;

    return 32 + 8 + wrappedButtonRows (juce::jmax (1, width), actionWidths) * 32
           + juce::jmax (0, wrappedButtonRows (juce::jmax (1, width), actionWidths) - 1) * 6
           + 10 + 46;
}

void RoutingPresetCardComponent::resized()
{
    auto area = getLocalBounds();
    auto row = area.removeFromTop (32);
    if (getWidth() >= 880)
    {
        presetBox.setBounds (row.removeFromLeft (juce::jmax (260, row.getWidth() / 2)));
        row.removeFromLeft (8);
        newPresetButton.setBounds (row.removeFromLeft (100));
        row.removeFromLeft (8);
        savePresetButton.setBounds (row.removeFromLeft (100));
        row.removeFromLeft (8);
        renamePresetButton.setBounds (row.removeFromLeft (100));
        row.removeFromLeft (8);
        deletePresetButton.setBounds (row.removeFromLeft (100));
    }
    else
    {
        presetBox.setBounds (row);
        area.removeFromTop (8);
        std::array<juce::TextButton*, 4> buttons { &newPresetButton, &savePresetButton, &renamePresetButton, &deletePresetButton };
        layoutWrappedButtons (area, buttons, { 100, 100, 100, 100 });
        for(auto* button:buttons)button->setSize(button->getWidth(),32);
        const auto actionRows = wrappedButtonRows (juce::jmax (1, getWidth()), { 100, 100, 100, 100 });
        area.removeFromTop (actionRows * 32 + juce::jmax (0, actionRows - 1) * 6 + 10);
    }

    if (getWidth() >= 880)
        area.removeFromTop (10);
    validationConsole.setBounds (area);
}

InputSourceVolumeComponent::InputSourceVolumeComponent (RoutingComponent& component)
    : owner (component), outputMeter(component.audioEngine)
{
    setComponentID ("mix.inputSourceVolume");
    title.setText (juce::String::fromUTF8("입력 / 레벨 조정"), juce::dontSendNotification);
    title.setFont (juce::FontOptions (20.0f, juce::Font::bold));
    description.setText (juce::String::fromUTF8("공간·출력 처리 전 모든 입력 채널을 조절합니다. 우회 중에도 사용할 수 있습니다."), juce::dontSendNotification);
    description.setFont (juce::FontOptions (15.0f));
    for (auto* label : { &title, &description, &inputPeak, &outputHeading, &advice, &adviceNote })
    { label->setColour (juce::Label::textColourId, ui::textColour()); addAndMakeVisible (*label); }
    volume.setComponentID ("mix.inputSourceVolume.gain");
    volume.setRange (-60.0, 12.0, 0.1);
    volume.setTextValueSuffix (" dB");
    volume.setTextBoxStyle (juce::Slider::TextBoxRight, false, 96, 30);
    volume.setDoubleClickReturnValue (true, 0.0);
    volume.setColour (juce::Slider::thumbColourId, ui::accentColour());
    volume.setColour (juce::Slider::trackColourId, ui::accentColour());
    ui::styleSliderTextBox (volume);
    volume.setTooltip (juce::String::fromUTF8("배분 전 모든 입력 채널의 레벨을 함께 조절합니다. 개별 연결 게인은 바뀌지 않습니다. 두 번 클릭하면 0 dB입니다."));
    volume.onValueChange = [this] { owner.setInputPreampDb (volume.getValue()); };
    addAndMakeVisible (volume);
    toneButton.setComponentID ("playback.inputTone");
    toneButton.setTooltip (juce::String::fromUTF8("스피커와 헤드폰 재생에 공통으로 적용합니다. 측정 신호는 그대로 통과합니다."));
    ui::styleSecondaryButton (toneButton);
    toneButton.onClick = [this] { owner.openInputToneEditor(); };
    addAndMakeVisible (toneButton);
    addAndMakeVisible(detailsButton);detailsButton.setComponentID("playback.levelDetails");
    ui::styleSecondaryButton(detailsButton);
    detailsButton.onClick=[this]{detailsExpanded=!detailsExpanded;if(onPreferredHeightChanged)onPreferredHeightChanged();resized();};
    outputHeading.setText(juce::String::fromUTF8("최종 출력 · 모든 채널 · 보호 처리 전"),juce::dontSendNotification);
    outputHeading.setFont(juce::FontOptions(16.0f,juce::Font::bold));
    inputPeak.setText(juce::String::fromUTF8("입력 피크: --"),juce::dontSendNotification);
    advice.setComponentID("mix.inputSourceVolume.advice");
    advice.setText(juce::String::fromUTF8("오디오 재생 후 피크를 초기화하여 입력 여유를 측정하세요."),juce::dontSendNotification);
    adviceNote.setText(juce::String::fromUTF8("실측 최종 출력 피크 / 여유 1 dB. 레벨은 자동 변경되지 않습니다. 곡마다 피크를 초기화하세요."),juce::dontSendNotification);
    adviceNote.setTooltip(juce::String::fromUTF8("RMS 보상 게인을 포함한 보호 처리 전 최종 출력의 최댓값을 사용합니다. 내부 부동소수점 단계는 0 dBFS를 넘어도 곧바로 클리핑되지 않습니다. 단계별 최악값을 합산하지 않습니다. 측정과 전환 중 값은 제외합니다. 이후 음원이나 실제 피크는 관측값을 넘을 수 있으므로 적용 후 다시 측정하세요."));
    stagesHeading.setText(juce::String::fromUTF8("단계별 관측 최댓값 · 처리 경로 변경 시 초기화"),juce::dontSendNotification);
    stagesHeading.setFont(juce::FontOptions(15.f,juce::Font::bold));
    stagesHeading.setColour(juce::Label::textColourId,ui::textColour());
    addAndMakeVisible(stagesHeading);
    for(size_t i=0;i<stagePeaks.size();++i)
    {
        auto& label=stagePeaks[i];
        label.setComponentID("mix.inputSourceVolume.stage."+juce::String((int)i));
        label.setFont(juce::FontOptions(14.f));
        label.setColour(juce::Label::textColourId,ui::textColour());
        label.setText((i==0?juce::String(juce::String::fromUTF8("입력 레벨 / 음원 EQ")):juce::String(ChainHeadroomMonitor::name((int)i)))+": --",juce::dontSendNotification);
        label.setTooltip(i+1==stagePeaks.size()?juce::String::fromUTF8("RMS 보상 후, 기존 출력 보호 전의 최종 샘플 피크입니다.")
            :juce::String::fromUTF8("내부 부동소수점 단계입니다. 0 dBFS 초과만으로 클리핑을 뜻하지 않습니다. 비유한 샘플은 오류입니다."));
        addAndMakeVisible(label);
    }
    applyAdvice.setComponentID("mix.inputSourceVolume.applyAdvice");
    ui::styleSecondaryButton(applyAdvice);applyAdvice.setEnabled(false);
    applyAdvice.onClick=[this]{owner.setInputPreampDb(suggestedDb);measuring=false;applyAdvice.setEnabled(false);};
    addAndMakeVisible(applyAdvice);addAndMakeVisible(outputMeter);
    outputMeter.onReset=[this]
    {
        adviceResetMs=juce::Time::getMillisecondCounter();
        adviceInputDb=owner.routingState.inputPreampDb;measuring=true;
        adviceTone=owner.routingState.inputTone;
        applyAdvice.setEnabled(false);
    };
    outputMeter.onReadout=[this](auto peak,auto now){updatePeakAdvice(peak,now);};
}

void InputSourceVolumeComponent::updatePeakAdvice(RuntimePeakSnapshot peak,std::uint32_t now)
{
    const auto chain=owner.audioEngine.getChainHeadroom();peak=chain.finalPeak;
    for(size_t i=0;i<stagePeaks.size();++i)
    {
        const auto& stage=chain.stages[i];
        const auto level=stage.hasData?(stage.maximumDb<=-150?juce::String("-inf"):juce::String(stage.maximumDb,1)):juce::String("--");
        stagePeaks[i].setText((i==0?juce::String(juce::String::fromUTF8("입력 레벨 / 음원 EQ")):juce::String(ChainHeadroomMonitor::name((int)i)))+": "+level+" dBFS"
            +(stage.nonFiniteSamples?juce::String::fromUTF8(" | 유효하지 않음"):i+1==stagePeaks.size()&&stage.protectedSamples?juce::String::fromUTF8(" | 보호 동작 중"):""),juce::dontSendNotification);
    }
    float incoming=-160;bool incomingFresh=false;
    for(int c=0;c<maximumProcessorInputChannels;++c)
    {
        const auto input=owner.audioEngine.getRuntimeInputPeak(c);
        const auto age=static_cast<std::int32_t>(now-input.updatedMs);
        if(input.hasData&&age>=-20&&age<500){incomingFresh=true;incoming=std::max(incoming,input.peakDb);}
    }
    inputPeak.setText(juce::String::fromUTF8("입력 피크: ")+(incomingFresh?juce::String(incoming,1)+" dBFS":"--")
        +juce::String::fromUTF8(" (음원 음량 조절 전)"),juce::dontSendNotification);
    if(owner.routingState.inputPreampDb!=adviceInputDb || owner.routingState.inputTone!=adviceTone)measuring=false;
    const auto age=static_cast<std::int32_t>(now-peak.updatedMs);
    const bool ready=measuring&&peak.hasData&&age>=-20&&age<500
        &&static_cast<std::int32_t>(peak.updatedMs-adviceResetMs)>100
        &&peak.maximumDb>-150&&std::isfinite(peak.maximumDb)&&chain.peak.nonFiniteSamples==0;
    if(!ready)
    {
        suggestedDb=owner.routingState.inputPreampDb;
        applyAdvice.setEnabled(false);
        advice.setText(measuring?juce::String::fromUTF8("유효한 재생 피크 대기 중..."):juce::String::fromUTF8("출력 피크를 초기화하여 입력 여유를 측정하세요."),juce::dontSendNotification);
        return;
    }
    suggestedDb=inputVolumeForObservedPeak(adviceInputDb,peak.maximumDb);
    const bool needsCut=suggestedDb<adviceInputDb-0.01;
    applyAdvice.setEnabled(needsCut&&volume.isEnabled());
    advice.setText((needsCut?juce::String::fromUTF8("권장 입력: ")+juce::String(suggestedDb,1)+" dB | ":juce::String(juce::String::fromUTF8("감쇠 필요 없음 | ")))
        +juce::String::fromUTF8("최종 관측 최댓값: ")+juce::String(peak.maximumDb,1)+" dBFS",juce::dontSendNotification);
}

void InputSourceVolumeComponent::refreshFromState()
{
    volume.setRange(-60.0,12.0,.1);
    volume.setValue (owner.routingState.inputPreampDb, juce::dontSendNotification);
    volume.setEnabled (!owner.pendingSavedRouting || owner.audioEngine.isRoutingRestoreReady());
    toneButton.setEnabled (volume.isEnabled());
    toneButton.setButtonText (owner.routingState.inputTone.enabled ? juce::String::fromUTF8("음원 EQ: 켜짐...") : juce::String::fromUTF8("음원 EQ: 꺼짐..."));
}

void InputSourceVolumeComponent::paint (juce::Graphics& g) { ui::paintCard (g, getLocalBounds()); }
void InputSourceVolumeComponent::resized()
{
    auto area = getLocalBounds().reduced (14, 8);
    auto titleRow = area.removeFromTop (25);
    toneButton.setBounds (titleRow.removeFromRight (165));
    titleRow.removeFromRight (8);
    title.setBounds (titleRow);
    volume.setBounds (area.removeFromTop (32));
    const bool detailed=!compactMode||detailsExpanded;
    for(auto* c:std::initializer_list<juce::Component*>{&description,&outputHeading,&outputMeter,&advice,&adviceNote,&applyAdvice,&stagesHeading})c->setVisible(detailed);
    for(auto& peak:stagePeaks)peak.setVisible(detailed);
    detailsButton.setVisible(compactMode);
    detailsButton.setButtonText(detailsExpanded?juce::String::fromUTF8("입력 상세 접기"):juce::String::fromUTF8("입력 상세..."));
    if(compactMode)
    {
        auto row=area.removeFromBottom(28);detailsButton.setBounds(row.removeFromRight(175));
        if(!detailed){inputPeak.setBounds(row);return;}
    }
    description.setBounds (area.removeFromTop (22));
    inputPeak.setBounds(area.removeFromTop(22));
    outputHeading.setBounds(area.removeFromTop(24));
    outputMeter.setBounds(area.removeFromTop(54));
    auto row=area.removeFromTop(30);
    applyAdvice.setBounds(row.removeFromRight(145));row.removeFromRight(8);
    advice.setBounds(row);
    adviceNote.setBounds(area.removeFromTop(34));
    stagesHeading.setBounds(area.removeFromTop(24));
    for(size_t rowIndex=0;rowIndex<5;++rowIndex)
    {
        auto line=area.removeFromTop(24);
        stagePeaks[rowIndex].setBounds(line.removeFromLeft(line.getWidth()/2));
        stagePeaks[rowIndex+5].setBounds(line);
    }
}

} // namespace xtc
