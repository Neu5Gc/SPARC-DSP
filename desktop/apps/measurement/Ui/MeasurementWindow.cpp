#include "Persistence/UxLabProfile.h"
#include "MeasurementWindow.h"

#include "AppIdentity.h"
#include "Persistence/AppStateStore.h"
#include "MeasurementComponent.h"
#include "ResponsiveScrollablePage.h"

namespace xtc
{
namespace
{
template <typename ContentComponent>
using ScrollablePage = ui::ResponsiveScrollablePage<ContentComponent>;
}

MeasurementWindow::MeasurementWindow (AppStateStore& stateStore)
    : juce::DocumentWindow (app_identity::captureWindowTitle,
                            juce::Colour (0xfff4efe6),
                            juce::DocumentWindow::allButtons),
      appStateStore (stateStore)
{
    setUsingNativeTitleBar (! ux_lab::isReviewMode());
    if (ux_lab::isReviewMode()) setName (getName() + " | UX LAB " + ux_lab::variantId + " - disconnected review");
    setResizable (true, true);
    setResizeLimits (900, 700, 16384, 8640);
    setContentOwned (new ui::ResponsiveWindowContent<ScrollablePage<MeasurementComponent>> (780, appStateStore), true);

    const auto savedWindowState = appStateStore.loadWindowState();

    ui::restoreOrMaximiseWindow(*this,savedWindowState,ux_lab::isReviewMode(),1480,1040);

    setVisible (! ux_lab::isReviewMode());
}

MeasurementWindow::~MeasurementWindow()
{
    saveWindowState();
}

void MeasurementWindow::closeButtonPressed()
{
    saveWindowState();
    juce::JUCEApplication::getInstance()->systemRequestedQuit();
}

void MeasurementWindow::saveWindowState()
{
    if (! ux_lab::isReviewMode()) appStateStore.saveWindowState (getWindowStateAsString());
}

bool MeasurementWindow::keyPressed (const juce::KeyPress& key)
{
    if (auto* page = ui::responsiveWindowContent<ScrollablePage<MeasurementComponent>>(getContentComponent()))
        if (page->getContent().handleShortcutKeyPress (key))
            return true;

    return juce::DocumentWindow::keyPressed (key);
}

void MeasurementWindow::paintOverChildren (juce::Graphics& g)
{
    juce::DocumentWindow::paintOverChildren (g);

    auto bounds = getLocalBounds();
    const auto centre = bounds.getCentre();
    const auto outer = 16.0f;
    const auto inner = 5.0f;

    g.setColour (juce::Colour (0xff8ba39a).withAlpha (0.55f));
    g.drawLine ((float) centre.x - outer, (float) centre.y, (float) centre.x - inner, (float) centre.y, 1.5f);
    g.drawLine ((float) centre.x + inner, (float) centre.y, (float) centre.x + outer, (float) centre.y, 1.5f);
    g.drawLine ((float) centre.x, (float) centre.y - outer, (float) centre.x, (float) centre.y - inner, 1.5f);
    g.drawLine ((float) centre.x, (float) centre.y + inner, (float) centre.x, (float) centre.y + outer, 1.5f);
    g.fillEllipse ((float) centre.x - 1.5f, (float) centre.y - 1.5f, 3.0f, 3.0f);
}
} // namespace xtc

