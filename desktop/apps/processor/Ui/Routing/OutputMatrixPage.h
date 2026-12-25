// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "PlaybackOutputController.h"
#include "Ui/Mimo/MimoDesigner.h"
#include "UiTheme.h"

namespace xtc
{
inline juce::String outputMatrixSummary(const PlaybackOutputBank& bank)
{
    if(bank.mimoFile.isEmpty())return juce::String::fromUTF8("불러온 물리 출력 MIMO 필터 없음. 출력별 보정 사용 중.");
    const juce::File file(bank.mimoFile);
    return file.getFileName()+(!file.existsAsFile()?juce::String::fromUTF8(" | 파일을 찾을 수 없음")
        :bank.mimoEnabled?juce::String::fromUTF8(" | MIMO 필터 · 모노 보정 설정 유지")
        :juce::String::fromUTF8(" | 꺼짐 · 출력별 보정 사용 중"));
}

// The designer inside the workbench. The switch for the applied filter sits
// above it, because the workbench does not show PlaybackOutputControls.
class OutputMatrixPage final:public juce::Component,private juce::ChangeListener
{
public:
    OutputMatrixPage(PlaybackOutputController& c,std::unique_ptr<MimoDesigner> content,std::function<void()> beforeChange)
        :controller(&c),designer(std::move(content)),willChange(std::move(beforeChange))
    {
        enabled.setButtonText(juce::String::fromUTF8("물리 출력 MIMO 사용"));enabled.setComponentID("mimo.outputEnabled");
        enabled.setTooltip(juce::String::fromUTF8("끄면 출력별 EQ/FIR 보정으로 돌아갑니다. 필터 지정은 유지됩니다."));
        remove.setButtonText(juce::String::fromUTF8("MIMO 연결 해제"));remove.setComponentID("mimo.outputRemove");ui::styleSecondaryButton(remove);
        remove.setTooltip(juce::String::fromUTF8("MIMO 필터 지정을 해제하고 출력별 보정을 복원합니다. 원본 파일은 유지됩니다."));
        info.setMinimumHorizontalScale(1.0f);
        enabled.onClick=[this]{if(controller){willChange();controller->enableMatrixCorrection(enabled.getToggleState());refresh();}};
        remove.onClick=[this]{if(controller){willChange();controller->removeMatrixCorrection();refresh();}};
        addChildComponent(enabled);addChildComponent(remove);addChildComponent(info);addAndMakeVisible(*designer);
        c.addChangeListener(this);ui::applyThemeRecursively(*this);refresh();
    }
    ~OutputMatrixPage() override{if(controller)controller->removeChangeListener(this);}
    void paint(juce::Graphics& g) override{g.fillAll(ui::bodyColour());}
    void resized() override
    {
        auto area=getLocalBounds();
        if(enabled.isVisible())
        {
            auto strip=area.removeFromTop(78).reduced(18,4);auto row=strip.removeFromTop(36);
            remove.setBounds(row.removeFromRight(150));row.removeFromRight(8);enabled.setBounds(row);info.setBounds(strip);
        }
        designer->setBounds(area);
    }
private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override{refresh();}
    void refresh()
    {
        if(!controller)return;
        const auto& bank=controller->state().banks[0];const bool assigned=bank.mimoFile.isNotEmpty(),editable=!controller->editsLocked();
        enabled.setToggleState(bank.mimoEnabled,juce::dontSendNotification);enabled.setEnabled(editable);remove.setEnabled(editable);
        info.setText(outputMatrixSummary(bank),juce::dontSendNotification);info.setTooltip(info.getText());
        const bool changed=enabled.isVisible()!=assigned;
        enabled.setVisible(assigned);remove.setVisible(assigned);info.setVisible(assigned);
        if(changed)resized();
    }
    juce::WeakReference<PlaybackOutputController> controller;
    std::unique_ptr<MimoDesigner> designer;
    std::function<void()> willChange;
    juce::ToggleButton enabled;juce::TextButton remove;juce::Label info;
};
}
