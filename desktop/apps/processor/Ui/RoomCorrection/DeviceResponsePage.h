#pragma once

#include "Ui/Routing/PeqEditorComponent.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "Ui/Routing/RoutingComponent.h"
#include "UiTheme.h"

namespace xtc
{
class DeviceResponsePage final : public juce::Component, private juce::ChangeListener, private juce::AsyncUpdater
{
public:
    DeviceResponsePage (RoutingComponent& owner, AudioEngine& audio, AppStateStore& store, bool isTactile)
        : routing (owner), engine (audio), directory (store.getSharedFilterDirectory()), tactile (isTactile),
          equalizer ({}, false, store, [this] (const ChannelDspConfig& value)
          {
              draft.gainDb = value.gainDb;
              draft.peqBands = value.peqBands;
              updateActions();
          })
    {
        setComponentID (tactile ? "response.tactile" : "response.speaker");
        for (juce::Component* item : std::initializer_list<juce::Component*> {
                &targets, &enabled, &fir, &choose, &clear, &equalizer, &apply, &undo, &status })
            addAndMakeVisible (*item);
        setOpaque (true);
        targets.setComponentID ("response.targets");
        enabled.setComponentID ("response.enabled");
        apply.setComponentID ("response.apply");
        undo.setComponentID ("response.undo");
        clear.setComponentID ("response.clearFir");
        fir.setComponentID ("response.fir");
        status.setComponentID ("response.status");
        equalizer.setComponentID ("response.equalizer");
        choose.setComponentID ("response.importFir");
        ui::styleComboBox (targets);
        targets.setName (juce::String::fromUTF8 ("보정할 출력"));
        targets.onChange = [this] { loadSelection(); };
        enabled.setButtonText (juce::String::fromUTF8 ("응답 보정 사용"));
        enabled.onClick = [this] { draft.enabled = enabled.getToggleState(); updateActions(); };
        choose.setButtonText (juce::String::fromUTF8 ("FIR 불러오기…"));
        clear.setButtonText (juce::String::fromUTF8 ("FIR 제거"));
        apply.setButtonText (juce::String::fromUTF8 ("보정 적용"));
        undo.setButtonText (juce::String::fromUTF8 ("변경 취소"));
        for (auto* b : { &choose, &clear, &undo }) ui::styleSecondaryButton (*b);
        ui::stylePrimaryButton (apply);
        clear.onClick = [this] { draft.convolution = {}; updateActions(); };
        undo.onClick = [this] { refreshTargets(); };
        choose.onClick = [this]
        {
            chooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8 ("모노 보정 FIR 선택"), directory, "*.wav;*.aif;*.aiff");
            const auto id = targets.getSelectedId();
            const auto token = selectionGeneration;
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [safe = juce::Component::SafePointer<DeviceResponsePage> (this), id, token] (const juce::FileChooser& dialog)
                {
                    if (!safe || !safe->isShowing() || safe->selectionGeneration != token || safe->targets.getSelectedId() != id) return;
                    const auto file = dialog.getResult();
                    if (!file.existsAsFile()) return;
                    safe->draft.convolution = { InputConvolutionMode::customFile, file.getFullPathName(), -1 };
                    safe->updateActions();
                });
        };
        apply.onClick = [this]
        {
            juce::String error;
            if (routing.setDeviceResponse (targets.getSelectedId() - 1, tactile, draft, revision, restore, bank, error))
            {
                refreshTargets();
                status.setText (juce::String::fromUTF8 ("보정을 적용했습니다."), juce::dontSendNotification);
            }
            else status.setText (error, juce::dontSendNotification);
        };
        equalizer.setCompactPresentation (true);
        equalizer.setPreviewNotice (juce::String::fromUTF8 ("EQ와 FIR을 편집한 뒤 보정 적용을 누르세요."), false);
        engine.addChangeListener (this);
        routing.addChangeListener (this);
        // Populate from the cached routing snapshot at construction. Attaching
        // an already-visible child to a visible page need not produce a JUCE
        // visibilityChanged callback, so visibility alone cannot own first load.
        refreshTargets();
    }

    ~DeviceResponsePage() override
    {
        cancelPendingUpdate();
        routing.removeChangeListener (this);
        engine.removeChangeListener (this);
    }
    void paint (juce::Graphics& g) override { g.fillAll (ui::bodyColour()); }
    void activatePage() { if (isShowing()) triggerAsyncUpdate(); }
    void visibilityChanged() override { activatePage(); }
    void parentHierarchyChanged() override { activatePage(); }
    int getPreferredContentHeight (int width) const
    {
        return targets.getNumItems() == 0 ? 130 : 190 + equalizer.getPreferredContentHeight (std::min (1440, width - 32));
    }
    void setPreferredContentSizeChangedCallback (std::function<void()> callback) { onHeight = std::move (callback); }
    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        area.setWidth (std::min (1440, area.getWidth()));
        auto first = area.removeFromTop (34);
        targets.setBounds (first.removeFromLeft (std::min (430, first.getWidth()/2)));
        first.removeFromLeft (12);
        enabled.setBounds (first.removeFromLeft (180));
        area.removeFromTop (8);
        auto file = area.removeFromTop (32);
        choose.setBounds (file.removeFromLeft (145)); file.removeFromLeft (6);
        clear.setBounds (file.removeFromLeft (100)); file.removeFromLeft (8);
        fir.setBounds (file);
        area.removeFromTop (8);
        auto actions = area.removeFromTop (34);
        apply.setBounds (actions.removeFromLeft (135)); actions.removeFromLeft (6);
        undo.setBounds (actions.removeFromLeft (115)); actions.removeFromLeft (8);
        status.setBounds (actions);
        area.removeFromTop (10);
        equalizer.setBounds (area.removeFromTop (equalizer.getPreferredContentHeight (area.getWidth())));
    }
