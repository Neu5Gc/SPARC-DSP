// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include "MainWindow/StudioTheme.h"
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace xtc::ui
{
// A message-thread overlay. It never creates a peer. The attaching component
// and root both bound its lifetime. Only a user response completes a prompt.
class StudioModal final : public juce::Component, private juce::ComponentListener,
                          private juce::FocusChangeListener, private juce::KeyListener
{
    using Weak = juce::Component::SafePointer<StudioModal>;
    using Target = juce::Component::SafePointer<juce::Component>;
    using Reply = std::function<void(int)>;

    static juce::Component& rootOf(juce::Component& origin)
    {
        auto* root=origin.getTopLevelComponent();
        if(auto* window=dynamic_cast<juce::DocumentWindow*>(root))
            if(auto* content=window->getContentComponent())return *content;
        return *root;
    }

    struct Message final : juce::Component
    {
        juce::TextLayout layout;
        Message(const juce::String& message,int width)
        {
            juce::AttributedString copy;
            copy.setWordWrap(juce::AttributedString::byWord);
            copy.append(message,StudioTheme::font(15.f),textColour());
            layout.createLayout(copy,float(width));
            setSize(width,juce::jmax(48,juce::roundToInt(std::ceil(layout.getHeight()))+10));
        }
        void paint(juce::Graphics& g) override {layout.draw(g,getLocalBounds().toFloat());}
    };

public:
    static StudioModal* show(juce::Component& origin,const juce::String& title,
                             std::unique_ptr<juce::Component> content)
    {
        if(!content)return nullptr;
        auto* modal=new StudioModal(origin,title);
        modal->owned=std::move(content);
        return modal->attach(*modal->owned);
    }

    // A plugin session must retain the actual editor until state capture ends.
    static StudioModal* showBorrowed(juce::Component& origin,const juce::String& title,
                                     juce::Component& content,std::function<void()> onClose)
    {
        auto* modal=new StudioModal(origin,title);
        modal->borrowedClose=std::move(onClose);
        return modal->attach(content);
    }

    // Match JUCE async message results: affirmative 1, secondary 2, cancel 0.
    static StudioModal* showMessage(juce::Component& origin,const juce::String& title,
                                    const juce::String& message,juce::StringArray actions={},Reply reply={})
    {
        auto* modal=new StudioModal(origin,title);
        modal->completion=std::move(reply);
        if(actions.isEmpty())actions.add(juce::String::fromUTF8("확인"));
        for(int i=0;i<actions.size();++i)
        {
            auto button=std::make_unique<juce::TextButton>(actions[i]);
            const int result=i==actions.size()-1?0:i+1;
            button->setComponentID("studio.modal.action."+juce::String(result));
            if(i==0)stylePrimaryButton(*button);else styleSecondaryButton(*button);
            button->onClick=[safe=Weak(modal),result]{if(safe)safe->finish(result);};
            modal->addAndMakeVisible(*button);
            modal->buttons.push_back(std::move(button));
        }
        const int width=juce::jlimit(180,490,rootOf(origin).getWidth()-104);
        modal->owned=std::make_unique<Message>(message,width);
        return modal->attach(*modal->owned);
    }

    static StudioModal* confirm(juce::Component& origin,const juce::MessageBoxOptions& options,Reply reply)
    {
        juce::StringArray labels;
        for(int i=0;i<options.getNumButtons();++i)labels.add(options.getButtonText(i));
        auto* parent=options.getAssociatedComponent();
        return showMessage(parent?*parent:origin,options.getTitle(),options.getMessage(),labels,std::move(reply));
    }

    static bool dismissTop(juce::Component& origin)
    {
        auto& root=rootOf(origin);
        for(int i=root.getNumChildComponents();--i>=0;)
            if(auto* modal=dynamic_cast<StudioModal*>(root.getChildComponent(i));modal&&modal->isVisible())
            {modal->requestClose();return true;}
        return false;
    }

    ~StudioModal() override
    {
        closing=true;
        if(watchingFocus)juce::Desktop::getInstance().removeFocusChangeListener(this);
        if(keyTarget)keyTarget->removeKeyListener(this);
        if(owner&&owner.getComponent()!=host.getComponent())owner->removeComponentListener(this);
        if(host)host->removeComponentListener(this);
        if(auto* content=getContentComponent())content->removeComponentListener(this);
        viewport.setViewedComponent(nullptr,false);
        owned.reset();
        setLookAndFeel(nullptr);
    }
    juce::Component* getContentComponent() const {return viewport.getViewedComponent();}
    std::function<void()> closeRequest;
    void finish(int result=0)
    {
        if(closing)return;
        closing=true;
        const Weak safe(this);
        auto done=std::move(completion);
        auto closed=std::move(borrowedClose);
        const auto source=owner;
        const auto previous=focus;
        if(isCurrentlyModal(false))exitModalState(0);
        if(!safe)return;
        setVisible(false);
        if(!safe)return;
        if(closed)
        {
            if(auto* content=getContentComponent())content->removeComponentListener(this);
            viewport.setViewedComponent(nullptr,false);
            closed();
        }
        // Keep controls alive until the initiating mouse/key callback unwinds.
        juce::MessageManager::callAsync([safe,source,previous,result,done=std::move(done)]() mutable
        {
            if(!safe)return;
            delete safe.getComponent();
            if(previous&&previous->isShowing()&&previous->isEnabled()&&!previous->isCurrentlyBlockedByAnotherModalComponent())
                previous->grabKeyboardFocus();
            if(source&&done)done(result);
        });
    }

    void resized() override
    {
        auto* content=getContentComponent();
        if(!content)return;
        const int footer=buttons.empty()?0:(getWidth()<510&&buttons.size()>2?int(buttons.size())*42:50);
        const int pad=20,header=60;
        const auto area=getLocalBounds().reduced(16);
        const int bar=viewport.getScrollBarThickness();
        const bool vertical=content->getHeight()+header+2*pad+footer>area.getHeight();
        const int width=content->getWidth()+2*pad+(vertical?bar:0);
        const int height=content->getHeight()+header+2*pad+footer+(width>area.getWidth()?bar:0);
        card=area.withSizeKeepingCentre(juce::jmin(area.getWidth(),width),juce::jmin(area.getHeight(),height));
        auto body=card.reduced(pad,0);
        closeButton.setBounds(body.removeFromTop(header).removeFromRight(70).reduced(0,13));
        body.reduce(0,pad);
        auto row=body.removeFromBottom(footer);
        const int cell=juce::jmin(154,row.getWidth()/juce::jmax(1,int(buttons.size())));
        for(auto& b:buttons)
        {
            auto box=footer>50?row.removeFromBottom(42):row.removeFromRight(cell).withTrimmedLeft(6);
            b->setBounds(box.removeFromBottom(35));
        }
        viewport.setBounds(body);
    }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(studioDark?juce::Colours::black.withAlpha(.55f):juce::Colour(0xff0b1e38).withAlpha(.32f));
        const auto panel=card.toFloat().reduced(.5f);
        g.setColour(cardColour());g.fillRoundedRectangle(panel,12.f);
        g.setColour(borderColour());g.drawRoundedRectangle(panel,12.f,1.f);
        g.drawHorizontalLine(card.getY()+60,panel.getX(),panel.getRight());
        g.setColour(textColour());g.setFont(StudioTheme::font(18.f,"SemiBold"));
        g.drawFittedText(getName(),card.reduced(20,0).removeFromTop(60).withTrimmedRight(80),juce::Justification::centredLeft,2);
    }
    bool keyPressed(const juce::KeyPress& key) override
    {
        if(key!=juce::KeyPress::escapeKey||closing)return false;
        requestClose();return true;
    }
    void mouseDown(const juce::MouseEvent& event) override
    {
        if(!card.contains(event.getPosition()))requestClose();
    }

private:
    StudioModal(juce::Component& origin,const juce::String& title)
        :owner(&origin),host(&rootOf(origin)),focus(juce::Component::getCurrentlyFocusedComponent())
    {
        setName(title);setTitle(title);setComponentID("studio.modal");
        setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
        setWantsKeyboardFocus(true);

        auto* theme=dynamic_cast<StudioTheme*>(&origin.getLookAndFeel());
        if(!theme)theme=dynamic_cast<StudioTheme*>(&host->getLookAndFeel());
        setLookAndFeel(theme?theme:&fallback);
        addAndMakeVisible(viewport);viewport.setScrollBarsShown(true,true);
        closeButton.setComponentID("studio.modal.close");styleSecondaryButton(closeButton);
        closeButton.onClick=[this]{requestClose();};addAndMakeVisible(closeButton);
    }
    StudioModal* attach(juce::Component& content)
    {
        if(content.getWidth()<=0||content.getHeight()<=0)content.setSize(760,540);
        viewport.setViewedComponent(&content,false);
        content.addComponentListener(this);
        host->addComponentListener(this);
        if(owner.getComponent()!=host.getComponent())owner->addComponentListener(this);
        const Weak safe(this);
        setBounds(host->getLocalBounds());
        host->addAndMakeVisible(this);
        if(!safe)return nullptr;
        toFront(false);
        if(safe&&isShowing()&&getPeer()!=nullptr)
        {
            enterModalState(false,nullptr,false);
            if(safe&&!closing)
            {
                watchingFocus=true;
                juce::Desktop::getInstance().addFocusChangeListener(this);
                closeButton.grabKeyboardFocus();
            }
        }
        return safe.getComponent();
    }
    // A text editor may consume Escape before it bubbles to its parent. Only
    // intercept keys for the current descendant, never a menu or file picker.
    void globalFocusChanged(juce::Component* next) override
    {
        if(keyTarget)keyTarget->removeKeyListener(this);
        keyTarget=nullptr;
        if(!closing&&next&&isParentOf(next))
        {
            keyTarget=next;
            next->addKeyListener(this);
        }
    }
    bool keyPressed(const juce::KeyPress& key,juce::Component* target) override
    {
        return !closing&&target&&isParentOf(target)&&!isCurrentlyBlockedByAnotherModalComponent()&&keyPressed(key);
    }
    void requestClose()
    {
        if(closing)return;
        if(auto ask=closeRequest)ask();else finish();
    }
    void componentMovedOrResized(juce::Component& c,bool,bool sizeChanged) override
    {
        if(!sizeChanged||closing)return;
        if(&c==host.getComponent())setBounds(c.getLocalBounds());
        else {resized();repaint();}
    }
    void componentBeingDeleted(juce::Component& c) override
    {
        if(&c==owner.getComponent()||&c==host.getComponent())delete this;
    }

    StudioTheme fallback;
    Target owner,host,focus,keyTarget;
    std::unique_ptr<juce::Component> owned;
    juce::Viewport viewport;
    juce::TextButton closeButton{juce::String::fromUTF8("닫기")};
    std::vector<std::unique_ptr<juce::TextButton>> buttons;
    juce::Rectangle<int> card;
    Reply completion;
    std::function<void()> borrowedClose;
    bool closing=false,watchingFocus=false;
};
}

