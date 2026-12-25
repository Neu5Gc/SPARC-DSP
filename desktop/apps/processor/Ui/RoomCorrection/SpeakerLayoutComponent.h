#pragma once

#include "JuceIncludes.h"
#include "Audio/Engine/AudioEngine.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "UiTheme.h"
#include "RoomCorrectionContext.h"
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace xtc
{
namespace ui { struct WorkbenchTestAccess; }
/** Draft speaker assignments. Only the explicit Apply action changes routing. */
class SpeakerLayoutComponent final : public juce::Component,
                                     private juce::ChangeListener,
                                     private juce::AsyncUpdater
{
public:
    SpeakerLayoutComponent (RoutingComponent& routingToUse, AudioEngine& engineToUse)
        : routing (routingToUse), audioEngine (engineToUse)
    {
        const auto assignmentHelp=juce::String::fromUTF8("장치 출력을 배정한 뒤 한 번 적용하세요. SUB·TR은 장치 출력 순서로 지정한 개수만 현재 선택한 스피커 또는 헤드폰에서 사용합니다. 다른 대상의 개수와 보정은 유지합니다. 0개는 사용하지 않습니다.");
        setDescription(assignmentHelp);
        for (auto* label : { &speakerCountLabel, &subCountLabel, &trCountLabel, &requiredLabel, &statusLabel })
        {
            addAndMakeVisible (*label);
            label->setColour (juce::Label::textColourId, ui::textColour());
            label->setJustificationType (juce::Justification::centredLeft);
        }
        speakerCountLabel.setText (juce::String::fromUTF8("스피커"), juce::dontSendNotification);
        subCountLabel.setText (juce::String::fromUTF8("SUB 개수"), juce::dontSendNotification);
        trCountLabel.setText ("TR", juce::dontSendNotification);
        requiredLabel.setFont (juce::FontOptions (18.0f));
        statusLabel.setFont (juce::FontOptions (18.0f));
        statusLabel.setMinimumHorizontalScale (1.0f);
        statusLabel.setComponentID("speakerLayoutStatus");
        addAndMakeVisible (speakerCountBox); addAndMakeVisible (subCountBox); addAndMakeVisible (trCountBox);
        speakerCountBox.setComponentID ("speakerLayoutCount");
        subCountBox.setComponentID ("speakerLayoutSubCount");
        trCountBox.setComponentID ("speakerLayoutTrCount");
        for(auto* box:{&speakerCountBox,&subCountBox,&trCountBox}){box->setTooltip(assignmentHelp);box->setDescription(assignmentHelp);}
        speakerCountBox.addItem("0", 100);
        speakerCountBox.addItem(juce::String::fromUTF8("자유 배치"),101);
        for (int count = 1; count <= 9; ++count)
            speakerCountBox.addItem (juce::String (count), count);
        speakerCountBox.onChange = [this] { countsChanged(); };
        subCountBox.onChange = [this] { countsChanged(); };
        trCountBox.onChange = [this] { countsChanged(); };
        addAndMakeVisible (applyButton); addChildComponent (reloadButton);
        applyButton.setComponentID ("speakerLayoutApply");
        reloadButton.onClick = [this] { refreshFromRouting (true); };
        reloadButton.setComponentID ("speakerLayoutReload");
        ui::stylePrimaryButton (applyButton); ui::styleSecondaryButton (reloadButton);
        applyButton.onClick = [this] { applyLayout(); };
        addAndMakeVisible(importGeometry);ui::styleSecondaryButton(importGeometry);
        importGeometry.setComponentID("speakerLayoutImportMeasuredGeometry");
        importGeometry.setTooltip(juce::String::fromUTF8("무지향 ORIR 또는 양 귀 BRIR의 WAV와 옆의 layout-response.json에서 실제 각도만 읽습니다. 원래 스피커 역할로 배정을 찾으며 출력 연결·필터·게인과 SUB·TR·헤드폰은 유지합니다."));
        importGeometry.onClick=[this]{chooseMeasuredGeometry();};
        addAndMakeVisible(editLayout3d);ui::styleSecondaryButton(editLayout3d);
        editLayout3d.setComponentID("speakerLayoutEdit3d");
        editLayout3d.setTooltip(juce::String::fromUTF8("배정된 스피커 전체를 한 3D 배치에서 보고 선택·이동합니다. 측정에서 가져온 실제 좌표와 표준 좌표를 읽으며, 전체 배치 적용 전까지 재생 좌표는 유지합니다."));
        editLayout3d.onClick=[this]
        {
            if(dirty||externalChange){updateStatus();return;}
            routing.showSceneEndpoint(-1,editLayout3d);
        };
        addAndMakeVisible(audioDevices);audioDevices.setComponentID("outputAssignments.audioDevices");
        ui::styleSecondaryButton(audioDevices);
        audioDevices.onClick=[this]{if(!ui::usesCanonicalNavigation(*this)&&onAudioDevicesRequested)onAudioDevicesRequested();};
        routing.addChangeListener (this);
        audioEngine.addChangeListener (this);
        refreshFromRouting (true);
        ui::applyThemeRecursively (*this);
    }

    ~SpeakerLayoutComponent() override
    {
        cancelPendingUpdate();
        routing.removeChangeListener (this);
        audioEngine.removeChangeListener (this);
        if(listenedController)listenedController->removeChangeListener(this);
    }

    void activatePage() { triggerAsyncUpdate(); }
    void visibilityChanged() override { if (isShowing()) activatePage(); }
    void parentHierarchyChanged() override { resized(); }
    void setPreferredContentSizeChangedCallback (std::function<void()> callback)
    { onPreferredHeightChanged = std::move (callback); }
    std::function<void()> onPreferredHeightChanged;
    std::function<void()> onAudioDevicesRequested;

    int getPreferredContentHeight (int width) const
    {
        const auto columns = assignmentColumns (width);
        const auto rowCount = juce::jmax (1, ((int) rows.size() + columns - 1) / columns);
        return assignmentTop (width) + 58 + rowCount * 52 + 154 + statusHeight(width);
    }

    static std::vector<juce::String> positionsForSpeakerCount (int count)
    {
        switch (count)
        {
            case 1: return { "FC" };
            case 2: return { "FL", "FR" };
            case 3: return { "FL", "FR", "FC" };
            case 4: return { "FL", "FR", "SL", "SR" };
            case 5: return { "FL", "FR", "FC", "SL", "SR" };
            case 6: return { "FL", "FR", "SL", "SR", "BL", "BR" };
            case 7: return { "FL", "FR", "FC", "SL", "SR", "BL", "BR" };
            case 8: return { "FL", "FR", "SL", "SR", "BL", "BR", "FWL", "FWR" };
            case 9: return { "FL", "FR", "FC", "SL", "SR", "BL", "BR", "FWL", "FWR" };
            default: return {};
        }
    }

    const std::vector<juce::String>& getDraftLayout() const noexcept { return draft; }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (ui::bodyColour());
        g.setColour (ui::textColour());
        g.setFont (juce::FontOptions (30.0f, juce::Font::bold));
        xtc::ui::drawText (g, juce::String::fromUTF8("출력 채널 지정"), 28, 18, getWidth() - 56, 42, juce::Justification::left, false);
        ui::paintCard (g, configurationBounds, 15.0f);
        ui::paintCard (g, assignmentBounds, 15.0f);
        g.setColour (ui::textColour());
        g.setFont (juce::FontOptions (20.0f, juce::Font::bold));
        xtc::ui::drawText (g, juce::String::fromUTF8("장치 출력 배정"), assignmentBounds.reduced (16).removeFromTop (26),
                    juce::Justification::left, false);
        if (rows.empty())
        {
            g.setFont (juce::FontOptions (18.0f));
            xtc::ui::drawFittedText (g, juce::String::fromUTF8("스피커를 배정하려면 장치·환경에서 출력을 켜세요."),
                             assignmentBounds.reduced (18).withTrimmedTop (38),
                             juce::Justification::centredLeft, 2);
        }
    }

    void resized() override
    {
        audioDevices.setVisible(!ui::usesCanonicalNavigation(*this));
        const auto width = getWidth();
        configurationBounds = { 24, 74, juce::jmax (0, width - 48), configurationHeight (width) };
        auto controls = configurationBounds.reduced (16);
        auto first = controls.removeFromTop (32);
        if (width >= 760)
        {
            speakerCountLabel.setBounds (first.removeFromLeft (64));
            speakerCountBox.setBounds (first.removeFromLeft (130));
            first.removeFromLeft (12);
            subCountLabel.setBounds (first.removeFromLeft (80));
            subCountBox.setBounds (first.removeFromLeft (72));
            first.removeFromLeft (12);
            trCountLabel.setBounds (first.removeFromLeft (36));
            trCountBox.setBounds (first.removeFromLeft (72));
        }
        else
        {
            speakerCountLabel.setBounds (first.removeFromLeft (100));
            speakerCountBox.setBounds (first);
            controls.removeFromTop (8);
            auto second = controls.removeFromTop (32);
            subCountLabel.setBounds (second.removeFromLeft (100));
            subCountBox.setBounds (second);
            controls.removeFromTop (8);
            auto third = controls.removeFromTop (32);
            trCountLabel.setBounds (third.removeFromLeft (100));
            trCountBox.setBounds (third);
        }
        controls.removeFromTop (12);
        requiredLabel.setBounds (controls);
        const auto columns = assignmentColumns (width);
        const auto rowCount = juce::jmax (1, ((int) rows.size() + columns - 1) / columns);
        assignmentBounds = { 24, assignmentTop (width), juce::jmax (0, width - 48), 58 + rowCount * 52 };
        const auto cellWidth = juce::jmax (0, (assignmentBounds.getWidth() - 32 - (columns - 1) * 18) / columns);
        for (size_t index = 0; index < rows.size(); ++index)
        {
            auto area = juce::Rectangle<int> (assignmentBounds.getX() + 16 + ((int) index % columns) * (cellWidth + 18),
                assignmentBounds.getY() + 48 + ((int) index / columns) * 52, cellWidth, 34);
            rows[index]->label.setBounds (area.removeFromLeft (110));
            rows[index]->geometry.setBounds(area.removeFromRight(88));
            rows[index]->assignment.setBounds (area);
        }
        auto footer = juce::Rectangle<int> (24, assignmentBounds.getBottom() + 14, juce::jmax (0, width - 48), 34);
        applyButton.setBounds (footer.removeFromLeft (132));
        footer.removeFromLeft (10);
        reloadButton.setBounds (reloadButton.isVisible() ? footer.removeFromLeft (155) : juce::Rectangle<int>{});
        if(audioDevices.isVisible())audioDevices.setBounds(footer.removeFromRight(170));else audioDevices.setBounds({});
        importGeometry.setBounds(24,assignmentBounds.getBottom()+54,juce::jmax(0,width-48),36);
        editLayout3d.setBounds(24,assignmentBounds.getBottom()+96,juce::jmax(0,width-48),36);
        statusLabel.setBounds (24, assignmentBounds.getBottom() + 142, juce::jmax (0, width - 48), statusHeight(width));
    }

private:
    friend struct RcStartupRoleTestAccess;
    friend struct ui::WorkbenchTestAccess;
    struct OutputRow
    {
        juce::Label label;
        juce::ComboBox assignment;
        juce::TextButton geometry{juce::String::fromUTF8("위치...")};
        std::vector<juce::String> values;
    };

    static int configurationHeight (int width) noexcept { return width < 760 ? 192 : 112; }
    static int assignmentTop (int width) noexcept { return 74 + configurationHeight (width) + 18; }
    static int assignmentColumns (int width) noexcept { return juce::jlimit (1, 3, (width - 62) / 390); }
    int statusHeight(int width) const
    {
        if(width<=64)return 50;
        const auto height=ui::calculateTextHeight(statusLabel.getText(),(float)(width-64),statusLabel.getFont());
        return std::max(32,(int)std::ceil(height)+12);
    }
    static juce::String normalisePosition (juce::String value)
    { value = value.trim().toUpperCase(); return value.isEmpty() ? juce::String ("None") : value == "NONE" ? juce::String ("None") : value == "CUSTOM" ? juce::String("Custom") : value; }
    static juce::String positionLabel (const juce::String& value)
    {
        if (value == "FL") return juce::String::fromUTF8("FL (전방 왼쪽)");
        if (value == "FR") return juce::String::fromUTF8("FR (전방 오른쪽)");
        if (value == "FC") return juce::String::fromUTF8("FC (전방 중앙)");
        if (value == "SL") return juce::String::fromUTF8("SL (측면 왼쪽)");
        if (value == "SR") return juce::String::fromUTF8("SR (측면 오른쪽)");
        if (value == "BL") return juce::String::fromUTF8("BL (후방 왼쪽)");
        if (value == "BR") return juce::String::fromUTF8("BR (후방 오른쪽)");
        if (value == "FWL") return juce::String::fromUTF8("FWL (전방 와이드 왼쪽)");
        if (value == "FWR") return juce::String::fromUTF8("FWR (전방 와이드 오른쪽)");
        if (value == "HPL") return juce::String::fromUTF8("헤드폰 왼쪽");
        if (value == "HPR") return juce::String::fromUTF8("헤드폰 오른쪽");
        if (value == "TR") return juce::String::fromUTF8("TR (진동 출력)");
        if (value == "None") return juce::String::fromUTF8("미사용");
        if (value == "Custom") return juce::String::fromUTF8("사용자 지정 (컨볼루션 행렬)");
        if (value.startsWith ("SUB")) return value + juce::String::fromUTF8(" (서브우퍼)");
        return value;
    }

    std::vector<juce::String> currentLayout() const
    {
        auto result = routing.getSpeakerLayout();
        if(!routing.playbackOutputs)result.resize ((size_t) juce::jmax (0, routing.getHardwareOutputCount()));
        for (auto& value : result) value = normalisePosition (value);
        return result;
    }

    std::vector<OutputRole> currentRoles() const
    {
        std::vector<OutputRole> roles;
        if(routing.playbackOutputs)return routing.playbackOutputs->layoutRoles();
        for (int output = 0; output < routing.getHardwareOutputCount(); ++output)
            roles.push_back (routing.getLayoutOutputRole (output));
        return roles;
    }

    static OutputRole assignmentRole(const juce::String& position)
    {
        return position=="None"?OutputRole::none:position=="Custom"?OutputRole::custom:
            position=="HPL"||position=="HPR"?OutputRole::headphone:position=="TR"?OutputRole::tr:
            position.startsWith("SUB")?OutputRole::lfe:OutputRole::speaker;
    }
    static juce::String roleLabel(OutputRole role)
    {
        switch(role)
        {
            case OutputRole::speaker:return juce::String::fromUTF8("스피커");
            case OutputRole::lfe:return juce::String::fromUTF8("SUB");
            case OutputRole::tr:return "TR";
            case OutputRole::headphone:return juce::String::fromUTF8("헤드폰");
            case OutputRole::custom:return juce::String::fromUTF8("사용자 지정");
            default:return juce::String::fromUTF8("미사용");
        }
    }
    bool roleRepairPending() const
    {
        // Legacy headphone role overrides cannot be reconstructed from their
        // retained speaker-position strings. The shared document owns this
        // repair only when its separate playback-bank binding owner is present.
        if(!routing.playbackOutputs)return false;
        for(size_t i=0;i<draft.size()&&i<baselineRoles.size();++i)
            if(baselineRoles[i]!=OutputRole::headphone&&assignmentRole(draft[i])!=baselineRoles[i])return true;
        return false;
    }
    juce::String roleMismatchWarning() const
    {
        const auto positions = currentLayout();
        const auto roles = currentRoles();
        juce::StringArray mismatches,unassignedSpeakers;
        for (size_t index = 0; index < positions.size() && index < roles.size(); ++index)
        {
            // Headphone routing is an explicit override and may retain FL/FR
            // identities or have no speaker position. Never infer a new role.
            if (roles[index] == OutputRole::headphone) continue;
            const auto& position = positions[index];
            const auto expected = assignmentRole(position);
            if(position=="None"&&roles[index]==OutputRole::speaker)
            {unassignedSpeakers.add(juce::String((int)index+1));continue;}
            if (roles[index] != expected)
                mismatches.add (juce::String::fromUTF8("출력 ")+juce::String((int)index+1)+" · "+positionLabel(position)
                    +juce::String::fromUTF8(": 저장된 역할 ")+roleLabel(roles[index])+juce::String::fromUTF8(" → 배정할 역할 ")+roleLabel(expected));
        }
        if(!unassignedSpeakers.isEmpty())mismatches.insert(0,juce::String::fromUTF8("위치 미지정 스피커: 출력 ")+unassignedSpeakers.joinIntoString(", ")
            +juce::String::fromUTF8(". 사용할 출력에 FL·FR 등 위치를 배정하고, 나머지는 미사용으로 지정하세요"));
        return mismatches.isEmpty() ? juce::String()
            : juce::String::fromUTF8("역할·위치 불일치: ")+mismatches.joinIntoString(". ")+juce::String::fromUTF8(". 아래 초안을 확인한 뒤 배치 적용을 누르세요.");
    }

    std::vector<juce::String> requiredPositions() const
    {
        auto result = positionsForSpeakerCount (speakerCountBox.getSelectedId());
        for (int sub = 1; sub <= subCountBox.getSelectedId() - 1; ++sub)
            result.push_back ("SUB" + juce::String (sub));
        return result;
    }

    juce::String validationError() const
    {
        if (draft.empty()) return juce::String::fromUTF8("사용 가능한 장치 출력이 없습니다. 장치·환경에서 출력을 켜세요.");
        if (externalChange) return conflictDetail+juce::String::fromUTF8(" 초안을 버리려면 초안 취소·다시 읽기를 누르세요.");
        if (routing.playbackOutputs && routing.playbackOutputs->editsLocked()) return juce::String::fromUTF8("진행 중인 작업이 출력을 잠갔습니다. 완료 후 적용하세요.");
        if(routing.playbackOutputs)
        {
            const auto& outputs=*routing.playbackOutputs;
            if(const auto missing=outputs.missingPortText(draft,subCountBox.getSelectedId()-1,trCountBox.getSelectedId()-1,-1,-1);missing.isNotEmpty())
                return missing+juce::String::fromUTF8(" 없는 출력의 행은 미사용으로 바꾸세요.");
        }
        if (subCountBox.getSelectedId() <= 0 || trCountBox.getSelectedId() <= 0) return juce::String::fromUTF8("SUB·TR 개수를 선택하세요.");
        if(routing.playbackOutputs&&routing.playbackOutputs->state().selected==PlaybackOutputType::speakers
            &&std::none_of(draft.begin(),draft.end(),[](const auto& p){return assignmentRole(p)==OutputRole::speaker;}))
        {
            juce::StringArray unused;for(size_t i=0;i<draft.size();++i)if(draft[i]=="None")unused.add(juce::String((int)i+1));
            return (unused.isEmpty()?juce::String{}:juce::String::fromUTF8("미배정 출력: ")+unused.joinIntoString(", ")+". ")
                +juce::String::fromUTF8("사용할 스피커 개수를 고르고 실제 연결된 출력에 FL·FR 등 위치를 지정하세요. 사용하지 않는 출력은 미사용으로 둡니다.");
        }
        const auto subs=std::count_if(draft.begin(),draft.end(),[](const auto& name){return name.startsWith("SUB");});
        const auto tactile=std::count(draft.begin(),draft.end(),"TR");
        if(subs<subCountBox.getSelectedId()-1 || tactile<trCountBox.getSelectedId()-1
            ||(!routing.playbackOutputs&&(subs!=subCountBox.getSelectedId()-1||tactile!=trCountBox.getSelectedId()-1)))
            return juce::String::fromUTF8("선택한 SUB·TR 개수와 배정된 출력 수를 맞추세요. SUB ")+juce::String((int)subs)+" / "+juce::String(subCountBox.getSelectedId()-1)+", TR "+juce::String((int)tactile)+" / "+juce::String(trCountBox.getSelectedId()-1);
        const auto left=std::count(draft.begin(),draft.end(),"HPL"),right=std::count(draft.begin(),draft.end(),"HPR");
        if(left!=right||left>1)return juce::String::fromUTF8("헤드폰 좌·우 한 쌍을 배정하거나 모두 해제하세요.");
        if(speakerCountBox.getSelectedId()==101)
        {
            juce::StringArray used;
            for(const auto& name:draft)if(name!="None"&&name!="Custom"&&name!="TR"){if(used.contains(name))return juce::String::fromUTF8("스피커 식별자는 서로 달라야 합니다.");used.add(name);}
            return used.contains("HPL")!=used.contains("HPR")?juce::String::fromUTF8("헤드폰 양쪽 채널을 모두 배정하세요."):juce::String();
        }
        if ((speakerCountBox.getSelectedId()!=100&&positionsForSpeakerCount (speakerCountBox.getSelectedId()).empty()) || subCountBox.getSelectedId() <= 0)
            return juce::String::fromUTF8("스피커·서브우퍼 수를 선택하세요.");
        const auto required = requiredPositions();
        const auto needed=required.size()+(size_t)(trCountBox.getSelectedId()-1)+(size_t)(left+right);
        if (needed > draft.size())
            return juce::String::fromUTF8("이 배치에 필요한 출력 수: ") + juce::String ((int) needed) + juce::String::fromUTF8("개 / 사용 가능: ")
                + juce::String ((int) draft.size()) + juce::String::fromUTF8("개. 개수를 줄이거나 출력을 더 켜세요.");
        juce::StringArray missing;
        for (const auto& position : required)
        {
            const auto count = std::count (draft.begin(), draft.end(), position);
            if (count > 1) return position + juce::String::fromUTF8("이 중복 배정되었습니다. 각 스피커·서브우퍼에 서로 다른 위치를 선택하세요.");
            if (count == 0) missing.add (position);
        }
        for (const auto& position : draft)
            if (position != "None" && position != "Custom" && position != "TR" && position!="HPL" && position!="HPR"
                &&!(routing.playbackOutputs&&position.startsWith("SUB"))
                && std::find (required.begin(), required.end(), position) == required.end())
                return position + juce::String::fromUTF8("은 선택한 배치에 없습니다. 출력을 다시 배정하거나 개수를 바꾸세요.");
        return missing.isEmpty() ? juce::String() : juce::String::fromUTF8("남은 위치를 배정하세요: ") + missing.joinIntoString (", ") + ".";
    }

    // The ears belong to the page of the headphones. They never block this layout,
    // but playback waits for them.
    juce::String earNote() const
    {
        if(!routing.playbackOutputs||routing.playbackOutputs->state().selected!=PlaybackOutputType::headphones)return {};
        const auto& outputs=*routing.playbackOutputs;const int connected=outputs.outputOrder().connected;
        const std::array<int,2> ears{outputs.headphoneOutput(false),outputs.headphoneOutput(true)};
        const auto after=dirty?juce::String::fromUTF8("배치를 적용한 뒤 "):juce::String();
        int sub=0,tactile=0;bool overlap=false;
        for(int i=0;i<(int)draft.size();++i)
        {
            const bool isSub=draft[(size_t)i].startsWith("SUB"),isTr=draft[(size_t)i]=="TR";
            const bool used=isSub?++sub<subCountBox.getSelectedId():isTr&&++tactile<trCountBox.getSelectedId();
            overlap=overlap||(used&&(i==ears[0]||i==ears[1]));
        }
        if(connected==0)return juce::String::fromUTF8("사용 가능한 물리 출력이 없습니다. 장치·환경 설정에서 출력 장치를 연결하세요.");
        if(ears[0]<0||ears[1]<0)
            return juce::String::fromUTF8("헤드폰 L/R 출력이 지정되지 않았습니다. ")+after+juce::String::fromUTF8("헤드폰 물리 출력에서 골라야 재생합니다.");
        if(ears[0]>=connected||ears[1]>=connected)
            return juce::String::fromUTF8("헤드폰 L/R 출력이 현재 장치에 없습니다. ")+after+juce::String::fromUTF8("헤드폰 물리 출력에서 다시 골라야 재생합니다.");
        return overlap?juce::String::fromUTF8("헤드폰 L/R과 SUB·TR 출력이 겹칩니다. ")+after+juce::String::fromUTF8("헤드폰 물리 출력을 바꿔야 재생합니다."):juce::String();
    }

    void updateStatus()
    {
        dirty=draft!=baseline||speakerCountBox.getSelectedId()!=baselineSpeakerCount
            ||subCountBox.getSelectedId()!=baselineSubCount||trCountBox.getSelectedId()!=baselineTrCount||roleRepairPending();
        juce::StringArray required;
        for (const auto& value : requiredPositions()) required.add (value);
        if (speakerCountBox.getSelectedId() == 101)
            required.insert (0, juce::String::fromUTF8 ("스피커 개별 지정"));
        if (required.isEmpty())
            required.add (juce::String::fromUTF8 ("스피커·SUB 없음"));
        const auto tactileCount = juce::jmax (0, trCountBox.getSelectedId() - 1);
        requiredLabel.setText (juce::String::fromUTF8 ("목표 배치 · ") + required.joinIntoString ("  ")
            + " · TR " + juce::String (tactileCount) + juce::String::fromUTF8 ("개"), juce::dontSendNotification);
        if (reloadButton.isVisible() != (dirty || externalChange))
        {
            reloadButton.setVisible (dirty || externalChange);
            resized();
        }
        const auto error = validationError();
        // An unchanged layout is applied to confirm a newly connected device.
        applyButton.setEnabled ((dirty||confirmsConnection())&&error.isEmpty());
        importGeometry.setEnabled(!geometryImporting&&!geometryChooser&&!dirty&&!externalChange&&routing.playbackOutputs&&!routing.playbackOutputs->busy()&&!routing.playbackOutputs->editsLocked());
        editLayout3d.setEnabled(!geometryImporting&&!geometryChooser&&!dirty&&!externalChange
            &&(!routing.playbackOutputs||(!routing.playbackOutputs->busy()&&!routing.playbackOutputs->editsLocked()))
            &&std::any_of(baselineRoles.begin(),baselineRoles.end(),[](auto role){return role==OutputRole::speaker||role==OutputRole::lfe||role==OutputRole::tr;}));
        const auto mismatch = roleMismatchWarning();
        const auto feedError = !dirty && routing.playbackOutputs
            && routing.playbackOutputs->state().selected==PlaybackOutputType::speakers
            ? measurements::resolveRoomCorrectionFeeds(audioEngine.getRoutingState(),room_ui::playbackFeeds(audioEngine)).error
            : juce::String();
        const auto ears = error.isEmpty() ? earNote() : juce::String();
        const auto normalStatus = error.isNotEmpty() ? error
            : ears.isNotEmpty() ? ears
            : feedError.isNotEmpty() ? juce::String::fromUTF8("현재 배치. 룸 보정 전 확인: ") + feedError
            : !dirty && confirmsConnection() ? juce::String::fromUTF8("연결된 장치가 바뀌어 재생을 보류했습니다. 출력 배치가 맞으면 ‘배치 적용’을 눌러 확인하세요.")
            : dirty ? juce::String (juce::String::fromUTF8("재생 중에는 기존 출력이 유지됩니다. 채널을 모두 지정한 뒤 ‘배치 적용’을 누르세요."))
                    : juce::String (juce::String::fromUTF8("현재 배치. 음향 실내 측정에는 실제 FL 기준이 필요합니다."));
        const auto oldStatusHeight=statusLabel.getHeight();
        const auto draftStatus=juce::String::fromUTF8("초안: ")+normalStatus;
        const auto liveStatus=mismatch.isNotEmpty()?juce::String::fromUTF8("저장된 배정: ")+mismatch:juce::String{};
        const auto details=draftStatus+(liveStatus.isNotEmpty()?"\n"+liveStatus:juce::String{});
        const auto inlineStatus=error.isNotEmpty()||liveStatus.isNotEmpty()?details
            :geometryImporting?juce::String::fromUTF8("측정 위치를 확인하는 중입니다. 출력 배정은 유지하세요."):geometryMessage.isNotEmpty()?geometryMessage:normalStatus;
        statusLabel.setText(inlineStatus,juce::dontSendNotification);
        statusLabel.setTooltip(details);statusLabel.setDescription(details);
        statusLabel.setColour (juce::Label::textColourId,
            error.isNotEmpty() || ears.isNotEmpty() || mismatch.isNotEmpty() ? juce::Colour (0xff9a542b) : ui::textColour().withAlpha (0.8f));
        if(getWidth()>64&&oldStatusHeight!=statusHeight(getWidth()))
        {
            resized();
            if(onPreferredHeightChanged)onPreferredHeightChanged();
        }
    }

    void rebuildRows()
    {
        managedChoices=routing.playbackOutputs!=nullptr;
        rows.clear();
        const auto required = requiredPositions();
        for (size_t index = 0; index < draft.size(); ++index)
        {
            auto row = std::make_unique<OutputRow>();
            row->label.setText (juce::String::fromUTF8("출력 ") + juce::String ((int) index + 1), juce::dontSendNotification);
            row->label.setColour (juce::Label::textColourId, ui::textColour());
            row->assignment.setComponentID ("speakerLayoutOutput" + juce::String ((int) index + 1));
            row->values = { "None", "TR", "Custom" };
            if(!routing.playbackOutputs){row->values.push_back("HPL");row->values.push_back("HPR");}
            if(speakerCountBox.getSelectedId()==101)
            {
                for(const auto& d:spatial::channelCatalogue().channels)if(!d.isLfe)row->values.push_back(d.id);
                for(int n=1;n<=(int)draft.size();++n){row->values.push_back("SPK"+juce::String(n));row->values.push_back("SUB"+juce::String(n));}
            }
            else row->values.insert (row->values.end(), required.begin(), required.end());
            if (std::find (row->values.begin(), row->values.end(), draft[index]) == row->values.end())
                row->values.push_back (draft[index]);
            for (size_t item = 0; item < row->values.size(); ++item)
                row->assignment.addItem (positionLabel (row->values[item]), (int) item + 1);
            const auto selected = std::find (row->values.begin(), row->values.end(), draft[index]);
            row->assignment.setSelectedId ((int) std::distance (row->values.begin(), selected) + 1, juce::dontSendNotification);
            if(routing.playbackOutputs&&(draft[index].startsWith("SUB")||draft[index]=="TR"))
            {
                int ordinal=0;const bool sub=draft[index].startsWith("SUB");
                for(size_t i=0;i<=index;++i)ordinal+=sub?draft[i].startsWith("SUB"):draft[i]=="TR";
                const bool included=ordinal<=(sub?subCountBox.getSelectedId():trCountBox.getSelectedId())-1;
                row->assignment.setTooltip(included?juce::String::fromUTF8("현재 선택한 출력에서 사용합니다."):juce::String::fromUTF8("물리 배정은 보존하지만 현재 선택한 출력에서는 사용하지 않습니다. 위 SUB·TR 개수는 대상별로 독립적입니다."));
            }
            auto* controls = row.get();
            row->assignment.onChange = [this, index, controls]
            {
                const auto item = controls->assignment.getSelectedId() - 1;
                if (synchronising || index >= draft.size() || !juce::isPositiveAndBelow (item, (int) controls->values.size())) return;
                draft[index] = controls->values[(size_t) item];
                controls->geometry.setEnabled(draft[index]!="None"&&draft[index]!="Custom");
                dirty = true;triggerAsyncUpdate();
                updateStatus();
            };
            addAndMakeVisible (row->label); addAndMakeVisible (row->assignment);
            addAndMakeVisible(row->geometry);
            row->geometry.setEnabled(draft[index]!="None"&&draft[index]!="Custom");
            row->geometry.onClick=[this,index,controls]
            {
                if(dirty){statusLabel.setText(juce::String::fromUTF8("위치·장면 기여도를 편집하기 전에 배치를 적용하세요."),juce::dontSendNotification);return;}
                // The editor numbers the stored rows, which an unconfirmed device can shift.
                const auto rows=routing.playbackOutputs?routing.playbackOutputs->outputOrder().source:std::vector<int>{};
                routing.showSceneEndpoint(rows.empty()?(int)index:index<rows.size()?rows[index]:-1,controls->geometry);
            };
            ui::applyThemeRecursively (row->assignment);
            rows.push_back (std::move (row));
        }
        updatePortNames();
        resized();
        repaint();
        if (onPreferredHeightChanged) onPreferredHeightChanged();
    }

    // Unticking a channel renumbers the outputs, so every row also names its port.
    void updatePortNames()
    {
        const auto* outputs=routing.playbackOutputs;const auto order=outputs?outputs->outputOrder():OutputPortOrder{};
        for(size_t i=0;i<rows.size();++i)
        {
            const auto port=outputs?outputs->portName(order,(int)i):juce::String();
            const auto number=(int)i>=order.connected&&(port.isNotEmpty()||order.connected>0)?juce::String::fromUTF8("연결 안 됨"):juce::String::fromUTF8("출력 ")+juce::String((int)i+1);
            rows[i]->label.setText(port.isNotEmpty()?number+"\n"+port:number,juce::dontSendNotification);
            rows[i]->label.setTooltip(port.isNotEmpty()?number+" / "+port:number);
        }
    }

    void countsChanged()
    {
        if (synchronising) return;
        geometryMessage.clear();
        dirty = true;
        triggerAsyncUpdate();
        rebuildRows();
        updateStatus();
    }

    void refreshFromRouting (bool discardDraft)
    {
        if(listenedController.get()!=routing.playbackOutputs)
        {if(listenedController)listenedController->removeChangeListener(this);listenedController=routing.playbackOutputs;if(listenedController)listenedController->addChangeListener(this);}
        // The page is constructed before Playback's output controller. Its
        // attachment changes which editor owns headphone mapping even if the
        // physical speaker layout and roles are identical.
        if(initialised&&managedChoices!=(routing.playbackOutputs!=nullptr))rebuildRows();
        const auto current = currentLayout();
        const auto roles = currentRoles();
        const int incomingSubs=routing.playbackOutputs?playbackOptionalCount(routing.playbackOutputs->state(),OutputRole::lfe)+1
            :(int)std::count_if(current.begin(),current.end(),[](const auto& p){return p.startsWith("SUB");})+1;
        const int incomingTr=routing.playbackOutputs?playbackOptionalCount(routing.playbackOutputs->state(),OutputRole::tr)+1:(int)std::count(current.begin(),current.end(),"TR")+1;
        const auto selected=routing.playbackOutputs?routing.playbackOutputs->state().selected:PlaybackOutputType::speakers;
        const auto topology=audioEngine.getOutputTopologyIdentifier();
        if (!discardDraft && initialised && current == baseline && roles == baselineRoles
            &&incomingSubs==baselineSubCount&&incomingTr==baselineTrCount&&selected==baselineType&&topology==baselineTopology)
        {
            externalChange = false; updatePortNames(); updateStatus();
            return;
        }
        if (!discardDraft && dirty)
        {
            externalChange=false;conflictDetail.clear();
            if(current.size()!=baseline.size()||selected!=baselineType||topology!=baselineTopology)
            {externalChange=true;conflictDetail=juce::String::fromUTF8("편집 중 출력 대상 또는 장치 채널 구성이 바뀌었습니다. 초안을 보존했습니다.");updateStatus();return;}
            auto merged=draft;
            for(size_t i=0;i<current.size();++i)
            {
                if(draft[i]!=baseline[i]&&current[i]!=baseline[i]&&draft[i]!=current[i])
                {externalChange=true;conflictDetail+=juce::String::fromUTF8("출력 ")+juce::String((int)i+1)+juce::String::fromUTF8(" 현재 적용: ")+current[i]+"; ";}
                else if(draft[i]==baseline[i])merged[i]=current[i];
            }
            const auto countConflict=[](int local,int old,int incoming){return local!=old&&incoming!=old&&local!=incoming;};
            if(countConflict(subCountBox.getSelectedId(),baselineSubCount,incomingSubs)||countConflict(trCountBox.getSelectedId(),baselineTrCount,incomingTr))
            {externalChange=true;conflictDetail+=juce::String::fromUTF8("현재 적용 SUB ")+juce::String(incomingSubs-1)+", TR "+juce::String(incomingTr-1)+"; ";}
            if(!externalChange)
            {
                const juce::ScopedValueSetter<bool> sync(synchronising,true);
                if(subCountBox.getSelectedId()==baselineSubCount)subCountBox.setSelectedId(incomingSubs,juce::dontSendNotification);
                if(trCountBox.getSelectedId()==baselineTrCount)trCountBox.setSelectedId(incomingTr,juce::dontSendNotification);
                draft=std::move(merged);baseline=current;baselineRoles=roles;baselineSubCount=incomingSubs;baselineTrCount=incomingTr;
                rebuildRows();
            }
            updateStatus();
            return;
        }
        const juce::ScopedValueSetter<bool> sync (synchronising, true);
        baseline = current; draft = current; baselineRoles = roles;baselineType=selected;baselineTopology=topology;
        dirty = false; externalChange = false; initialised = true;
        int speakers = 0, subs = 0, tactile = 0;
        for (const auto& value : draft)
        {
            if (value.startsWith ("SUB")) ++subs;
            else if (value == "TR") ++tactile;
            else if (value != "None" && value != "Custom" && value != "TR" && value!="HPL" && value!="HPR") ++speakers;
        }
        const auto preset=positionsForSpeakerCount(speakers);
        const bool free=std::any_of(draft.begin(),draft.end(),[&](const auto& s){return s.startsWith("SUB") ? s.substring(3).getIntValue()>subs : s!="None"&&s!="Custom"&&s!="TR"&&s!="HPL"&&s!="HPR"&&std::find(preset.begin(),preset.end(),s)==preset.end();});
        speakerCountBox.setSelectedId (free?101:speakers==0?100:juce::jlimit (1, 9, speakers), juce::dontSendNotification);
        subCountBox.clear (juce::dontSendNotification);
        trCountBox.clear (juce::dontSendNotification);
        for (int count = 0; count <= (int) draft.size(); ++count)
        {
            subCountBox.addItem (juce::String (count), count + 1);
            trCountBox.addItem (juce::String (count), count + 1);
        }
        subCountBox.setSelectedId (juce::jlimit (1,(int)draft.size()+1,incomingSubs), juce::dontSendNotification);
        trCountBox.setSelectedId (juce::jlimit (1,(int)draft.size()+1,incomingTr), juce::dontSendNotification);
        baselineSpeakerCount=speakerCountBox.getSelectedId();baselineSubCount=subCountBox.getSelectedId();baselineTrCount=trCountBox.getSelectedId();
        rebuildRows(); updateStatus();
    }

    bool confirmsConnection() const
    {
        const auto* outputs=routing.playbackOutputs;
        return outputs&&outputs->state().selected==PlaybackOutputType::speakers&&!externalChange&&!outputs->editsLocked()&&outputs->connectionReviewNeeded();
    }

    void applyLayout()
    {
        const auto shown=baselineTopology;refreshFromRouting(false);
        // The device changed a moment ago: show the new rows before anything is applied.
        if(shown!=baselineTopology||(!dirty&&!confirmsConnection()))return;
        const auto invalid = validationError();
        if (invalid.isNotEmpty()) { updateStatus(); return; }
        juce::String error;
        const bool applied=routing.playbackOutputs?routing.playbackOutputs->setLayout(draft,error,subCountBox.getSelectedId()-1,trCountBox.getSelectedId()-1):routing.setSpeakerLayout(draft,error);
        if (!applied)
        {
            statusLabel.setText (error.isNotEmpty() ? error : juce::String::fromUTF8("스피커 배치를 적용할 수 없습니다."), juce::dontSendNotification);
            return;
        }
        refreshFromRouting (true);
        statusLabel.setText (routing.playbackOutputs?routing.playbackOutputs->status():juce::String::fromUTF8("출력 배치를 적용했습니다."), juce::dontSendNotification);
    }

    void chooseMeasuredGeometry()
    {
        if(!importGeometry.isEnabled())return;
        const auto documentRevision=routing.playbackOutputs->revision(),routeRevision=audioEngine.getRoutingRevision(),restore=audioEngine.getRoutingRestoreGeneration();
        const auto topology=audioEngine.getOutputTopologyIdentifier();
        juce::WeakReference<PlaybackOutputController> owner(routing.playbackOutputs);
        geometryChooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("실제 스피커 위치를 저장한 측정 응답 WAV 선택"),juce::File(),"*.wav");
        geometryChooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
            [safe=juce::Component::SafePointer<SpeakerLayoutComponent>(this),owner,documentRevision,routeRevision,restore,topology](const juce::FileChooser& dialog)
            {
                if(!safe)return;const auto file=dialog.getResult();safe->geometryChooser.reset();
                if(!owner||safe->routing.playbackOutputs!=owner.get()||owner->revision()!=documentRevision
                    ||safe->audioEngine.getRoutingRevision()!=routeRevision||safe->audioEngine.getRoutingRestoreGeneration()!=restore
                    ||safe->audioEngine.getOutputTopologyIdentifier()!=topology)
                {safe->geometryMessage=juce::String::fromUTF8("파일 선택 중 출력 설정이 바뀌었습니다. 현재 배치를 확인한 뒤 다시 선택하세요.");safe->updateStatus();return;}
                if(file.existsAsFile())safe->importMeasuredGeometry(file);else safe->updateStatus();
            });
        updateStatus();
    }
    void importMeasuredGeometry(const juce::File& file)
    {
        if(dirty||externalChange){updateStatus();return;}
        if(!routing.playbackOutputs)
        {geometryMessage=juce::String::fromUTF8("현재 청취 출력의 배정을 준비한 뒤 측정 위치를 가져오세요.");updateStatus();return;}
        geometryImporting=true;geometryMessage.clear();const auto revision=++geometryImportRevision;updateStatus();
        const juce::Component::SafePointer<SpeakerLayoutComponent> safe(this);
        routing.playbackOutputs->importSpeakerGeometry(file,[safe,revision](bool,const juce::String& message)
        {if(!safe||safe->geometryImportRevision!=revision)return;safe->geometryImporting=false;safe->geometryMessage=message;safe->refreshFromRouting(false);safe->updateStatus();},
            [safe,revision]{return safe&&safe->geometryImportRevision==revision&&!safe->dirty&&!safe->externalChange;});
    }

    void changeListenerCallback (juce::ChangeBroadcaster*) override { triggerAsyncUpdate(); }
    void handleAsyncUpdate() override { if (isShowing()) refreshFromRouting (false); }

    RoutingComponent& routing;
    AudioEngine& audioEngine;
    juce::Label speakerCountLabel, subCountLabel, trCountLabel, requiredLabel, statusLabel;
    juce::ComboBox speakerCountBox, subCountBox, trCountBox;
    juce::TextButton applyButton { juce::String::fromUTF8("배치 적용") }, reloadButton { juce::String::fromUTF8("초안 취소·다시 읽기") };
    juce::TextButton audioDevices { juce::String::fromUTF8("오디오 장치...") };
    juce::TextButton importGeometry{juce::String::fromUTF8("측정 응답에서 실제 위치 가져오기...")};
    juce::TextButton editLayout3d{juce::String::fromUTF8("전체 스피커 3D 배치 · 위치와 공간 성분...")};
    std::unique_ptr<juce::FileChooser> geometryChooser;
    juce::String geometryMessage;
    std::uint64_t geometryImportRevision=0;
    bool geometryImporting=false;
    std::vector<std::unique_ptr<OutputRow>> rows;
    std::vector<juce::String> draft, baseline;
    std::vector<OutputRole> baselineRoles;
    juce::WeakReference<PlaybackOutputController> listenedController;
    PlaybackOutputType baselineType=PlaybackOutputType::speakers;
    juce::String baselineTopology,conflictDetail;
    int baselineSpeakerCount=0,baselineSubCount=0,baselineTrCount=0;
    juce::Rectangle<int> configurationBounds, assignmentBounds;
    bool synchronising = false, dirty = false, externalChange = false, initialised = false, managedChoices=false;
};
} // namespace xtc
