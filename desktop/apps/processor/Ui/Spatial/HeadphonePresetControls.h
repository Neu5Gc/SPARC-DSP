#pragma once
#include "SpatialMessageText.h"
#include "Persistence/HeadphonePresetLibrary.h"
#include "UiTheme.h"
#include <atomic>

namespace xtc
{
class HeadphonePresetControls final : public juce::Component,private juce::Timer
{
public:
    std::function<spatial::SpatialPostEqSettings()> current;
    std::function<void(const spatial::SpatialPostEqSettings&)> selected;
    std::function<void()> manage;
    std::function<void()> onPreferredHeightChanged;
    std::function<juce::String()> context;
    explicit HeadphonePresetControls(juce::File directory=headphone_presets::defaultDirectory(),bool compact=false):folder(std::move(directory)),compactMode(compact)
    {
        setComponentID("headphone.presets");
        for(auto* c:std::initializer_list<juce::Component*>{&label,&choice,&name,&saveButton,&notice})addAndMakeVisible(*c);
        label.setText(juce::String::fromUTF8("헤드폰 / IEM 프리셋"),juce::dontSendNotification);label.setColour(juce::Label::textColourId,ui::textColour());
        ui::styleComboBox(choice);ui::styleTextEditor(name);ui::styleSecondaryButton(saveButton);
        notice.setColour(juce::Label::textColourId,ui::textColour());notice.setFont(juce::FontOptions(14.f));
        notice.setComponentID("headphone.preset.notice");notice.setJustificationType(juce::Justification::topLeft);
        choice.setTextWhenNothingSelected(juce::String::fromUTF8("저장된 보정 선택"));name.setTextToShowWhenEmpty(juce::String::fromUTF8("새 프리셋 이름"),ui::textColour());
        choice.setComponentID("headphone.preset.choice");name.setComponentID("headphone.preset.name");saveButton.setComponentID("headphone.preset.save");
        saveButton.onClick=[this]{if(!current)return;const auto settings=current();const auto title=name.getText();work([settings,title,folder=folder](Result& r){r.ok=headphone_presets::save(folder,title,settings,r.error);r.files=headphone_presets::inventory(folder);r.saved=true;});};
        if(compactMode){name.setVisible(false);notice.setVisible(false);saveButton.setButtonText(juce::String::fromUTF8("관리..."));saveButton.onClick=[this]{if(manage)manage();};}
        choice.onChange=[this]{const int index=choice.getSelectedId()-1;if(!juce::isPositiveAndBelow(index,(int)files.size()))return;
            const auto file=files[(size_t)index];work([file](Result& r){r.ok=headphone_presets::load(file,r.settings,r.error);r.loaded=true;r.name=file.getFileNameWithoutExtension();});};
        refresh();
    }
    ~HeadphonePresetControls()override{stopTimer();++*generation;}
    void refresh(){seenRevision=headphone_presets::revision().load();work([folder=folder](Result& r){r.files=headphone_presets::inventory(folder);r.ok=true;});}
    void cancelRequests(){++*generation;busy=false;choice.setEnabled(true);saveButton.setEnabled(true);showNotice({},false);}
    int getPreferredHeight()const noexcept{return compactMode?32+(notice.isVisible()?40:0):height;}
    void visibilityChanged()override{activity();}
    void resized()override
    {
        auto a=getLocalBounds();auto row=a.removeFromTop(32);label.setBounds(row.removeFromLeft(compactMode?145:190));
        if(compactMode){saveButton.setBounds(row.removeFromRight(110).reduced(2));choice.setBounds(row.reduced(2));notice.setBounds(a.reduced(2,1));return;}
        choice.setBounds(row.reduced(2));
        row=a.removeFromTop(32);saveButton.setBounds(row.removeFromRight(150).reduced(2));name.setBounds(row.reduced(2));notice.setBounds(a);
    }
    static constexpr int height=90;
private:
    friend struct HeadphonePresetUiTestAccess;
    void showNotice(const juce::String& text,bool problem)
    {
        const bool wasVisible=notice.isVisible();
        notice.setText(text,juce::dontSendNotification);notice.setTooltip(text);choice.setTooltip(text);
        notice.setColour(juce::Label::textColourId,problem?ui::dangerColour():ui::textColour());
        notice.setVisible(!compactMode||problem);
        if(wasVisible!=notice.isVisible())
        {resized();if(onPreferredHeightChanged)onPreferredHeightChanged();}
    }
    struct Result {bool ok=false,loaded=false,saved=false;spatial::SpatialPostEqSettings settings;std::vector<juce::File> files;juce::String error,name;};
    struct Job final:juce::ThreadPoolJob
    {
        std::function<void()> run;explicit Job(std::function<void()> f):ThreadPoolJob("Headphone presets"),run(std::move(f)){}
        JobStatus runJob()override{run();return jobHasFinished;}
    };
    static juce::ThreadPool& pool(){static juce::ThreadPool value(1);return value;}
    juce::String currentKey()const{return context?context():current?juce::JSON::toString(spatial::serialisePostEq(current())):juce::String{};}
    void timerCallback()override{if(!isShowing()){stopTimer();return;}if(!busy&&seenRevision!=headphone_presets::revision().load())refresh();}
    void activity(){if(isShowing())startTimer(500);else stopTimer();}
    struct Watcher:juce::ComponentMovementWatcher
    {
        HeadphonePresetControls& owner;
        explicit Watcher(HeadphonePresetControls& value):ComponentMovementWatcher(&value),owner(value){}
        void componentMovedOrResized(bool,bool)override{}
        void componentPeerChanged()override{owner.activity();}
        void componentVisibilityChanged()override{owner.activity();}
    };
    void work(std::function<void(Result&)> action)
    {
        busy=true;const auto token=++*generation;const auto state=generation;
        const auto expected=currentKey();
        choice.setEnabled(false);saveButton.setEnabled(false);showNotice(juce::String::fromUTF8("헤드폰 프리셋 처리 중..."),false);
        const juce::Component::SafePointer<HeadphonePresetControls> safe(this);
        pool().addJob(new Job([safe,state,token,expected,action=std::move(action)]
        {
            if(state->load()!=token)return;auto result=std::make_shared<Result>();
            try{action(*result);}catch(...){result->error=juce::String::fromUTF8("헤드폰 프리셋 작업에 실패했습니다.");}
            juce::MessageManager::callAsync([safe,state,token,expected,result]
            {
                if(!safe||state->load()!=token)return;
                safe->busy=false;safe->choice.setEnabled(true);safe->saveButton.setEnabled(true);
                if(result->loaded&&expected!=safe->currentKey())
                {safe->choice.setSelectedId(0,juce::dontSendNotification);safe->showNotice(juce::String::fromUTF8("프리셋을 적용하지 않았습니다. 불러오는 동안 설정이 바뀌었습니다."),true);return;}
                if(!result->loaded)
                {
                    safe->files=result->files;safe->choice.clear(juce::dontSendNotification);
                    for(size_t i=0;i<safe->files.size();++i)safe->choice.addItem(safe->files[i].getFileNameWithoutExtension(),(int)i+1);
                }
                safe->showNotice(result->ok?(result->loaded?juce::String::fromUTF8("불러옴: ")+result->name:juce::String::fromUTF8(result->saved?"프리셋을 응답 파일과 함께 저장했습니다.":"저장된 보정을 고르거나 현재 보정을 저장하세요."))
                    :result->error.isNotEmpty()?spatial::spatialErrorText(result->error,"헤드폰 프리셋 작업에 실패했습니다."):juce::String::fromUTF8("헤드폰 프리셋 작업에 실패했습니다."),!result->ok);
                if(!result->ok&&result->loaded)safe->choice.setSelectedId(0,juce::dontSendNotification);
                if(result->ok&&result->loaded&&safe->selected)safe->selected(result->settings);
            });
        }),true);
    }
    const juce::File folder;
    const bool compactMode;
    std::shared_ptr<std::atomic<unsigned>> generation=std::make_shared<std::atomic<unsigned>>(0);
    unsigned seenRevision=0;bool busy=false;Watcher watcher{*this};
    std::vector<juce::File> files;juce::Label label,notice;juce::ComboBox choice;juce::TextEditor name;juce::TextButton saveButton{juce::String::fromUTF8("새 프리셋 저장")};
};
}
