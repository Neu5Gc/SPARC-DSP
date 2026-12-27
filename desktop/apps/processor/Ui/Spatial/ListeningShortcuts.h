#pragma once
#include "ListeningControls.h"
#include <array>
#include <optional>

namespace xtc::ui
{
// The same editor owns both the detailed controls and these four shortcuts.
// The highlight describes the selection. Installation is reported by the dock.
class ListeningShortcuts final : public juce::Component
{
public:
    std::function<void(int)> select;
    ListeningShortcuts()
    {
        setComponentID("listening.shortcuts");
        for (int i=0;i<4;++i)
        {
            auto& button=buttons[(size_t)i];
            addAndMakeVisible(button);button.setWantsKeyboardFocus(false);
            button.setComponentID("listening.quick."+juce::String(i));
            styleSecondaryButton(button);
            button.onClick=[this,i]{ if(select)select(i); };
        }
    }
    static int choice(const ListeningSelection& s)
    {
        if(s.spatialBypassed||(s.headphones&&s.bedDirect))return -1;
        if(!s.headphones&&s.bedDirect)return 0;
        if(s.xtc||s.stereoXtc)return s.stereo?2:3;
        return s.headphones&&s.stereo?0:1;
    }
    void refresh(const ListeningSelection& s,bool available)
    {
        const int current=choice(s);
        if(!lastHeadphones||*lastHeadphones!=s.headphones)
        {
            lastHeadphones=s.headphones;
            const char* names[]={"채널기반 재생","공간음향 재생","스테레오 XTC","공간음향 XTC"};
            const char* hints[]={s.headphones?"헤드폰에 FL/FR만 전달":"실제 스피커에 채널과 객체를 배치",
                s.headphones?"가상공간을 두 귀로 렌더링":"실제 스피커로 공간 처리",
                s.headphones?"FL/FR만 가상 스피커 XTC로 재생":"FL/FR만 실제 스피커 XTC로 재생",
                s.headphones?"다채널·객체를 두 귀로 렌더링한 뒤 가상 스피커 XTC 적용":"다채널·객체를 두 귀로 렌더링한 뒤 실제 스피커 XTC 적용"};
            for(size_t i=0;i<buttons.size();++i)
            {
                auto& b=buttons[i];
                b.setButtonText(juce::String::fromUTF8(names[i]));
                b.setTitle(juce::String::fromUTF8(hints[i]));
                b.setTooltip(b.getTitle()+juce::String::fromUTF8(". Windows 입력은 유지합니다. 선택 후 적용 상태를 확인하세요."));
            }
        }
        for(int i=0;i<4;++i)
        {
            auto& b=buttons[(size_t)i];
            if(b.isEnabled())b.setToggleState(i==current,juce::dontSendNotification);
            else b.getToggleStateValue()=i==current;
            b.setEnabled(available&&s.editable);
        }
    }
    void resized() override
    {
        auto row=getLocalBounds();
        for(size_t i=0;i<buttons.size();++i)
            buttons[i].setBounds(row.removeFromLeft(row.getWidth()/int(buttons.size()-i)).reduced(1,0));
    }
private:
    std::array<juce::TextButton,4> buttons;
    std::optional<bool> lastHeadphones;
};
}