private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override { if (isShowing()) triggerAsyncUpdate(); }
    int currentBank() const { return routing.playbackOutputs ? (int) routing.playbackOutputs->state().selected : -1; }
    bool editingStored() const { return routing.playbackOutputs && routing.playbackOutputs->showsStoredRouting(); }
    RoutingState responseState() const { return editingStored() ? routing.editedRoutingState() : engine.getRoutingState(); }
    void handleAsyncUpdate() override
    {
        if (isShowing() && (revision != engine.getRoutingRevision() || restore != engine.getRoutingRestoreGeneration()
            || bank != currentBank() || storedBank != editingStored()))
            refreshTargets();
    }
    void refreshTargets()
    {
        const bool hadDraft = !(draft == stored);
        const int last = targets.getSelectedId();
        const auto current = responseState();
        targets.clear (juce::dontSendNotification);
        for (int i = 0; i < (int)current.outputChannels.size(); ++i)
        {
            const auto role = current.outputChannels[(size_t)i].role;
            if (tactile ? role != OutputRole::tr : role != OutputRole::speaker && role != OutputRole::lfe) continue;
            const auto id = RoutingComponent::describeOutputIdentity(current,i,routing.playbackOutputs?&routing.playbackOutputs->state().layout:nullptr);
            targets.addItem (id.target + juce::String::fromUTF8 (" · ") + id.hardware, i + 1);
        }
        targets.setTextWhenNoChoicesAvailable (juce::String::fromUTF8 (tactile ? "재생 구성에서 TR 출력을 배정하세요." : "재생 구성에서 스피커 또는 SUB 출력을 배정하세요."));
        const int first = targets.getNumItems() > 0 ? targets.getItemId (0) : 0;
        targets.setSelectedId (targets.indexOfItemId (last) >= 0 ? last : first, juce::dontSendNotification);
        loadSelection();
        if (hadDraft) status.setText (juce::String::fromUTF8 ("현재 적용된 보정을 다시 불러왔습니다."), juce::dontSendNotification);
        if (onHeight) onHeight();
    }
    void loadSelection()
    {
        ++selectionGeneration;
        const auto state = responseState();
        const int index = targets.getSelectedId() - 1;
        stored = {};
        if (juce::isPositiveAndBelow (index, (int) state.outputChannels.size()))
            stored = tactile ? state.outputChannels[(size_t)index].trCalibration : state.outputChannels[(size_t)index].speakerCalibration;
        draft = stored;
        if (isShowing())
        {
            revision = engine.getRoutingRevision();
            restore = engine.getRoutingRestoreGeneration();
            bank = currentBank();
            storedBank = editingStored();
        }
        enabled.setToggleState (draft.enabled, juce::dontSendNotification);
        ChannelDspConfig eq;
        eq.gainDb = draft.gainDb;
        eq.peqBands = draft.peqBands;
        equalizer.setConfig (eq);
        status.setText ({}, juce::dontSendNotification);
        updateActions();
    }
    void updateActions()
    {
        const bool available = targets.getSelectedId() > 0;
        const bool dirty = !(draft == stored);
        for (juce::Component* item : std::initializer_list<juce::Component*> {
                &enabled, &choose, &clear, &fir, &equalizer, &apply, &undo, &status }) item->setVisible (available);
        targets.setEnabled (available && !dirty);
        apply.setEnabled (dirty);
        undo.setEnabled (dirty);
        clear.setEnabled (draft.convolution.mode != InputConvolutionMode::off);
        fir.setText (draft.convolution.filePath.isEmpty() ? juce::String::fromUTF8 ("FIR 없음") :
            juce::File (draft.convolution.filePath).getFileName(), juce::dontSendNotification);
        fir.setTooltip (draft.convolution.filePath);
    }
    RoutingComponent& routing;
    AudioEngine& engine;
    juce::File directory;
    bool tactile;
    juce::ComboBox targets;
    juce::ToggleButton enabled;
    juce::TextButton choose, clear, apply, undo;
    juce::Label fir, status;
    OutputResponseCalibration stored, draft;
    PeqEditorComponent equalizer;
    std::unique_ptr<juce::FileChooser> chooser;
    std::function<void()> onHeight;
    std::uint64_t revision = UINT64_MAX, restore = UINT64_MAX, selectionGeneration = 0;
    int bank = -1;
    bool storedBank = false;
};
}

