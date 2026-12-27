#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include "Mimo/MimoAuthoring.h"

namespace xtc
{
// Groups expand to stable speaker IDs in the saved recipe. The primary path stays independent.
class SupportGroups final : public juce::Component
{
public:
    std::function<juce::var()> readDraft;
    std::function<void(const juce::var&)> writeDraft;
    std::function<void()> review;
    std::function<void(double)> onBoundary;
    SupportGroups()
    {
        setComponentID("room.support");
        for(auto* c:std::initializer_list<juce::Component*>{&groups,&enabled,&low,&high,&gain,&boundary,&design})
            addAndMakeVisible(c);
        groups.setTextWhenNothingSelected(juce::String::fromUTF8("미배정"));
        groups.onChange=[this]{load();};
        design.setComponentID("room.support.design");
        design.onClick=[this]{if(review)review();};
        enabled.onClick=[this]{save();};
        for(auto* s:{&low,&high,&gain,&boundary})
        {
            s->setSliderStyle(juce::Slider::LinearHorizontal);
            s->setTextBoxStyle(s==&gain?juce::Slider::TextBoxRight:juce::Slider::TextBoxLeft,false,88,40);
            s->setTextValueSuffix(s==&gain?" dB":" Hz");
            s->setScrollWheelEnabled(false);
            s->onValueChange=[this,s]{
                if(s==&boundary || s==&low || s==&high)constrain(s);
                save(s==&boundary);
            };
        }
        low.setRange(0,299,1);high.setRange(1,300,1);
        gain.setRange(-36,6,.5);boundary.setRange(50,300,1);
        low.setTitle(juce::String::fromUTF8("지지 하한"));high.setTitle(juce::String::fromUTF8("지지 상한"));
        gain.setTitle(juce::String::fromUTF8("최대 지지 강도"));boundary.setTitle("Fsiso");
        load();
    }
    void update(const juce::StringArray& ids)
    {
        if(ids!=names)
        {
            const auto previous=groups.getText();
            names=ids;
            groups.clear(juce::dontSendNotification);
            members.clear();
            const auto add=[this](const juce::String& label,const juce::StringArray& outputs){
                members.push_back(outputs);
                groups.addItem(label,int(members.size()));
            };
            juce::StringArray front,surround,subs,heights;
            for(const auto& id:names)
            {
                if(id.startsWith("LFE") || id.startsWith("SUB"))subs.add(id);
                else if(id.startsWith("T") || id.endsWith("H"))heights.add(id);
                else if(id.startsWith("F"))front.add(id);
                else surround.add(id);
            }
            if(front.size()>1)add(juce::String::fromUTF8("전면"),front);
            if(surround.size()>1)add(juce::String::fromUTF8("서라운드"),surround);
            if(subs.size()>1)add("SUB",subs);
            if(heights.size()>1)add(juce::String::fromUTF8("높이"),heights);
            for(const auto& id:names)add(id,{id});
            int selected=0;
            for(int i=0;i<groups.getNumItems();++i)if(groups.getItemText(i)==previous)selected=i;
            groups.setSelectedItemIndex(names.isEmpty()?-1:selected,juce::dontSendNotification);
        }
        if(!isMouseButtonDown(true) && !hasKeyboardFocus(true))load();
    }
    void resized() override
    {
        auto area=getLocalBounds().reduced(12,6);
        auto top=area.removeFromTop(40);
        design.setBounds(top.removeFromRight(150));
        top.removeFromLeft(210);boundary.setBounds(top.removeFromLeft(std::min(224,top.getWidth())));
        area.removeFromTop(6);
        groups.setBounds(area.removeFromLeft(122));area.removeFromLeft(6);
        enabled.setBounds(area.removeFromLeft(80));
        low.setBounds(area.removeFromLeft(88));area.removeFromLeft(16);
        high.setBounds(area.removeFromLeft(88));area.removeFromLeft(16);
        gain.setBounds(area);
    }
    void paint(juce::Graphics& g) override
    {
        ui::paintCard(g,getLocalBounds());
        g.setColour(ui::textColour());g.setFont(juce::FontOptions(17.f,juce::Font::bold));
        g.drawText("Support Groups",12,6,154,40,juce::Justification::centredLeft);
        g.setFont(15.f);g.drawText("Fsiso",172,6,50,40,juce::Justification::centredLeft);
        g.drawText(juce::String::fromUTF8("이상 개별 SISO"),boundary.getRight()+6,6,
                   std::max(0,design.getX()-boundary.getRight()-10),40,juce::Justification::centredLeft);
        g.drawText("~",low.getRight(),52,16,40,juce::Justification::centred);
    }
private:
    juce::ComboBox groups;
    juce::ToggleButton enabled {juce::String::fromUTF8("지지")};
    juce::TextButton design {juce::String::fromUTF8("통합 필터 설계 →")};
    juce::Slider low,high,gain,boundary;
    juce::StringArray names;
    std::vector<juce::StringArray> members;
    juce::StringArray selection() const
    {
        const int index=groups.getSelectedItemIndex();
        return juce::isPositiveAndBelow(index,int(members.size()))?members[size_t(index)]:juce::StringArray{};
    }
    void constrain(juce::Slider* changed)
    {
        const auto limit=boundary.getValue();
        low.setValue(std::min(low.getValue(),limit-1),juce::dontSendNotification);
        if(changed==&high)low.setValue(std::min(low.getValue(),high.getValue()-1),juce::dontSendNotification);
        high.setValue(juce::jlimit(low.getValue()+1,limit,high.getValue()),juce::dontSendNotification);
    }
    void load()
    {
        auto measurement=readDraft?readDraft()["measurement"]:juce::var{};
        auto settings=measurement["settings"];
        boundary.setValue(double(settings.getProperty("support_high_hz",120)),juce::dontSendNotification);
        juce::var row;
        const auto outputs=selection();
        groups.setTooltip(outputs.joinIntoString(" · "));
        if(auto* list=measurement["support_groups"].getArray())
            for(const auto& item:*list)if(outputs.contains(item["id"].toString())){row=item;break;}
        enabled.setToggleState(bool(row.getProperty("enabled",true)),juce::dontSendNotification);
        low.setValue(double(row.getProperty("low",15)),juce::dontSendNotification);
        high.setValue(double(row.getProperty("high",boundary.getValue())),juce::dontSendNotification);
        gain.setValue(double(row.getProperty("gain",settings.getProperty("max_helper_gain_db",-6))),juce::dontSendNotification);
        constrain(nullptr);
        if(onBoundary)onBoundary(boundary.getValue());
        for(auto* c:std::initializer_list<juce::Component*>{&low,&high,&gain,&enabled})
            c->setEnabled(groups.getSelectedId()!=0);
    }
    void save(bool boundaryOnly=false)
    {
        if(!readDraft||!writeDraft)return;
        auto draft=mimo::copy(readDraft());
        if(!draft.isObject()||!mimo::validRecipe(draft))draft=mimo::emptyRecipe(false);
        auto m=draft["measurement"];
        m["settings"].getDynamicObject()->setProperty("support_high_hz",boundary.getValue());
        if(!boundaryOnly && groups.getSelectedId()!=0)
        {
            juce::Array<juce::var> rows;
            for(const auto& name:names)
            {
                juce::var row(new juce::DynamicObject());
                auto* obj=row.getDynamicObject();
                obj->setProperty("id",name);obj->setProperty("enabled",true);
                obj->setProperty("low",15);obj->setProperty("high",300);
                obj->setProperty("gain",m["settings"].getProperty("max_helper_gain_db",-6));
                if(auto* old=m["support_groups"].getArray())
                    for(const auto& item:*old)if(item["id"].toString()==name){row=item;break;}
                if(selection().contains(name))
                {
                    obj=row.getDynamicObject();
                    obj->setProperty("enabled",enabled.getToggleState());
                    obj->setProperty("low",low.getValue());obj->setProperty("high",high.getValue());
                    obj->setProperty("gain",gain.getValue());
                }
                rows.add(row);
            }
            m.getDynamicObject()->setProperty("support_groups",rows);
            double ceiling=-36.;
            for(const auto& row:rows)ceiling=std::max(ceiling,double(row["gain"]));
            m["settings"].getDynamicObject()->setProperty("max_helper_gain_db",ceiling);
        }
        writeDraft(draft);
        if(onBoundary)onBoundary(boundary.getValue());
    }
};
}
