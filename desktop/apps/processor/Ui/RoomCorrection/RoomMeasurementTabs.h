#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include "Ui/Workflow/MeasurementNavigationContext.h"

namespace xtc
{
// Measurement workflows share a location, not capture state or audio devices.
// Activation is coalesced so parent and child visibility cannot repeat work.
class RoomMeasurementTabs final:public juce::Component,private juce::AsyncUpdater
{
    class Tabs final:public juce::TabbedComponent
    {
    public:
        Tabs():TabbedComponent(juce::TabbedButtonBar::TabsAtTop){}
        std::function<void()> changed;
        void currentTabChanged(int,const juce::String&) override{if(changed)changed();}
    };
public:
    RoomMeasurementTabs(std::unique_ptr<juce::Component> room,std::function<void()> activateRoom)
        :roomPage(room.get()),activate(std::move(activateRoom))
    {
        setComponentID("rc.measurements");tabs.setComponentID("rc.measurements.tabs");
        tabs.setOutline(0);tabs.setTabBarDepth(ui::secondaryTabHeight);
        tabs.addTab(juce::String::fromUTF8("방·스피커"),ui::cardColour(),room.release(),true);
        tabs.changed=[this]{activatePage();};addAndMakeVisible(tabs);addAndMakeVisible(navigation);
        navigation.read=[this]{auto s=readNavigation?readNavigation():MeasurementNavigationSnapshot{};s.wornPage=!roomSelected();return s;};
        navigation.onNavigate=[this](MeasurementNavigationTarget target,int originTab)
        {
            if(target==MeasurementNavigationTarget::room)showRoom();
            else if(target==MeasurementNavigationTarget::headphoneWorn)showHeadphoneWorn();
            else if(onNavigate)onNavigate(target,originTab);
        };
    }
    ~RoomMeasurementTabs() override{cancelPendingUpdate();}
    void addHeadphoneWornPage(std::unique_ptr<juce::Component> page)
    {headphonePage=page.get();tabs.addTab(juce::String::fromUTF8("헤드폰 착용 SUB"),ui::cardColour(),page.release(),true);}
    bool showRoom(){return showPage(roomPage);}
    bool showHeadphoneWorn(){return showPage(headphonePage.getComponent());}
    bool roomSelected() const noexcept{return tabs.getCurrentContentComponent()==roomPage;}
    void setCanonicalNavigation(bool enabled){tabs.setTabBarDepth(enabled?0:ui::secondaryTabHeight);navigation.setVisible(!enabled);canonicalNavigation=enabled;resized();}
    std::function<MeasurementNavigationSnapshot()> readNavigation;
    std::function<void(bool worn)> onPageChanged;
    std::function<void(MeasurementNavigationTarget,int)> onNavigate;
    void beginNavigation(MeasurementNavigationOrigin origin,std::uint64_t project,bool headphones,int tab=-1)
    {navigation.begin(origin,project,headphones,tab);}
    void clearNavigationOrigin(){navigation.clearOrigin();}
    void activatePage(){triggerAsyncUpdate();navigation.activatePage();}
    void visibilityChanged() override{if(isShowing())activatePage();else{cancelPendingUpdate();navigation.deactivatePage();}}
    void resized() override
    {auto a=getLocalBounds();navigation.setBounds(canonicalNavigation?juce::Rectangle<int>{}:a.removeFromTop(navigation.getPreferredHeight(getWidth())));tabs.setBounds(a);}
private:
    bool showPage(juce::Component* page)
    {
        if(!page)return false;
        for(int i=0;i<tabs.getNumTabs();++i)if(tabs.getTabContentComponent(i)==page)
        {tabs.setCurrentTabIndex(i);return true;}
        return false;
    }
    void handleAsyncUpdate() override{if(!isShowing())return;if(roomSelected()&&activate)activate();const int page=roomSelected()?0:1;if(page!=notifiedPage){notifiedPage=page;if(onPageChanged)onPageChanged(page==1);}}
    juce::Component* roomPage=nullptr;
    juce::Component::SafePointer<juce::Component> headphonePage;
    std::function<void()> activate;
    Tabs tabs;int notifiedPage=-1;bool canonicalNavigation=false;
    MeasurementNavigationBar navigation;
};
}
