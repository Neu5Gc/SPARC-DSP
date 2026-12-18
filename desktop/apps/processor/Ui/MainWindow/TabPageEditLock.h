#pragma once

#include "JuceIncludes.h"
#include <vector>

namespace xtc::ui
{
// Project restore locks editing branches, not tabs or scrolling. In particular,
// disabling a whole Viewport also disables its scrollbar and wheel navigation.
class TabPageEditLock : private juce::ComponentListener
{
public:
    ~TabPageEditLock()
    {
        for (const auto& page : pages)
            if (page.component != nullptr) page.component->removeComponentListener (this);
    }
    void setLocked (juce::TabbedComponent& tabs, bool shouldLock)
    { setLocked (static_cast<juce::Component&> (tabs), shouldLock); }

    void setLocked (juce::Component& root, bool shouldLock)
    {
        if (locked == shouldLock) return;
        locked = shouldLock;
        if (locked)
            lockBranch (root);
        else
        {
            for (const auto& page : pages)
                if (page.component != nullptr)
                {
                    page.component->removeComponentListener (this);
                    page.component->setEnabled (page.wasEnabled);
                }
            pages.clear();
            for (const auto& text : textEditors)
                if (text.component != nullptr) text.component->setReadOnly (text.wasReadOnly);
            textEditors.clear();
        }
    }

    bool isLocked() const noexcept { return locked; }

private:
    static bool containsNavigation (juce::Component& component)
    {
        if (dynamic_cast<juce::Viewport*> (&component)
            || dynamic_cast<juce::TabbedComponent*> (&component)
            || dynamic_cast<juce::TextEditor*> (&component)) return true;
        // These editors own implementation children; lock the public control.
        if (dynamic_cast<juce::Slider*> (&component) || dynamic_cast<juce::ComboBox*> (&component)
            || dynamic_cast<juce::Button*> (&component)) return false;
        for (auto* child : component.getChildren()) if (containsNavigation (*child)) return true;
        return false;
    }
    void lockBranch (juce::Component& component)
    {
        if (auto* tabs = dynamic_cast<juce::TabbedComponent*> (&component))
        {
            for (int i = 0; i < tabs->getNumTabs(); ++i)
                if (auto* page = tabs->getTabContentComponent (i)) lockBranch (*page);
        }
        else if (auto* viewport = dynamic_cast<juce::Viewport*> (&component))
        {
            if (auto* content = viewport->getViewedComponent()) lockBranch (*content);
        }
        else if (auto* text = dynamic_cast<juce::TextEditor*> (&component))
        {
            textEditors.push_back ({text, text->isReadOnly()}); text->setReadOnly (true);
        }
        else if (containsNavigation (component))
        {
            for (auto* child : component.getChildren()) lockBranch (*child);
        }
        else
        {
            pages.push_back ({&component, component.isEnabled()}); component.setEnabled (false);
            component.addComponentListener (this);
        }
    }
    void componentEnablementChanged (juce::Component& component) override
    {
        // A live status refresh may update buttons during loading. It must not
        // release the edit guard merely because the containing viewport is live.
        if (locked && component.isEnabled()) component.setEnabled (false);
    }

    struct Page
    {
        juce::Component::SafePointer<juce::Component> component;
        bool wasEnabled;
    };
    std::vector<Page> pages;
    struct Text { juce::Component::SafePointer<juce::TextEditor> component; bool wasReadOnly; };
    std::vector<Text> textEditors;
    bool locked = false;
};
}
