#pragma once

#include "JuceIncludes.h"

#include <functional>
#include <algorithm>
#include <cmath>
#include <type_traits>
#include <utility>

namespace xtc::ui
{
namespace detail
{
template <typename T, typename = void>
struct HasPreferredContentSizeChangedCallback : std::false_type
{
};

template <typename T>
struct HasPreferredContentSizeChangedCallback<T,
                                              std::void_t<decltype (std::declval<T&>().setPreferredContentSizeChangedCallback (
                                                  std::declval<std::function<void()>>()))>> : std::true_type
{
};
}

// JUCE has already converted native DPI to logical client coordinates here.
// Scale only this outer content host, never the Desktop or nested viewports.
inline float responsiveWindowScale(int width,int height) noexcept
{
    return std::clamp(std::min((float)width/1440.f,(float)height/900.f),1.f,1.35f);
}
inline bool maximiseFirstNormalWindow(bool restored,bool review) noexcept
{return !restored&&!review;}
inline void restoreOrMaximiseWindow(juce::DocumentWindow& window,const juce::String& saved,
                                    bool review,int fallbackWidth,int fallbackHeight)
{
    const bool restored=saved.isNotEmpty()&&window.restoreWindowStateFromString(saved);
    if(restored)return;
    window.centreWithSize(fallbackWidth,fallbackHeight);
    if(!maximiseFirstNormalWindow(restored,review))return;
   #if JUCE_MAC
    // setFullScreen would move the window to its own space without a menu bar.
    if(const auto* display=juce::Desktop::getInstance().getDisplays().getDisplayForRect(window.getBounds()))
    {
        auto area=display->userArea;
        if(auto* peer=window.getPeer())area=peer->getFrameSize().subtractedFrom(area);
        window.setBounds(area);
    }
   #else
    // On Windows JUCE's native peer implements this with SW_SHOWMAXIMIZED,
    // retaining the normal frame and normal bounds for the Restore button.
    window.setFullScreen(true);
   #endif
}
template <typename ContentComponent>
class ResponsiveWindowContent final:public juce::Component
{
public:
    template <typename... Args>
    explicit ResponsiveWindowContent(Args&&... args):content(std::forward<Args>(args)...)
    {setComponentID("ui.responsiveWindow");addAndMakeVisible(content);}
    ContentComponent& getContent() noexcept{return content;}
    const ContentComponent& getContent() const noexcept{return content;}
    float contentScale() const noexcept{return scale;}
    void resized() override
    {
        scale=responsiveWindowScale(getWidth(),getHeight());
        const auto transform=juce::AffineTransform::scale(scale);
        if(content.getTransform()!=transform)content.setTransform(transform);
        // Floor prevents fractional scaling from extending the far edge beyond
        // the client. All child/viewport geometry stays in one logical space.
        content.setBounds(0,0,std::max(1,(int)std::floor(getWidth()/scale)),
                                std::max(1,(int)std::floor(getHeight()/scale)));
    }
private:
    ContentComponent content;
    float scale=1.f;
};
template <typename ContentComponent>
ContentComponent* responsiveWindowContent(juce::Component* owner) noexcept
{
    if(auto* host=dynamic_cast<ResponsiveWindowContent<ContentComponent>*>(owner))return &host->getContent();
    return dynamic_cast<ContentComponent*>(owner);
}

template <typename ContentComponent>
class ResponsiveScrollablePage final : public juce::Component
{
public:
    template <typename... Args>
    ResponsiveScrollablePage (int minimumContentWidthToUse, Args&&... args)
        : minimumContentWidth (juce::jmax (1, minimumContentWidthToUse)),
          content (std::forward<Args> (args)...)
    {
        addAndMakeVisible (viewport);
        viewport.setScrollBarsShown (true, false, true, false);
        viewport.setViewedComponent (&content, false);

        if constexpr (detail::HasPreferredContentSizeChangedCallback<ContentComponent>::value)
        {
            content.setPreferredContentSizeChangedCallback ([safeThis = juce::Component::SafePointer<ResponsiveScrollablePage> (this)]
            {
                if (safeThis != nullptr)
                    safeThis->refreshContentBounds();
            });
        }
    }

    ContentComponent& getContent() noexcept { return content; }
    const ContentComponent& getContent() const noexcept { return content; }

    // The page retains content ownership while an external page provides the
    // only viewport. Clear the old viewed pointer before reparenting the child.
    ContentComponent& detachContentForExternalHost()
    {
        externallyHosted = true;
        viewport.setViewedComponent (nullptr, false);
        if constexpr (detail::HasPreferredContentSizeChangedCallback<ContentComponent>::value)
            content.setPreferredContentSizeChangedCallback ({});
        return content;
    }

    void resized() override
    {
        viewport.setBounds (getLocalBounds());
        refreshContentBounds();
    }

    void refreshContentBounds()
    {
        if (externallyHosted || viewport.getWidth() <= 0 || viewport.getHeight() <= 0)
            return;

        const auto applyContentSize = [this] (int width)
        {
            const auto height = juce::jmax (1, content.getPreferredContentHeight (width));
            if (content.getWidth() != width || content.getHeight() != height)
                content.setSize (width, height);
        };

        // The scrollbar can change the visible width after the first sizing
        // pass. Recalculate only when it actually did so; stable tab switches
        // must not lay out large plot pages twice.
        const auto firstWidth = juce::jmax (minimumContentWidth, viewport.getMaximumVisibleWidth());
        applyContentSize (firstWidth);
        const auto settledWidth = juce::jmax (minimumContentWidth, viewport.getMaximumVisibleWidth());
        if (settledWidth != firstWidth)
            applyContentSize (settledWidth);
    }

private:
    bool externallyHosted = false;
    int minimumContentWidth = 1;
    ContentComponent content;
    // Destroy the viewport first so it releases the non-owning viewed-component
    // pointer while content is still alive.
    juce::Viewport viewport;
};
}
