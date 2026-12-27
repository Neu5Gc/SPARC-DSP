#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace xtc::ui
{
// Feature owners communicate through header-only protocols. Independent smoke
// targets do not acquire link dependencies on the concrete editor/presenter.
class InlineFeatureEditor
{
public:
    virtual ~InlineFeatureEditor() = default;
    virtual void requestInlineClose() = 0;
    virtual void setInlineDismissCallback(std::function<void()>) = 0;
    // Zero retains the editor's authored minimum canvas. A positive value
    // opts a responsive owner into host-height fitting with its own detail scroll.
    virtual int inlineViewportMinimumHeight() const noexcept {return 0;}
    virtual bool hasPendingLiveEdits() const noexcept {return false;}
    virtual bool flushPendingLiveEdits(juce::String&) {return true;}
};
class InlineContentHeight
{
public:
    virtual ~InlineContentHeight() = default;
    virtual int preferredInlineHeight(int width) const = 0;
};
class InlineFeaturePresenter
{
public:
    virtual ~InlineFeaturePresenter() = default;
    virtual bool isInlineFeatureMode() const noexcept = 0;
    virtual bool showFeatureEditor(std::unique_ptr<juce::Component>,const juce::String&) = 0;
    virtual bool dismissFeatureEditor(juce::Component&) = 0;
    virtual void invalidateFeatureEditors() = 0;
};
// This viewport never owns its viewed component. The stack alone owns each
// editor, so opening a child preserves the parent's draft and scroll position.
class InlineFeatureHost final : public juce::Component
{
public:
    explicit InlineFeatureHost(juce::Component& parent,std::function<void(juce::Component&)> close={})
        :owner(&parent),userClose(std::move(close))
    {
        setComponentID("feature.inlineEditor");setWantsKeyboardFocus(true);
        heading.setFont(juce::FontOptions(21,juce::Font::bold));
        heading.setMinimumHorizontalScale(1.f);heading.setColour(juce::Label::textColourId,ui::textColour());
        heading.setComponentID("feature.inlineEditor.heading");
        back.setButtonText(juce::String::fromUTF8("← 돌아가기"));
        back.setTooltip(juce::String::fromUTF8("현재 편집을 마칩니다 (Esc)."));
        back.setComponentID("feature.inlineEditor.back");ui::styleSecondaryButton(back);
        back.onClick=[this]{requestBack();};
        for(auto* c:std::initializer_list<juce::Component*>{&heading,&back,&view})addAndMakeVisible(c);
        view.setScrollBarsShown(true,true);
    }
    ~InlineFeatureHost() override {view.setViewedComponent(nullptr,false);}
    std::function<void()> onFirstEditorOpening; // Capture the parent view before hiding controls or moving focus.
    std::function<void()> onStackChanged; // Consumer schedules any enclosing-pane reflow.
    bool active() const noexcept {return !stack.empty();}
    // A consumer may refuse user-close by leaving the current editor mounted.
    juce::Component* currentEditor() const noexcept {return active()?stack.back().content.get():nullptr;}
    size_t depth() const noexcept {return stack.size();}
    void setRootEditorPersistent(bool value)
    {
        if(persistentRoot==value)return;
        persistentRoot=value;
        if(active())resized();
    }
    void requestCloseForNavigation() {closeCurrentEditor();}
    bool hasPendingLiveEdits() const noexcept
    {
        for(const auto& editor:stack)
            if(auto* live=dynamic_cast<InlineFeatureEditor*>(editor.content.get());live&&live->hasPendingLiveEdits())return true;
        return false;
    }
    bool flushPendingLiveEdits(juce::String& error)
    {
        if(!hasPendingLiveEdits())return true;
        if(!owner||!isEnabled()){error="Feature editing is locked; pending changes are retained.";return false;}
        const auto token=generation;
        const juce::Component::SafePointer<InlineFeatureHost> safe(this);
        std::vector<juce::Component::SafePointer<juce::Component>> editors;
        for(const auto& item:stack)editors.emplace_back(item.content.get());
        for(const auto& editor:editors)
        {
            if(!editor){error="The feature editor changed before its pending changes were saved.";return false;}
            if(auto* live=dynamic_cast<InlineFeatureEditor*>(editor.getComponent());live&&!live->flushPendingLiveEdits(error))return false;
            if(!safe||safe->generation!=token){error="The feature editor changed while saving pending changes.";return false;}
        }
        return true;
    }
    bool push(std::unique_ptr<juce::Component> content,const juce::String& title)
    {
        if(!owner||!isEnabled()||pendingInvalidation!=0||!content)return false;
        const juce::Component::SafePointer<InlineFeatureHost> safe(this);const auto before=generation;
        const auto unchanged=[&]{return safe&&safe->generation==before;};
        if(stack.empty())
        {
            if(!baseCaptured)
            {
                const auto opening=onFirstEditorOpening;if(opening)opening();
                if(!unchanged()||!owner)return false;
                baseVisibility.clear();
                for(int i=0;i<owner->getNumChildComponents();++i)
                    if(auto* child=owner->getChildComponent(i);child!=this)
                        baseVisibility.push_back({child,child->isVisible()});
                baseCaptured=true;
            }
            // A replacement opened during old-editor teardown keeps the same
            // original base snapshot, rather than recording already hidden UI.
            const auto previous=baseVisibility;
            for(const auto& item:previous)
            {if(item.first)item.first->setVisible(false);if(!unchanged())return false;}
        }
        else
        {
            stack.back().scroll=view.getViewPosition();
            if(view.getViewedComponent()==stack.back().content.get())stack.back().enabled=stack.back().content->isEnabled();
            stack.back().content->setEnabled(false);
            if(!unchanged())return false;
        }
        view.setViewedComponent(nullptr,false);if(!unchanged())return false;
        const auto width=std::max(1,content->getWidth()),height=std::max(1,content->getHeight());
        const bool enabled=content->isEnabled();
        stack.push_back({std::move(content),title,++generation,width,height,{},enabled});
        const auto mountedGeneration=generation;
        // Close and completion belong to the same host. A generic presenter
        // must not leave a protocol editor accepted but still mounted.
        if(auto* lifecycle=dynamic_cast<InlineFeatureEditor*>(stack.back().content.get()))
        {
            const juce::Component::SafePointer<juce::Component> editor(stack.back().content.get());
            lifecycle->setInlineDismissCallback([safe,editor]
            {if(safe&&editor)safe->dismiss(*editor);});
            if(!safe||!editor||safe->generation!=mountedGeneration||safe->currentEditor()!=editor.getComponent())return false;
        }
        mount();
        if(safe){const auto changed=safe->onStackChanged;if(changed)changed();}
        return true;
    }
    bool dismiss(juce::Component& source)
    {
        if(stack.empty())return false;
        auto* current=stack.back().content.get();
        if(current!=&source&&!current->isParentOf(&source))return false;
        const auto token=stack.back().generation;
        const juce::Component::SafePointer<InlineFeatureHost> safe(this);
        juce::MessageManager::callAsync([safe,token]
        {if(safe&&safe->active()&&safe->stack.back().generation==token)safe->pop();});
        return true;
    }
    void invalidate()
    {
        const juce::Component::SafePointer<InlineFeatureHost> safe(this);
        ++invalidationGeneration;pendingInvalidation=0;
        const auto transition=++generation;
        // Publish the empty stack before any visibility callback or destructor.
        // Retired content cannot be found and deleted again by re-entry.
        auto retired=std::move(stack);stack.clear();
        view.setViewedComponent(nullptr,false);
        retired.clear();
        if(!safe||safe->generation!=transition)return;
        setVisible(false);if(!safe||safe->generation!=transition)return;
        setEnabled(true);if(!safe||safe->generation!=transition)return;
        restoreBase();
        if(safe&&safe->generation==transition){const auto changed=safe->onStackChanged;if(changed)changed();}
    }
    void invalidateSoon()
    {
        if(stack.empty())return;
        const juce::Component::SafePointer<InlineFeatureHost> safe(this);
        const auto token=++invalidationGeneration;pendingInvalidation=token;
        setEnabled(false);if(!safe||safe->pendingInvalidation!=token)return;
        // Structural pop may run first. It must not cancel cleanup or leave an
        // empty disabled host behind. Explicit invalidation starts a new epoch.
        juce::MessageManager::callAsync([safe,token]
        {if(safe&&safe->pendingInvalidation==token){safe->invalidate();if(safe&&safe->owner)safe->owner->resized();}});
    }
    bool keyPressed(const juce::KeyPress& key) override
    {if(key==juce::KeyPress::escapeKey){requestBack();return true;}return false;}
    void paint(juce::Graphics& g) override {g.fillAll(ui::bodyColour());}
    void resized() override
    {
        auto area=getLocalBounds().reduced(12);
        const bool showHeader=!persistentRoot||depth()>1;
        back.setVisible(showHeader);heading.setVisible(showHeader);
        if(showHeader)
        {
            auto header=area.removeFromTop(42);
            back.setBounds(header.removeFromRight(130));header.removeFromRight(14);heading.setBounds(header);
            area.removeFromTop(8);
        }
        view.setBounds(area);
        if(active())
        {
            auto& editor=stack.back();const int width=std::max(editor.minimumWidth,view.getWidth()-view.getScrollBarThickness());
            const auto* responsive=dynamic_cast<InlineFeatureEditor*>(editor.content.get());
            // Component-only editors with their own detail viewports can opt in
            // without acquiring live-edit/close behavior from the protocol.
            const int minimum=responsive?responsive->inlineViewportMinimumHeight()
                :(int)editor.content->getProperties().getWithDefault("sparc.inlineViewportMinimumHeight",0);
            const int height=minimum>0?std::max(minimum,view.getHeight()-(width>view.getWidth()?view.getScrollBarThickness():0))
                :std::max(editor.minimumHeight,view.getHeight()-view.getScrollBarThickness());
            const auto* fullPage=dynamic_cast<const InlineContentHeight*>(editor.content.get());
            editor.content->setSize(width,fullPage?std::max(view.getHeight(),fullPage->preferredInlineHeight(width)):height);
        }
    }
private:
    struct Editor
    {
        std::unique_ptr<juce::Component> content;juce::String title;std::uint64_t generation;
        int minimumWidth,minimumHeight;juce::Point<int> scroll;bool enabled;
    };
    void requestBack()
    {
        if(!persistentRoot||depth()>1)closeCurrentEditor();
    }
    void closeCurrentEditor()
    {
        if(!active()||!isEnabled())return;
        // Content owns live-edit flushing and explicit-draft cancellation.
        // invalidate() intentionally does not call this user-close operation.
        const auto close=userClose;
        // A generic close override cannot bypass an editor's refusal to flush.
        if(auto* editor=dynamic_cast<InlineFeatureEditor*>(stack.back().content.get()))editor->requestInlineClose();
        else if(close)close(*stack.back().content);
        else dismiss(*stack.back().content);
    }
    void mount()
    {
        if(!active())return;
        const juce::Component::SafePointer<InlineFeatureHost> safe(this);const auto token=generation;
        const auto editor=juce::Component::SafePointer<juce::Component>(stack.back().content.get());
        const auto title=stack.back().title;const auto scroll=stack.back().scroll;const bool enabled=stack.back().enabled;
        const auto unchanged=[&]{return safe&&editor&&safe->generation==token&&safe->currentEditor()==editor.getComponent();};
        heading.setText(title,juce::dontSendNotification);
        editor->setEnabled(enabled);if(!unchanged())return;
        view.setViewedComponent(editor.getComponent(),false);if(!unchanged())return;
        setVisible(true);if(!unchanged())return;
        toFront(false);if(!unchanged())return;
        if(owner)setBounds(owner->getLocalBounds());if(!unchanged())return;
        resized();if(!unchanged())return;view.setViewPosition(scroll);if(!unchanged())return;
        if(isShowing())
        {
            if(back.isVisible())back.grabKeyboardFocus();
            else grabKeyboardFocus();
        }
    }
    void restoreBase()
    {
        const juce::Component::SafePointer<InlineFeatureHost> safe(this);const auto token=generation;
        // Keep the complete original snapshot until all callbacks finish. A new
        // editor opened by one of them reuses it and hides the restored base.
        const auto previous=baseVisibility;
        for(const auto& item:previous)
        {if(item.first)item.first->setVisible(item.second);if(!safe||safe->generation!=token)return;}
        baseVisibility.clear();baseCaptured=false;
    }
    void pop()
    {
        if(!active())return;
        const juce::Component::SafePointer<InlineFeatureHost> safe(this);
        auto retired=std::move(stack.back().content);stack.pop_back();const auto transition=++generation;
        view.setViewedComponent(nullptr,false);retired.reset();
        if(!safe||safe->generation!=transition)return;
        // A stale/locked cohort stays unmounted until its queued invalidation
        // removes it. Do not re-enable a retained parent or publish navigation.
        if(pendingInvalidation!=0)return;
        if(active())mount();
        else
        {
            const auto parent=owner;setVisible(false);if(!safe||safe->generation!=transition)return;
            restoreBase();if(!safe||safe->generation!=transition)return;
            if(parent)parent->resized();
        }
        if(safe&&safe->generation==transition){const auto changed=safe->onStackChanged;if(changed)changed();}
    }
    juce::Component::SafePointer<juce::Component> owner;std::function<void(juce::Component&)> userClose;
    std::vector<Editor> stack;std::uint64_t generation=0;
    std::uint64_t invalidationGeneration=0,pendingInvalidation=0;
    bool persistentRoot=false,baseCaptured=false;
    std::vector<std::pair<juce::Component::SafePointer<juce::Component>,bool>> baseVisibility;
    juce::Label heading;juce::TextButton back;juce::Viewport view;
};
}
