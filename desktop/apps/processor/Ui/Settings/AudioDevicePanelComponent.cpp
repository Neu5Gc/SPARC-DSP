#include "Persistence/UxLabProfile.h"
#include "Ui/MainWindow/StudioTheme.h"
#include "AudioDevicePanelComponent.h"
#include "AsioAttributionComponent.h"

#include "PreferencesLayout.h"
#include "AudioDeviceResetPresentation.h"
#include "UiTheme.h"
#include "Audio/SharedDeviceInputPolicy.h"
#include "UxLabKorean.h"

#include <algorithm>
#include <cmath>

namespace xtc
{
const auto textColour = ui::textColour();

void styleSmallLabel (juce::Label& label)
{
    label.setColour (juce::Label::textColourId, textColour);
    label.setFont (juce::FontOptions (16.0f));
}

// Native driver inputs remain available for measurement even when programme
// audio comes from an independent Windows endpoint or Virtual AVR.
class PhysicalInputChannelsComponent final : public juce::Component
{
public:
    PhysicalInputChannelsComponent (juce::AudioDeviceManager& managerToUse,
                                    std::function<void()> onChangedToUse,
                                    std::function<bool()> isBlockedToUse)
        : manager (managerToUse), onChanged (std::move (onChangedToUse)), isBlocked (std::move (isBlockedToUse))
    {
        title.setText (juce::String::fromUTF8 ("드라이버 입력 장치 · 입력 채널"), juce::dontSendNotification);
        styleSmallLabel (title);
        deviceCombo.setComponentID ("audio-input-device");
        deviceCombo.setTooltip (juce::String::fromUTF8 ("기본 오디오 드라이버의 입력을 고릅니다. ASIO는 같은 장치의 입출력을 함께 열며, 독립 Windows 입력은 위의 재생 입력 장치에서 고릅니다."));
        deviceCombo.onChange = [this] { applyInputDevice(); };
        status.setMinimumHorizontalScale (1.0f);
        status.setJustificationType (juce::Justification::topLeft);
        status.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.72f));
        status.setFont (juce::FontOptions (15.f));
        addAndMakeVisible (title);
        addAndMakeVisible (deviceCombo);
        addAndMakeVisible (status);
        addAndMakeVisible (viewport);
        viewport.setViewedComponent (&channelList, false);
        viewport.setScrollBarsShown (true, false);
        refreshFromDevice();
    }

    int getPhysicalInputCount() const noexcept { return (int) toggles.size(); }

    void enablementChanged() override
    {
        deviceCombo.setEnabled (! sharedDriver() && ! blocked());
    }

    int getPreferredHeight (int width) const noexcept
    {
        const auto columns = width >= 640 ? 3 : (width >= 420 ? 2 : 1);
        const auto rows = ((int) toggles.size() + columns - 1) / columns;
        return 22 + 34 + 8 + 48 + (rows > 0 ? 8 + juce::jmin (144, rows * 24) : 0);
    }

    void resized() override
    {
        auto area = getLocalBounds();
        title.setBounds (area.removeFromTop (22));
        deviceCombo.setBounds (area.removeFromTop (34));
        area.removeFromTop (8);
        status.setBounds (area.removeFromTop (48));
        area.removeFromTop (8);
        viewport.setBounds (area);
        layoutChannels();
    }

    void refreshFromDevice()
    {
        if (ux_lab::isReviewMode())
        {
            deviceCombo.setTextWhenNothingSelected (juce::String::fromUTF8 ("장치 미연결"));
            deviceCombo.setEnabled (false);
            return;
        }
        const juce::ScopedValueSetter<bool> scopedRefresh (refreshing, true);
        const auto setup = manager.getAudioDeviceSetup();
        const auto asio = audio_device::usesAsio (manager);
        const auto shared = sharedDriver();
        const auto currentType = manager.getCurrentAudioDeviceType();
        juce::StringArray names;
        if (auto* type = manager.getCurrentDeviceTypeObject()) names = type->getDeviceNames (true);
        if (shared)
        {
            names.clear();
            if (setup.outputDeviceName.isNotEmpty()) names.add (setup.outputDeviceName);
        }
        const auto selectedName = shared ? setup.outputDeviceName : setup.inputDeviceName;
        if (selectedName.isNotEmpty() && ! names.contains (selectedName)) names.add (selectedName);
        if (names != deviceNames || cachedType != currentType || deviceCombo.getNumItems() == 0)
        {
            deviceNames = names;
            deviceCombo.clear (juce::dontSendNotification);
            deviceCombo.addItem (juce::String::fromUTF8 ("<< 없음 >>"), 1);
            for (int index = 0; index < deviceNames.size(); ++index) deviceCombo.addItem (deviceNames[index], index + 2);
        }
        deviceCombo.setSelectedId (selectedName.isEmpty() ? 1 : deviceNames.indexOf (selectedName) + 2, juce::dontSendNotification);
        deviceCombo.setEnabled (! shared && ! blocked());
        auto* device = manager.getCurrentAudioDevice();
        const auto channelNames = device != nullptr ? device->getInputChannelNames() : juce::StringArray{};
        const auto active = device != nullptr ? device->getActiveInputChannels() : juce::BigInteger{};
        if (cachedChannels != channelNames || cachedType != currentType)
        {
            cachedChannels = channelNames;
            cachedType = currentType;
            toggles.clear();
            for (int index = 0; index < channelNames.size(); ++index)
            {
                auto toggle = std::make_unique<juce::ToggleButton>();
                toggle->setButtonText (juce::String::fromUTF8 ("입력 ") + juce::String (index + 1) + " - " + channelNames[index]);
                toggle->setComponentID ((asio ? "asio-physical-input-" : "audio-physical-input-") + juce::String (index + 1));
                toggle->setTooltip (juce::String::fromUTF8 ("켠 물리 입력은 채널 번호순으로 재생에 전달됩니다. 측정 마이크는 별도로 선택합니다. 드라이버 루프백은 의도한 연결에만 켜세요."));
                toggle->setColour (juce::ToggleButton::textColourId, ui::textColour());
                toggle->setColour (juce::ToggleButton::tickColourId, ui::darkTickColour());
                toggle->setColour (juce::ToggleButton::tickDisabledColourId, ui::textColour().withAlpha (0.28f));
                toggle->onClick = [this] { applyInputChannels(); };
                channelList.addAndMakeVisible (*toggle);
                toggles.push_back (std::move (toggle));
            }
            layoutChannels();
        }
        for (int index = 0; index < (int) toggles.size(); ++index)
            toggles[(size_t) index]->setToggleState (active[index], juce::dontSendNotification);
        if (lastError.isEmpty())
            status.setText (asio
                ? juce::String::fromUTF8 ("ASIO 공유 장치 · 출력과 같은 드라이버를 사용합니다. 독립 입력 장치는 위에서 선택하세요.")
                : juce::String::fromUTF8 ("출력과 별도로 선택하는 드라이버 입력입니다. 측정 마이크 선택은 아래에서 유지됩니다."), juce::dontSendNotification);
        else status.setText (juce::String::fromUTF8 ("입력 장치 오류: ") + ui::korean::text (lastError), juce::dontSendNotification);
        status.setTooltip (status.getText());
    }

private:
    bool blocked() const { return ! isEnabled() || (isBlocked != nullptr && isBlocked()); }
    bool sharedDriver() const
    {
        if (auto* type = manager.getCurrentDeviceTypeObject()) return ! type->hasSeparateInputsAndOutputs();
        return audio_device::usesAsio (manager);
    }

    void applyInputDevice()
    {
        if (refreshing || blocked() || sharedDriver()) { refreshFromDevice(); return; }
        const auto id = deviceCombo.getSelectedId();
        if (id < 1 || (id > 1 && ! juce::isPositiveAndBelow (id - 2, deviceNames.size()))) return;
        auto setup = manager.getAudioDeviceSetup();
        setup.inputDeviceName = id == 1 ? juce::String() : deviceNames[id - 2];
        setup.inputChannels.clear();
        setup.useDefaultInputChannels = id > 1;
        applySetup (setup);
    }

    void applyInputChannels()
    {
        if (refreshing || blocked()) { refreshFromDevice(); return; }
        auto setup = manager.getAudioDeviceSetup();
        if (sharedDriver()) setup.inputDeviceName = setup.outputDeviceName;
        setup.inputChannels.clear();
        for (int index = 0; index < (int) toggles.size(); ++index)
            setup.inputChannels.setBit (index, toggles[(size_t) index]->getToggleState());
        setup.useDefaultInputChannels = false;
        applySetup (setup);
    }

    void applySetup (const juce::AudioDeviceManager::AudioDeviceSetup& setup)
    {
        const auto previous = manager.getAudioDeviceSetup();
        lastError = manager.setAudioDeviceSetup (setup, true);
        if (lastError.isNotEmpty())
        {
            const auto restoreError = manager.setAudioDeviceSetup (previous, true);
            if (restoreError.isNotEmpty()) lastError += juce::String::fromUTF8 (" 이전 설정 복원 실패: ") + restoreError;
        }
        if (onChanged != nullptr) onChanged();
        refreshFromDevice();
    }

    void layoutChannels()
    {
        const auto width = juce::jmax (120, viewport.getWidth() - 16);
        const auto columns = width >= 640 ? 3 : (width >= 420 ? 2 : 1);
        const auto columnWidth = width / columns;
        for (int index = 0; index < (int) toggles.size(); ++index)
            toggles[(size_t) index]->setBounds ((index % columns) * columnWidth, (index / columns) * 24, columnWidth - 8, 24);
        channelList.setSize (width, juce::jmax (1, ((int) toggles.size() + columns - 1) / columns) * 24);
    }

    juce::AudioDeviceManager& manager;
    std::function<void()> onChanged;
    std::function<bool()> isBlocked;
    juce::Label title, status;
    juce::ComboBox deviceCombo;
    juce::Component channelList;
    juce::Viewport viewport;
    juce::StringArray deviceNames, cachedChannels;
    juce::String cachedType, lastError;
    std::vector<std::unique_ptr<juce::ToggleButton>> toggles;
    bool refreshing = false;
};

class OutputDeviceSelectorComponent final : public juce::Component
{
public:
    OutputDeviceSelectorComponent (juce::String titleText,
                                   juce::AudioDeviceManager& managerToUse,
                                   std::function<void()> onSettingsChangedToUse,
                                   std::function<bool()> settingsChangeBlockedToUse,
                                   bool canBeRemoved = false,
                                   std::function<void()> onRemoveRequestedToUse = {})
        : manager (managerToUse),
          onSettingsChanged (std::move (onSettingsChangedToUse)),
          settingsChangeBlocked (std::move (settingsChangeBlockedToUse)),
          onRemoveRequested (std::move (onRemoveRequestedToUse)),
          removable (canBeRemoved)
    {
        titleLabel.setText (std::move (titleText), juce::dontSendNotification);
        titleLabel.setColour (juce::Label::textColourId, textColour);
        titleLabel.setFont (juce::FontOptions (17.0f, juce::Font::bold));
        addAndMakeVisible (titleLabel);
        selectedDeviceLabel.setComponentID ("preferences-selected-output-identity");
        selectedDeviceLabel.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        selectedDeviceLabel.setColour (juce::Label::textColourId, textColour);
        addAndMakeVisible (selectedDeviceLabel);

        addAndMakeVisible (asioAttribution);
        asioAttribution.setVisible (ui::AsioAttributionComponent::preferredHeight > 0);

        typeLabel.setText (juce::String::fromUTF8("오디오 장치 유형"), juce::dontSendNotification);
        outputLabel.setText (juce::String::fromUTF8("출력"), juce::dontSendNotification);
        typeCombo.setComponentID ("audio-driver-type");
        outputCombo.setComponentID ("audio-output-device");
        channelLabel.setText (juce::String::fromUTF8("출력 채널"), juce::dontSendNotification);
        statusLabel.setColour (juce::Label::textColourId, textColour.withAlpha (0.72f));
        statusLabel.setFont (juce::FontOptions (16.0f));

        styleSmallLabel (typeLabel);
        styleSmallLabel (outputLabel);
        styleSmallLabel (channelLabel);

        addAndMakeVisible (typeLabel);
        addAndMakeVisible (typeCombo);
        addAndMakeVisible (outputLabel);
        addAndMakeVisible (outputCombo);
        addAndMakeVisible (channelLabel);
        addAndMakeVisible (channelViewport);
        addAndMakeVisible (statusLabel);

        channelViewport.setViewedComponent (&channelList, false);
        channelViewport.setScrollBarsShown (true, false);

        if (removable)
        {
            removeButton.setButtonText (juce::String::fromUTF8("연결 해제"));
            ui::styleDangerButton (removeButton);
            removeButton.onClick = [this]
            {
                if (settingsChangeBlocked != nullptr && settingsChangeBlocked())
                    return;
                if (onRemoveRequested != nullptr)
                    onRemoveRequested();
            };
            addAndMakeVisible (removeButton);
        }

        typeCombo.onChange = [this] { applySelectedDeviceType(); };
        outputCombo.onChange = [this] { applySelectedOutputDevice(); };

        refreshFromDevice (true);
    }

    void setCompactTitleTrailingInset (int inset) noexcept
    {
        compactTitleTrailingInset = juce::jmax (0, inset);
        resized();
    }

    static int attributionHeight (int width) noexcept
    {
        return ui::AsioAttributionComponent::preferredHeight > 0 ? (width >= 360 ? 80 : 96) : 0;
    }

    juce::String deviceName() const {return outputCombo.getText();}
    bool studioCompact=false;
    int getPreferredHeight (int width) const noexcept
    {
        return 324 + attributionHeight (width) + (width < 460 ? 44 : 0);
    }

    void paint (juce::Graphics& g) override
    {
        ui::StudioTheme::card(g,getLocalBounds(),{});
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        auto attributionArea = area.removeFromBottom (attributionHeight (getWidth()));
        asioAttribution.setBounds (attributionArea.removeFromLeft (juce::jmin (420, attributionArea.getWidth())));
        const auto compactTitle = getWidth() < 360;
        auto titleRow = area.removeFromTop (compactTitle ? 44 : 28);
        if (removable)
        {
            removeButton.setBounds (titleRow.removeFromRight (82).withTrimmedTop (1).withTrimmedBottom (1));
            titleRow.removeFromRight (8);
        }
        else if (compactTitle)
        {
            titleRow.removeFromRight (
                juce::jmin (compactTitleTrailingInset, titleRow.getWidth()));
        }
        titleLabel.setBounds (titleRow);
        area.removeFromTop (4);
        if(studioCompact)
        {
            for(auto* combo:{&typeCombo,&outputCombo})
                combo->setTextWhenNothingSelected(juce::String::fromUTF8("장치를 선택하세요"));
            selectedDeviceLabel.setBounds({});
            typeLabel.setBounds(area.removeFromTop(22));typeCombo.setBounds(area.removeFromTop(40));area.removeFromTop(8);
            outputLabel.setBounds(area.removeFromTop(22));outputCombo.setBounds(area.removeFromTop(40));
            channelLabel.setBounds({});channelViewport.setBounds({});statusLabel.setBounds({});
            return;
        }
        selectedDeviceLabel.setBounds (area.removeFromTop (32));
        area.removeFromTop (6);

        const auto stackedFields = getWidth() < 460;
        if (stackedFields) typeLabel.setBounds (area.removeFromTop (22));
        auto typeRow = area.removeFromTop (34);
        if (!stackedFields) typeLabel.setBounds (typeRow.removeFromLeft (140));
        typeCombo.setBounds (typeRow);
        area.removeFromTop (8);

        if (stackedFields) outputLabel.setBounds (area.removeFromTop (22));
        auto outputRow = area.removeFromTop (34);
        if (!stackedFields) outputLabel.setBounds (outputRow.removeFromLeft (140));
        outputCombo.setBounds (outputRow);
        area.removeFromTop (8);

        channelLabel.setBounds (area.removeFromTop (22));
        area.removeFromTop (4);
        statusLabel.setBounds (area.removeFromBottom (34));
        area.removeFromBottom (4);
        channelViewport.setBounds (area);
        layoutChannelToggles();
    }

    void setAuxTitle (int index, int sourceOffset)
    {
        titleLabel.setText (juce::String::fromUTF8 ("추가 출력 장치 ") + juce::String (index + 1)
                            + " - SPARC out " + juce::String (sourceOffset + 1) + "+", juce::dontSendNotification);
    }

    void refreshFromDevice (bool scanDevices = false)
    {
        if (ux_lab::isReviewMode())
        {
            selectedDeviceLabel.setText (juce::String::fromUTF8("출력 장치 미연결"), juce::dontSendNotification);
            statusLabel.setText (juce::String::fromUTF8("장치가 연결되지 않아 오디오를 재생할 수 없습니다."), juce::dontSendNotification);
            return;
        }
        const juce::ScopedValueSetter<bool> scopedRefresh (refreshing, true);

        refreshDeviceTypeCombo (scanDevices);
        refreshOutputDeviceCombo();
        refreshChannelToggles();
        updateStatusText();
    }

private:
    void refreshDeviceTypeCombo (bool scanDevices)
    {
        juce::StringArray nextNames;
        auto& types = manager.getAvailableDeviceTypes();
        const auto currentType = manager.getCurrentAudioDeviceType();
        auto selectedId = 0;

        for (auto* type : types)
        {
            if (type == nullptr)
                continue;

            if (scanDevices)
                type->scanForDevices();

            if (type->getDeviceNames (false).isEmpty())
                continue;

            nextNames.add (type->getTypeName());
            const auto comboId = nextNames.size();
            if (type->getTypeName() == currentType)
                selectedId = comboId;
        }

        if (typeNames != nextNames)
        {
            typeNames = std::move (nextNames);
            typeCombo.clear (juce::dontSendNotification);
            for (int index = 0; index < typeNames.size(); ++index)
                typeCombo.addItem (typeNames[index], index + 1);
        }
        typeCombo.setSelectedId (selectedId, juce::dontSendNotification);
    }

    void refreshOutputDeviceCombo()
    {
        juce::StringArray nextNames;
        auto selectedId = 1;
        auto setup = manager.getAudioDeviceSetup();
        auto currentOutputName = setup.outputDeviceName;
        if (currentOutputName.isEmpty())
            if (auto* device = manager.getCurrentAudioDevice())
                currentOutputName = device->getName();

        if (auto* type = manager.getCurrentDeviceTypeObject())
        {
            nextNames = type->getDeviceNames (false);

            for (int index = 0; index < nextNames.size(); ++index)
            {
                const auto comboId = index + 2;
                if (nextNames[index] == currentOutputName)
                    selectedId = comboId;
            }
        }
        if (outputNames != nextNames || outputCombo.getNumItems() == 0)
        {
            outputNames = std::move (nextNames);
            outputCombo.clear (juce::dontSendNotification);
            outputCombo.addItem (juce::String::fromUTF8("<< 없음 >>"), 1);
            for (int index = 0; index < outputNames.size(); ++index)
                outputCombo.addItem (outputNames[index], index + 2);
        }
        outputCombo.setSelectedId (selectedId, juce::dontSendNotification);
    }

    void refreshChannelToggles()
    {
        auto* device = manager.getCurrentAudioDevice();
        const auto channelNames = device != nullptr ? device->getOutputChannelNames() : juce::StringArray{};
        const auto activeChannels = device != nullptr ? device->getActiveOutputChannels() : juce::BigInteger{};
        if (cachedChannelNames == channelNames)
        {
            for (int index = 0; index < (int) channelToggles.size(); ++index)
                channelToggles[(size_t) index]->setToggleState (activeChannels[index], juce::dontSendNotification);
            return;
        }
        cachedChannelNames = channelNames;
        channelToggles.clear();

        for (int index = 0; index < channelNames.size(); ++index)
        {
            auto toggle = std::make_unique<juce::ToggleButton>();
            toggle->setButtonText (juce::String::fromUTF8("출력 채널 ") + juce::String (index + 1)
                                   + (channelNames[index].isNotEmpty() ? " - " + channelNames[index] : juce::String()));
            toggle->setColour (juce::ToggleButton::textColourId, textColour);
            toggle->setColour (juce::ToggleButton::tickColourId, ui::darkTickColour());
            toggle->setColour (juce::ToggleButton::tickDisabledColourId, textColour.withAlpha (0.28f));
            toggle->setToggleState (activeChannels[index], juce::dontSendNotification);
            toggle->onClick = [this] { applyChannelSelection(); };
            channelList.addAndMakeVisible (*toggle);
            channelToggles.push_back (std::move (toggle));
        }

        layoutChannelToggles();
    }

    void layoutChannelToggles()
    {
        const auto viewportWidth = juce::jmax (120, channelViewport.getWidth() - 16);
        const auto columns = viewportWidth >= 640 ? 3 : (viewportWidth >= 420 ? 2 : 1);
        const auto rowHeight = 24;
        const auto columnWidth = juce::jmax (120, viewportWidth / columns);

        for (int index = 0; index < (int) channelToggles.size(); ++index)
        {
            const auto column = index % columns;
            const auto row = index / columns;
            channelToggles[(size_t) index]->setBounds (column * columnWidth,
                                                       row * rowHeight,
                                                       columnWidth - 8,
                                                       rowHeight);
        }

        const auto rows = juce::jmax (1, ((int) channelToggles.size() + columns - 1) / columns);
        channelList.setSize (viewportWidth, juce::jmax (rowHeight, rows * rowHeight));
    }

    void applySelectedDeviceType()
    {
        if (refreshing || (settingsChangeBlocked != nullptr && settingsChangeBlocked()))
        {
            refreshFromDevice();
            return;
        }

        const auto index = typeCombo.getSelectedId() - 1;
        if (! juce::isPositiveAndBelow (index, typeNames.size()))
            return;

        const auto previousType = manager.getCurrentAudioDeviceType();
        const auto previous = manager.getAudioDeviceSetup();
        const auto targetType = typeNames[index];
        if (previousType == targetType) return;
        if (auto* type = manager.getCurrentDeviceTypeObject(); type != nullptr && type->hasSeparateInputsAndOutputs())
        {
            const auto found = std::find_if (rememberedInputs.begin(), rememberedInputs.end(),
                [&] (const auto& input) { return input.type == previousType; });
            const NativeInputSelection saved { previousType, previous.inputDeviceName,
                                               previous.inputChannels, previous.useDefaultInputChannels };
            if (found == rememberedInputs.end()) rememberedInputs.push_back (saved);
            else *found = saved;
        }

        // JUCE initially restores its remembered backend configuration. Clear
        // its unrelated default capture before accepting the output change;
        // only a previously observed explicit selection for this backend is
        // restored. Same-backend output edits never enter this path.
        manager.setCurrentAudioDeviceType (targetType, true);
        auto setup = manager.getAudioDeviceSetup();
        if (auto* type = manager.getCurrentDeviceTypeObject())
        {
            // A failed implicit input open can leave JUCE's setup empty. Retry
            // the intended output with the explicit capture policy below.
            if (setup.outputDeviceName.isEmpty())
            {
                const auto names = type->getDeviceNames (false);
                const auto defaultIndex = type->getDefaultDeviceIndex (false);
                if (juce::isPositiveAndBelow (defaultIndex, names.size()))
                {
                    setup.outputDeviceName = names[defaultIndex];
                    setup.useDefaultOutputChannels = true;
                    setup.sampleRate = previous.sampleRate;
                    setup.bufferSize = previous.bufferSize;
                }
            }
            if (type->hasSeparateInputsAndOutputs())
            {
                const auto found = std::find_if (rememberedInputs.begin(), rememberedInputs.end(),
                    [&] (const auto& input) { return input.type == targetType; });
                setup.inputDeviceName = found != rememberedInputs.end() ? found->name : juce::String();
                setup.inputChannels = found != rememberedInputs.end() ? found->channels : juce::BigInteger();
                setup.useDefaultInputChannels = found != rememberedInputs.end() && found->useDefaultChannels;
            }
        }
        if (!removable && audio_device::usesAsio (manager))
            audio_device::pairAsioOutputAndInput (setup, !setup.inputChannels.isZero());
        auto error = manager.setAudioDeviceSetup (setup, true);
        if (error.isNotEmpty())
        {
            manager.setCurrentAudioDeviceType (previousType, true);
            const auto restoreError = manager.setAudioDeviceSetup (previous, true);
            if (restoreError.isNotEmpty()) error += juce::String::fromUTF8 (" 이전 설정 복원 실패: ") + restoreError;
        }
        setStatusFromError (error);
        notifySettingsChanged();
        refreshFromDevice (true);
    }

    void applySelectedOutputDevice()
    {
        if (refreshing || (settingsChangeBlocked != nullptr && settingsChangeBlocked()))
        {
            refreshFromDevice();
            return;
        }

        const auto outputId = outputCombo.getSelectedId();
        auto setup = manager.getAudioDeviceSetup();

        if (outputId <= 1)
        {
            setup.outputDeviceName.clear();
            setup.outputChannels.clear();
            setup.useDefaultOutputChannels = false;
            if (audio_device::usesAsio (manager)) audio_device::pairAsioOutputAndInput (setup, false);
            applySetup (setup);
            notifySettingsChanged();
            refreshFromDevice();
            return;
        }

        const auto outputIndex = outputId - 2;
        if (! juce::isPositiveAndBelow (outputIndex, outputNames.size()))
            return;

        const auto sameDevice = setup.outputDeviceName == outputNames[outputIndex];
        setup.outputDeviceName = outputNames[outputIndex];
        setup.useDefaultOutputChannels = true;
        if (audio_device::usesAsio (manager))
        {
            audio_device::pairAsioOutputAndInput (setup, sameDevice);
            if (removable) setup.inputChannels.clear();
        }
        applySetup (setup);
        notifySettingsChanged();
        refreshFromDevice();
    }

    void applyChannelSelection()
    {
        if (refreshing || (settingsChangeBlocked != nullptr && settingsChangeBlocked()))
        {
            refreshFromDevice();
            return;
        }

        juce::BigInteger channels;
        for (int index = 0; index < (int) channelToggles.size(); ++index)
            channels.setBit (index, channelToggles[(size_t) index]->getToggleState());

        auto setup = manager.getAudioDeviceSetup();
        setup.outputChannels = channels;
        setup.useDefaultOutputChannels = false;
        applySetup (setup);
        notifySettingsChanged();
        refreshFromDevice();
    }

    void applySetup (const juce::AudioDeviceManager::AudioDeviceSetup& setup)
    {
        const auto previous = manager.getAudioDeviceSetup();
        auto error = manager.setAudioDeviceSetup (setup, true);
        if (error.isNotEmpty())
        {
            const auto restoreError = manager.setAudioDeviceSetup (previous, true);
            if (restoreError.isNotEmpty()) error += juce::String::fromUTF8(" 이전 설정 복원 실패: ") + restoreError;
        }
        setStatusFromError (error);
    }

    void updateStatusText()
    {
        auto* selectedDevice = manager.getCurrentAudioDevice();
        const auto selectedName = selectedDevice != nullptr ? selectedDevice->getName()
            : juce::String::fromUTF8("출력 장치 미연결");
        selectedDeviceLabel.setText (selectedName, juce::dontSendNotification);
        selectedDeviceLabel.setTooltip (selectedName);
        if (statusLabel.getText().startsWith (juce::String::fromUTF8("장치 오류:")))
            return;

        if (auto* device = selectedDevice; device != nullptr && device->getActiveOutputChannels().countNumberOfSetBits() > 0)
        {
            statusLabel.setText (juce::String::fromUTF8("연결됨: ") + device->getName()
                                     + " | " + juce::String (device->getActiveOutputChannels().countNumberOfSetBits())
                                     + juce::String::fromUTF8("개 출력 채널"),
                                 juce::dontSendNotification);
        }
        else
        {
            statusLabel.setText (juce::String::fromUTF8("작동 중인 출력 장치가 없습니다."), juce::dontSendNotification);
        }
    }

    void setStatusFromError (const juce::String& error)
    {
        if (error.isNotEmpty())
            statusLabel.setText (juce::String::fromUTF8("장치 오류: ") + ui::korean::text(error), juce::dontSendNotification);
        else
            statusLabel.setText ({}, juce::dontSendNotification);
    }

    void notifySettingsChanged()
    {
        if (onSettingsChanged != nullptr)
            onSettingsChanged();
    }

    juce::AudioDeviceManager& manager;
    std::function<void()> onSettingsChanged;
    std::function<bool()> settingsChangeBlocked;
    std::function<void()> onRemoveRequested;
    ui::AsioAttributionComponent asioAttribution;
    juce::Label titleLabel;
    juce::Label selectedDeviceLabel;
    juce::Label typeLabel;
    juce::ComboBox typeCombo;
    juce::Label outputLabel;
    juce::ComboBox outputCombo;
    juce::TextButton removeButton;
    juce::Label channelLabel;
    juce::Component channelList;
    juce::Viewport channelViewport;
    juce::Label statusLabel;
    juce::StringArray typeNames;
    juce::StringArray outputNames;
    juce::StringArray cachedChannelNames;
    std::vector<std::unique_ptr<juce::ToggleButton>> channelToggles;
    struct NativeInputSelection
    {
        juce::String type, name;
        juce::BigInteger channels;
        bool useDefaultChannels = false;
    };
    std::vector<NativeInputSelection> rememberedInputs;
    bool refreshing = false;
    bool removable = false;
    int compactTitleTrailingInset = 0;
};
AudioDevicePanelComponent::AudioDevicePanelComponent (AppStateStore& stateStore,
                                                      AudioEngine& engine,
                                                      LayoutMode mode)
    : appStateStore (stateStore),
      audioEngine (engine),
      measurementMic (engine.getMeasurementSession()),
      layoutMode (mode)
{
    measurementMic.isBlocked = [this] { return isDeviceEditingBlocked(); };
    measurementMic.onChanged = [this]
    {
        measurement_ui::notifyMicrophoneChanged (audioEngine.getMeasurementSession());
        requestPresentationRefresh();
    };
    inputSettingsCard.setComponentID ("preferences-input-card");
    addAndMakeVisible (inputSettingsCard);
    inputSettingsTitle.setText (juce::String::fromUTF8 ("음향 장치 · 입력"), juce::dontSendNotification);
    inputSettingsTitle.setFont (juce::FontOptions (17.0f, juce::Font::bold));
    inputSettingsTitle.setColour (juce::Label::textColourId, ui::textColour());
    inputSettingsCard.addAndMakeVisible (inputSettingsTitle);
    if (layoutMode == LayoutMode::options) inputSettingsCard.addAndMakeVisible (measurementMic);
    else addAndMakeVisible (measurementMic);
    inputSourceLabel.setText (juce::String::fromUTF8("재생 입력 방식"), juce::dontSendNotification);
    inputSourceLabel.setColour (juce::Label::textColourId, ui::textColour());
    inputSettingsCard.addAndMakeVisible (inputSourceLabel);

    inputSourceCombo.addItem ("SPARC Virtual AVR", 3);
    inputSourceCombo.addItem (juce::String::fromUTF8("물리 입력"), 1);
    inputSourceCombo.addItem (juce::String::fromUTF8("시스템 재생음 (WASAPI)"), 2);
    inputSourceCombo.addItem(juce::String::fromUTF8("파일 재생 · 5.1 / 7.1.4"),5);
    inputSourceCombo.onChange = [this]
    {
        if (isDeviceEditingBlocked()) { refreshInputSourceControls(); return; }
        refreshLoopbackDeviceList();
        applyInputSourceSelection();
    };
    inputSettingsCard.addAndMakeVisible (inputSourceCombo);

    loopbackDeviceLabel.setText (juce::String::fromUTF8("루프백 소스"), juce::dontSendNotification);
    loopbackDeviceLabel.setColour (juce::Label::textColourId, ui::textColour());
    inputSettingsCard.addAndMakeVisible (loopbackDeviceLabel);

    loopbackDeviceCombo.setComponentID("preferences-input-device");
    loopbackDeviceCombo.onChange = [this]
    {
        if (inputSourceCombo.getSelectedId()!=5) { applyInputSourceSelection(); return; }
        if (isDeviceEditingBlocked()) return;
        auto& player=audioEngine.fileInput();
        switch(loopbackDeviceCombo.getSelectedId())
        {
            case 1: player.seek(0); break;
            case 2: player.seek(std::max<int64_t>(0,player.position()-480000)); break;
            case 3: player.seek(player.position()+480000); break;
            case 4: player.stop(); break;
        }
        loopbackDeviceCombo.setSelectedId(0,juce::dontSendNotification);
    };
    inputSettingsCard.addAndMakeVisible (loopbackDeviceCombo);

    ui::styleSecondaryButton (refreshLoopbackDevicesButton);
    refreshLoopbackDevicesButton.onClick = [this]
    {
        if (isDeviceEditingBlocked()) return;
        if (audioEngine.getInputSourceMode()==ProcessorInputSourceMode::filePlayer)
        {
            playerChooser=std::make_unique<juce::FileChooser>(
                juce::String::fromUTF8("5.1 / 7.1.4 파일 또는 이름순 6+6 FLAC 두 개"),juce::File{},"*.wav;*.flac;*.mkv");
            using F=juce::FileBrowserComponent;
            playerChooser->launchAsync(F::openMode|F::canSelectFiles|F::canSelectMultipleItems,
                [safe=juce::Component::SafePointer<AudioDevicePanelComponent>(this)](const juce::FileChooser& chooser)
                {
                    if (!safe || safe->isDeviceEditingBlocked()
                        || safe->audioEngine.getInputSourceMode()!=ProcessorInputSourceMode::filePlayer) return;
                    auto files=chooser.getResults();
                    if(files.isEmpty() || files.size()>2) return;
                    if(files.size()==2 && files[1].getFileName().compareNatural(files[0].getFileName())<0)
                        files.swap(0,1);
                    safe->audioEngine.fileInput().open(files[0],files.size()==2?files[1]:juce::File{});
                });
            return;
        }
        if (audioEngine.isUsingVirtualAvrInput()) { audioEngine.connectVirtualAvrInput(); return; }
        refreshLoopbackDeviceList();
    };
    inputSettingsCard.addAndMakeVisible (refreshLoopbackDevicesButton);

    loopbackStatusLabel.setComponentID ("preferences-input-status");
    loopbackStatusLabel.setMultiLine (true);
    loopbackStatusLabel.setReadOnly (true);
    loopbackStatusLabel.setScrollbarsShown (true);
    loopbackStatusLabel.setFont (juce::FontOptions (15.f));
    loopbackStatusLabel.setIndents (2, 2);
    loopbackStatusLabel.setColour (juce::TextEditor::textColourId, ui::textColour().withAlpha (0.85f));
    loopbackStatusLabel.setColour (juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
    loopbackStatusLabel.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    loopbackStatusLabel.setColour (juce::TextEditor::focusedOutlineColourId, ui::borderColour());
    inputSettingsCard.addAndMakeVisible (loopbackStatusLabel);

    commonSampleRateLabel.setText (juce::String::fromUTF8("출력 샘플레이트 (고정)"), juce::dontSendNotification);
    commonSampleRateLabel.setColour (juce::Label::textColourId, ui::textColour());
    addAndMakeVisible (commonSampleRateLabel);

    commonSampleRateCombo.onChange = [this] { applyCommonOutputTimingSelection(); };
    addAndMakeVisible (commonSampleRateCombo);

    commonBufferSizeLabel.setText (juce::String::fromUTF8("출력 버퍼 크기"), juce::dontSendNotification);
    commonBufferSizeLabel.setColour (juce::Label::textColourId, ui::textColour());
    addAndMakeVisible (commonBufferSizeLabel);

    commonBufferSizeCombo.onChange = [this] { applyCommonOutputTimingSelection(); };
    commonBufferSizeCombo.setComponentID ("audio-output-buffer-size");
    commonBufferSizeCombo.setTooltip (juce::String::fromUTF8("출력 드라이버의 버퍼 크기를 고르세요. ASIO 제어판에서 바꾼 값은 드라이버가 다시 시작된 뒤 표시됩니다."));
    addAndMakeVisible (commonBufferSizeCombo);

    commonOutputTimingStatusLabel.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.72f));
    addAndMakeVisible (commonOutputTimingStatusLabel);
    addAndMakeVisible (reconnectDevicesButton);
    reconnectDevicesButton.setComponentID ("audio-reconnect-devices");
    reconnectDevicesButton.setTooltip (juce::String::fromUTF8("선택한 오디오 장치를 다시 찾고 연결한 뒤 루프백 입력을 다시 시작합니다. 설정과 필터는 유지합니다."));
    ui::styleSecondaryButton (reconnectDevicesButton);
    reconnectDevicesButton.onClick = [this]
    {
        if (isDeviceEditingBlocked()) return;
        if (audioEngine.requestDeviceRecovery())
            deviceRecoveryStatusLabel.setText (juce::String::fromUTF8("선택한 장치를 다시 연결하는 중…"), juce::dontSendNotification);
    };
    resetAudioDevicesButton.setComponentID ("audio-reset-settings");
    resetAudioDevicesButton.setTooltip (juce::String::fromUTF8("SPARC 오디오 연결과 장치 선택을 초기화합니다. 프로젝트, 채널 연결과 보정 필터는 유지합니다. 실행 전에 확인합니다."));
    ui::styleSecondaryButton (resetAudioDevicesButton);
    resetAudioDevicesButton.onClick = [this] { requestAudioDeviceReset(); };
    addAndMakeVisible (resetAudioDevicesButton);
    resetAudioDevicesButton.setVisible (layoutMode == LayoutMode::options);
    audioResetStatusLabel.setComponentID ("audio-reset-status");
    audioResetStatusLabel.setFont (juce::FontOptions (16.0f));
    audioResetStatusLabel.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.72f));
    audioResetStatusLabel.setJustificationType (juce::Justification::topLeft);
    audioResetStatusLabel.setText (juce::String::fromUTF8("프로젝트 자료, 채널 연결과 보정 필터를 유지하면서 오디오 장치 설정을 새로 시작합니다."), juce::dontSendNotification);
    addAndMakeVisible (audioResetStatusLabel);
    audioResetStatusLabel.setVisible (layoutMode == LayoutMode::options);
    addAndMakeVisible (deviceRecoveryStatusLabel);
    deviceRecoveryStatusLabel.setComponentID ("audio-recovery-status");
    deviceRecoveryStatusLabel.setFont (juce::FontOptions (16.0f));
    deviceRecoveryStatusLabel.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.72f));
    deviceRecoveryStatusLabel.setJustificationType (juce::Justification::topLeft);
    deviceRecoveryStatusLabel.setText (audioEngine.getDeviceRecoveryStatus(), juce::dontSendNotification);

    addOutputDeviceButton.setButtonText (juce::String::fromUTF8("+ 출력 장치 추가"));
    addOutputDeviceButton.setComponentID ("preferences-add-output-device");
    ui::styleSecondaryButton (addOutputDeviceButton);
    addOutputDeviceButton.setTooltip (juce::String::fromUTF8("출력 장치를 추가합니다. 출력 채널은 위쪽 장치의 다음 번호부터 연결됩니다."));
    addOutputDeviceButton.onClick = [this] { addAuxOutputDevice(); };
    addAndMakeVisible (addOutputDeviceButton);

    audioSelector = std::make_unique<OutputDeviceSelectorComponent> (juce::String::fromUTF8("음향 장치 · 출력"),
                                                                     audioEngine.getDeviceManager(),
                                                                     [this]
                                                                     {
                                                                         appStateStore.saveAudioDeviceStateXml (audioEngine.serialiseDeviceState());
                                                                         audioEngine.handleOutputDeviceConfigurationChanged();
                                                                         if (physicalInputChannels != nullptr)
                                                                             physicalInputChannels->refreshFromDevice();
                                                                         refreshInputSourceControls();
                                                                         refreshCommonOutputTimingControls();
                                                                     },
                                                                     [this] { return isDeviceEditingBlocked(); });
    physicalInputChannels = std::make_unique<PhysicalInputChannelsComponent> (
        audioEngine.getDeviceManager(),
        [this]
        {
            appStateStore.saveAudioDeviceStateXml (audioEngine.serialiseDeviceState());
            audioEngine.handleOutputDeviceConfigurationChanged();
            refreshInputSourceControls();
            requestPresentationRefresh();
        },
        [this] { return isDeviceEditingBlocked(); });
    physicalInputChannels->setComponentID ("preferences-physical-input-channels");
    if (layoutMode == LayoutMode::options)
        inputSettingsCard.addAndMakeVisible (*physicalInputChannels);
    else
        addAndMakeVisible (*physicalInputChannels);
    inputSettingsCard.setVisible (layoutMode == LayoutMode::options);
    audioSelector->setComponentID ("preferences-primary-output-card");
    audioSelector->setCompactTitleTrailingInset (108);
    inputSourceCombo.setComponentID ("preferences-input-source");

    addAndMakeVisible (*audioSelector);
    addAndMakeVisible (terminalPanel);
    terminalPanel.setVisible (false);
    const auto optionsLayout = layoutMode == LayoutMode::options;
    for (auto* component : { static_cast<juce::Component*> (&inputSourceLabel),
                             static_cast<juce::Component*> (&inputSourceCombo),
                             static_cast<juce::Component*> (&loopbackDeviceLabel),
                             static_cast<juce::Component*> (&loopbackDeviceCombo),
                             static_cast<juce::Component*> (&refreshLoopbackDevicesButton),
                             static_cast<juce::Component*> (&loopbackStatusLabel) })
        component->setVisible (optionsLayout);

    audioEngine.getDeviceManager().addChangeListener (this);
    audioEngine.addChangeListener (this);
    ui::applyThemeRecursively (*this);
    rebuildAuxOutputSelectors();
    refreshInputSourceControls();
    refreshLoopbackDeviceList();
    refreshCommonOutputTimingControls();
    refreshAuxOutputControls();
    refreshOutputSelectors();
    presentationReady = true;
    refreshEditingPolicy();
    updateActivity();
}

AudioDevicePanelComponent::~AudioDevicePanelComponent()
{
    audioResetConfirmationPending = false;
    delete audioResetConfirmation.getComponent();
    stopTimer();
    cancelPendingUpdate();
    audioEngine.removeChangeListener (this);
    audioEngine.getDeviceManager().removeChangeListener (this);
}

juce::String AudioDevicePanelComponent::inputSummary() const
{
    const auto device=loopbackDeviceCombo.isVisible()?loopbackDeviceCombo.getText():juce::String{};
    return inputSourceCombo.getText()+(device.isNotEmpty()?"  ·  "+device:juce::String{});
}
juce::String AudioDevicePanelComponent::outputSummary() const
{
    const auto device=audioSelector?audioSelector->deviceName():juce::String{};
    return device.isEmpty()?juce::String::fromUTF8("출력 장치 미연결"):device;
}

void AudioDevicePanelComponent::paint (juce::Graphics& g)
{
    if(!rightSettingsCard.isEmpty())
    {
        ui::StudioTheme::card(g,rightSettingsCard,{});
    }
    if(!addOutputCard.isEmpty())ui::StudioTheme::card(g,addOutputCard,juce::String::fromUTF8("추가 출력 장치"));
    if(layoutMode==LayoutMode::measurementSidebar)ui::paintCard(g,outputSettingsCard);
    else ui::StudioTheme::card(g,outputSettingsCard,juce::String::fromUTF8("샘플링 및 버퍼"));
}

void AudioDevicePanelComponent::resized()
{
    if (audioSelector != nullptr)
    {
        if (layoutMode == LayoutMode::measurementSidebar)
        {
            auto area = getLocalBounds();
            audioSelector->setBounds (area.removeFromTop (audioSelector->getPreferredHeight (getWidth())));
            if (physicalInputChannels)
                physicalInputChannels->setBounds(area.removeFromTop(physicalInputChannels->getPreferredHeight(getWidth())));
            measurementMic.setBounds (area.removeFromTop (measurement_ui::MeasurementMicrophoneSelector::preferredHeight));
            area.removeFromTop (14);
            for (int index = 0; index < (int) auxOutputSelectors.size(); ++index)
            {
                if (auto& selector = auxOutputSelectors[(size_t) index])
                    selector->setBounds (area.removeFromTop (selector->getPreferredHeight (getWidth())));
                area.removeFromTop (6);
                if (juce::isPositiveAndBelow (index, (int) auxOutputStatusLabels.size()))
                    auxOutputStatusLabels[(size_t) index]->setBounds (area.removeFromTop (42).reduced (4, 0));
                area.removeFromTop (14);
            }

            addOutputCard = area.removeFromTop (78);
            addOutputDeviceButton.setBounds (addOutputCard.reduced (18).withSizeKeepingCentre (juce::jmin (220, addOutputCard.getWidth() - 36), 36));
            area.removeFromTop (14);
            rightSettingsCard = {};
            outputSettingsCard = area;
            auto settings = outputSettingsCard.reduced (16);
            auto row = settings.removeFromTop (30);
            commonSampleRateLabel.setBounds (row.removeFromLeft (135));
            commonSampleRateCombo.setBounds (row);
            settings.removeFromTop (8);
            row = settings.removeFromTop (30);
            commonBufferSizeLabel.setBounds (row.removeFromLeft (135));
            commonBufferSizeCombo.setBounds (row);
            settings.removeFromTop (6);
            commonOutputTimingStatusLabel.setBounds (settings.removeFromTop (42));
            settings.removeFromTop (8);
            reconnectDevicesButton.setBounds (settings.removeFromTop (30));
            settings.removeFromTop (8);
            deviceRecoveryStatusLabel.setBounds (settings.removeFromTop (90));
            terminalPanel.setBounds ({});
            return;
        }

        const auto columns = preferences_layout::calculateOptionsColumns (getLocalBounds());
        rightSettingsCard = columns.source;
        auto outputColumn = columns.output;
        audioSelector->studioCompact=studioCompact;
        const bool paired=studioCompact&&auxOutputSelectors.empty()&&preferences_layout::usesSideBySideColumns(getWidth());
        const int inputHeight=rightSettingsCard.getWidth()<460?244:200;
        const int primaryHeight=200+audioSelector->attributionHeight(outputColumn.getWidth());
        auto primaryArea=outputColumn.removeFromTop(studioCompact?std::max(primaryHeight,paired?inputHeight:0)
                                                               :audioSelector->getPreferredHeight(outputColumn.getWidth()));
        audioSelector->setBounds(primaryArea);
        measurementMic.setVisible(false);
        if(studioCompact)
            for(auto* combo:{&commonSampleRateCombo,&commonBufferSizeCombo})
                combo->setTextWhenNothingSelected(juce::String::fromUTF8("장치를 선택하세요"));
        if(studioCompact)
        {
            outputColumn.removeFromTop(14);
            outputSettingsCard=outputColumn.removeFromTop(130);
        }


        outputColumn.removeFromTop (14);

        for (int index = 0; index < (int) auxOutputSelectors.size(); ++index)
        {
            auto cardArea = outputColumn.removeFromTop (auxOutputSelectors[(size_t) index]->getPreferredHeight (outputColumn.getWidth()));
            if (auto& selector = auxOutputSelectors[(size_t) index])
                selector->setBounds (cardArea);

            outputColumn.removeFromTop (6);
            auto statusArea = outputColumn.removeFromTop (42);
            if (juce::isPositiveAndBelow (index, (int) auxOutputStatusLabels.size()))
                auxOutputStatusLabels[(size_t) index]->setBounds (statusArea.reduced (4, 0));

            outputColumn.removeFromTop (14);
        }

        addOutputCard = paired ? rightSettingsCard.withY(outputSettingsCard.getY()).withHeight(outputSettingsCard.getHeight())
                               : outputColumn.removeFromTop (62);
        addOutputDeviceButton.setVisible (true);
        addOutputDeviceButton.setBounds(paired ? addOutputCard.reduced(20,0).withTrimmedTop(70).removeFromTop(40)
            : addOutputCard.reduced(16,12).removeFromRight(juce::jmin(198,addOutputCard.getWidth()/2)));

        outputColumn.removeFromTop (14);
        if(!studioCompact)outputSettingsCard = outputColumn.removeFromTop (492);
        if (! preferences_layout::usesSideBySideColumns (getWidth()))
            rightSettingsCard = { columns.output.getX(), (studioCompact?addOutputCard:outputSettingsCard).getBottom() + 18,
                                  columns.output.getWidth(), getInputSettingsHeight (columns.output.getWidth()) };
        else
            rightSettingsCard.setHeight (getInputSettingsHeight (rightSettingsCard.getWidth()));
        if(studioCompact)rightSettingsCard.setHeight(paired?primaryArea.getHeight():inputHeight);
        inputSettingsCard.setBounds (rightSettingsCard);
        auto inputArea = inputSettingsCard.getLocalBounds().reduced (16);
        inputSettingsTitle.setBounds (inputArea.removeFromTop (28));
        inputArea.removeFromTop (8);
        const auto stackedInput = inputSettingsCard.getWidth() < 460;
        if (stackedInput) inputSourceLabel.setBounds (inputArea.removeFromTop (22));
        auto row = inputArea.removeFromTop (40);
        if (! stackedInput) inputSourceLabel.setBounds (row.removeFromLeft (118));
        inputSourceCombo.setBounds (row);
        inputArea.removeFromTop (8);
        if (loopbackDeviceCombo.isVisible())
        {
            if (stackedInput) loopbackDeviceLabel.setBounds (inputArea.removeFromTop (22));
            row = inputArea.removeFromTop (40);
            if (! stackedInput) loopbackDeviceLabel.setBounds (row.removeFromLeft (118));
            refreshLoopbackDevicesButton.setBounds (row.removeFromRight (86));
            row.removeFromRight (8);
            loopbackDeviceCombo.setBounds (row);
            inputArea.removeFromTop (8);
        }
        else if (refreshLoopbackDevicesButton.isVisible())
        {
            refreshLoopbackDevicesButton.setBounds (inputArea.removeFromTop (40).removeFromLeft (240));
            inputArea.removeFromTop (8);
        }
        if(studioCompact)
        {
            measurementMic.setBounds({});
            if(physicalInputChannels)physicalInputChannels->setBounds({});
            loopbackStatusLabel.setBounds({});
        }
        else
        {
        const auto physicalHeight = physicalInputChannels != nullptr ? physicalInputChannels->getPreferredHeight (inputArea.getWidth()) : 0;
        if (physicalInputChannels != nullptr)
            physicalInputChannels->setBounds (physicalHeight > 0 ? inputArea.removeFromTop (physicalHeight) : juce::Rectangle<int>());
        if (physicalHeight > 0) inputArea.removeFromTop (8);
        loopbackStatusLabel.setBounds (inputArea.removeFromTop (112));
        inputArea.removeFromTop (12);
        measurementMic.setBounds({});
        }

        auto rightColumn=outputSettingsCard.reduced(16).withTrimmedTop(30);
        auto clock=rightColumn.removeFromTop(62);
        auto rate=clock.removeFromLeft(clock.getWidth()/2).reduced(4,0);
        commonSampleRateLabel.setBounds(rate.removeFromTop(24));commonSampleRateCombo.setBounds(rate);
        clock.reduce(4,0);commonBufferSizeLabel.setBounds(clock.removeFromTop(24));commonBufferSizeCombo.setBounds(clock);
        if(studioCompact)
        {
            commonOutputTimingStatusLabel.setBounds({});reconnectDevicesButton.setBounds({});deviceRecoveryStatusLabel.setBounds({});
            resetAudioDevicesButton.setBounds({});audioResetStatusLabel.setBounds({});terminalPanel.setBounds({});
            return;
        }

        rightColumn.removeFromTop (6);
        commonOutputTimingStatusLabel.setBounds (rightColumn.removeFromTop (42));
        rightColumn.removeFromTop (8);
        reconnectDevicesButton.setBounds (rightColumn.removeFromTop (40));
        rightColumn.removeFromTop (8);
        deviceRecoveryStatusLabel.setBounds (rightColumn.removeFromTop (60));
        rightColumn.removeFromTop (12);
        resetAudioDevicesButton.setBounds (rightColumn.removeFromTop (40));
        rightColumn.removeFromTop (8);
        audioResetStatusLabel.setBounds (rightColumn.removeFromTop (72));
        terminalPanel.setBounds ({});
    }

}

int AudioDevicePanelComponent::getInputSettingsHeight (int width) const
{
    const auto channelHeight = physicalInputChannels != nullptr
        ? physicalInputChannels->getPreferredHeight (juce::jmax (0, width - 32)) : 0;
    // Reserve the endpoint row even when automatic input is connected.
    return 32 + 28 + 8 + 34 + 8 + 34 + 8 + (width < 460 ? 44 : 0)
        + channelHeight + (channelHeight > 0 ? 8 : 0) + 112 + 16;
}

int AudioDevicePanelComponent::getPreferredHeight (int width) const
{
    const auto columns = preferences_layout::calculateOptionsColumns ({ 0, 0, width, 1 });
    const auto outputWidth = layoutMode == LayoutMode::measurementSidebar ? width : columns.output.getWidth();
    auto outputCardHeight = (audioSelector != nullptr ? audioSelector->getPreferredHeight (outputWidth) : 316)
                            + 14 + 62;
    for (const auto& selector : auxOutputSelectors)
        if (selector) outputCardHeight += selector->getPreferredHeight (outputWidth) + 6 + 42 + 14;
    if (layoutMode == LayoutMode::measurementSidebar)
        return outputCardHeight + (physicalInputChannels ? physicalInputChannels->getPreferredHeight(width) : 0)
            + measurement_ui::MeasurementMicrophoneSelector::preferredHeight + 14 + 300;
    if(studioCompact&&audioSelector)
    {
        if(auxOutputSelectors.empty()&&preferences_layout::usesSideBySideColumns(width))
            return std::max(columns.source.getWidth()<460?244:200,200+audioSelector->attributionHeight(outputWidth))+14+130;
        outputCardHeight+=144+200+audioSelector->attributionHeight(outputWidth)-audioSelector->getPreferredHeight(outputWidth);
        return preferences_layout::usesSideBySideColumns(width)?outputCardHeight:outputCardHeight+18+244;
    }
    outputCardHeight += 14 + 492;
    const auto inputHeight = getInputSettingsHeight (columns.source.getWidth());
    if (! preferences_layout::usesSideBySideColumns (width))
        return outputCardHeight + 18 + inputHeight;
    return juce::jmax (outputCardHeight, inputHeight);
}

void AudioDevicePanelComponent::setMeasurementCaptureActive (bool active)
{
    if (measurementCaptureActive == active) return;
    measurementCaptureActive = active;
    requestPresentationRefresh();
}

void AudioDevicePanelComponent::refreshEditingPolicy()
{
    const auto editingEnabled = ! isDeviceEditingBlocked();
    const auto loopbackEnabled = !audioEngine.isUsingVirtualAvrInput();
    reconnectDevicesButton.setEnabled (editingEnabled);
    resetAudioDevicesButton.setEnabled (! isDeviceEditingBlocked() && ! audioResetConfirmationPending
                                        && audioDeviceResetHandler != nullptr);
    measurementMic.setEnabled (editingEnabled);
    if (physicalInputChannels != nullptr) physicalInputChannels->setEnabled (editingEnabled);
    if (audioSelector != nullptr)
        audioSelector->setEnabled (editingEnabled);
    for (size_t index = 0; index < auxOutputSelectors.size(); ++index)
        if (auto& selector = auxOutputSelectors[index])
            selector->setEnabled (editingEnabled && audioEngine.isAuxOutputEnabled ((int) index));
    commonSampleRateCombo.setEnabled (false);
    commonBufferSizeCombo.setEnabled (editingEnabled && audioEngine.getDeviceManager().getCurrentAudioDevice() != nullptr);
    loopbackDeviceCombo.setEnabled (editingEnabled && loopbackEnabled);
    refreshLoopbackDevicesButton.setEnabled (editingEnabled && (loopbackEnabled || audioEngine.isUsingVirtualAvrInput()));
    for (auto* component : { static_cast<juce::Component*> (&inputSourceCombo),
                             static_cast<juce::Component*> (&addOutputDeviceButton) })
        component->setEnabled (editingEnabled);
    terminalPanel.setEnabled (true);
}

void AudioDevicePanelComponent::setPreferredHeightChangedCallback (std::function<void()> callback)
{
    preferredHeightChangedCallback = std::move (callback);
}

void AudioDevicePanelComponent::appendMeasurementLogLine (const juce::String& line)
{
    terminalPanel.appendExternalLine (line);
}

juce::String AudioDevicePanelComponent::getDebugReport() const
{
    const auto realtime = audioEngine.getRealtimeAudioDiagnostics();
    const auto sampleRate = juce::jmax (1.0, realtime.sampleRateHz);
    const auto loopback = audioEngine.getLoopbackCaptureDiagnostics();
    const char* transitionReason[] { "preserved primary history", "primary lifecycle reset",
                                     "primary channel width changed", "primary delay changed" };
    const auto reason = juce::jlimit (0, 3, realtime.lastTransportTransitionReason);
    juce::String report;
    report << "Snapshot: " << juce::Time::getCurrentTime().toISO8601 (true)
        << "\nDevice recovery: " << audioEngine.getDeviceRecoveryStatus() << "\nProgram source: " << (audioEngine.isUsingVirtualAvrInput() ? "SPARC Virtual AVR" : audioEngine.getInputSourceMode() == ProcessorInputSourceMode::wasapiSystemLoopback
        ? "WASAPI system loopback" : "physical input")
        << "\nLoopback endpoint ID: " << audioEngine.getLoopbackDeviceId()
        << "\nLoopback requested / running / priming / idle: " << (loopback.requested ? "yes" : "no")
        << " / " << (loopback.running ? "yes" : "no") << " / " << (loopback.priming ? "yes" : "no")
        << " / " << (loopback.idle ? "yes" : "no")
        << "\nLoopback status: " << buildLoopbackStatusText()
        << "\nLoopback target / buffer fill: " << juce::String (loopback.effectiveTargetLatencyMs, 2)
        << " / " << juce::String (loopback.bufferFillMs, 2) << " ms"
        << "\nLoopback underrun frames / events / resyncs: "
        << juce::String ((juce::int64) loopback.underrunFrames) << " / "
        << juce::String ((juce::int64) loopback.underrunEvents) << " / "
        << juce::String ((juce::int64) loopback.resyncCount)
        << "\nLoopback last error: " << loopback.lastError
        << "\nActive processor output channels: " << audioEngine.getActiveOutputChannelCount()
        << "\nCallback duration / budget ms: " << juce::String (realtime.callbackDurationMs, 3)
        << " / " << juce::String (realtime.callbackBudgetMs, 3)
        << "\nLatest callback late: " << (realtime.callbackLate ? "yes" : "no")
        << "\nCommon presentation / primary delay: "
        << juce::String (1000.0 * realtime.commonPresentationFrames / sampleRate, 2)
        << " / " << juce::String (1000.0 * realtime.primaryTransportDelayFrames / sampleRate, 2)
        << " ms; primary history reset / preserved revision: "
        << juce::String ((juce::int64) realtime.transportHistoryResets) << " / "
        << juce::String ((juce::int64) realtime.transportHistoryPreserves)
        << " | callback gap re-primes: "
        << juce::String ((juce::int64) realtime.transportCallbackEpochResets)
        << " (last callback clock "
        << (realtime.lastTransportCallbackEpochMs > 0
                ? juce::String ((juce::int64) realtime.lastTransportCallbackEpochMs) + " ms"
                : juce::String ("none")) << ")"
        << "\nLast transport change: "
        << (realtime.lastTransportChangeMs > 0
                ? juce::Time (realtime.lastTransportChangeMs).toISO8601 (true) : juce::String ("none"))
        << " | " << transitionReason[reason]
        << "\n  Primary block / driver latency: " << realtime.lastPrimaryBufferFrames
        << " / " << realtime.lastPrimaryDriverLatencyFrames << " frames"
        << " | largest including aux: " << realtime.lastLargestBufferFrames
        << " / " << realtime.lastLargestDriverLatencyFrames << " frames"
        << "\n  Common presentation: " << realtime.lastPresentationBeforeFrames
        << " -> " << realtime.lastPresentationAfterFrames
        << " frames | primary delay: " << realtime.lastPrimaryDelayBeforeFrames
        << " -> " << realtime.lastPrimaryDelayAfterFrames << " frames"
        << "\nSpatial warm-up / graph latency / VST latency: "
        << juce::String (1000.0 * realtime.spatialWarmupSamples / sampleRate, 2) << " / "
        << juce::String (1000.0 * realtime.spatialLatencySamples / sampleRate, 2) << " / "
        << juce::String (1000.0 * realtime.spatialPluginLatencySamples / sampleRate, 2) << " ms"
        << "\nLatest invalid input / output / protected output samples: " << realtime.nonFiniteInputSamples
        << " / " << realtime.nonFiniteOutputSamples << " / " << realtime.protectedOutputSamples
        << "\nLatest peak input / program / post-XTC / output dBFS: " << juce::String (realtime.inputPeakDb, 1)
        << " / " << juce::String (realtime.programBusPeakDb, 1) << " / " << juce::String (realtime.postXtcPeakDb, 1)
        << " / " << juce::String (realtime.renderedOutputPeakDb, 1);
    for (int index = 0; index < audioEngine.getAuxOutputDeviceCount(); ++index)
        report << "\n" << buildAuxOutputStatusText (index, audioEngine.getAuxOutputDeviceDiagnostics (index));
    return report;
}

void AudioDevicePanelComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &audioEngine.getDeviceManager())
    {
        appStateStore.saveAudioDeviceStateXml (audioEngine.serialiseDeviceState());
        audioEngine.handleOutputDeviceConfigurationChanged();
    }
    setMeasurementCaptureActive (audioEngine.getMeasurementSession().isMeasurementWorkflowBusy());
    requestPresentationRefresh();
}

void AudioDevicePanelComponent::requestPresentationRefresh()
{
    presentationPending = true;
    if (presentationReady && isShowing()) triggerAsyncUpdate();
}

void AudioDevicePanelComponent::updateActivity()
{
    if (! presentationReady) return;
    if (! isShowing()) { stopTimer(); return; }
    if (! isTimerRunning()) startTimerHz (2);
    requestPresentationRefresh();
}

void AudioDevicePanelComponent::handleAsyncUpdate()
{
    if (! isShowing() || ! presentationPending) return;
    presentationPending = false;
    refreshOutputSelectors();
    refreshInputSourceControls();
    const auto mode = audioEngine.getInputSourceMode();
    const auto endpointId = mode == ProcessorInputSourceMode::wasapiSystemLoopback
        ? audioEngine.getLoopbackDeviceId() : audioEngine.getPhysicalCaptureDeviceId();
    if (mode != ProcessorInputSourceMode::virtualAvr && mode!=ProcessorInputSourceMode::filePlayer
        && (listedInputMode != (int) mode || listedInputDeviceId != endpointId))
        refreshLoopbackDeviceList();
    refreshCommonOutputTimingControls();
    refreshAuxOutputControls();
    refreshEditingPolicy();
}

void AudioDevicePanelComponent::timerCallback()
{
    if (! isShowing()) { stopTimer(); return; }
    deviceRecoveryStatusLabel.setText (audioEngine.getDeviceRecoveryStatus(), juce::dontSendNotification);
    setMeasurementCaptureActive (audioEngine.getMeasurementSession().isMeasurementWorkflowBusy());
    refreshInputSourceControls();
    for (int index = 0; index < (int) auxOutputStatusLabels.size(); ++index)
        refreshAuxOutputPresentation (index);
}

void AudioDevicePanelComponent::refreshInputSourceControls()
{
    measurementMic.refresh();
    const auto mode = audioEngine.getInputSourceMode();
    const auto modeId = mode==ProcessorInputSourceMode::wasapiPhysicalInput?1:(int)mode+1;
    inputSourceCombo.setSelectedId (modeId, juce::dontSendNotification);
    const bool fileMode=mode==ProcessorInputSourceMode::filePlayer;
    inputSourceCombo.setTooltip (fileMode ? juce::String::fromUTF8("WAV · FLAC · MKV 오디오 / FFmpeg") : mode == ProcessorInputSourceMode::virtualAvr
        ? juce::String::fromUTF8("선택한 입력: SPARC Virtual AVR · Windows 오디오를 자동 입력으로 받습니다.")
        : mode == ProcessorInputSourceMode::wasapiSystemLoopback
            ? juce::String::fromUTF8("선택한 입력: 시스템 재생음 · WASAPI 루프백으로 아래 장치의 Windows 소리를 받습니다.")
            : juce::String::fromUTF8("선택한 입력: 물리 입력 · 선택한 오디오 장치의 입력 채널을 사용합니다."));

    const auto loopbackEnabled = mode != ProcessorInputSourceMode::virtualAvr && layoutMode==LayoutMode::options;
    loopbackDeviceLabel.setText(fileMode?juce::String::fromUTF8("파일 제어"):mode==ProcessorInputSourceMode::wasapiSystemLoopback?juce::String::fromUTF8("루프백 소스"):juce::String::fromUTF8("입력 장치"),juce::dontSendNotification);
    const bool visibilityChanged=loopbackDeviceCombo.isVisible()!=loopbackEnabled;
    loopbackDeviceLabel.setVisible(loopbackEnabled);loopbackDeviceCombo.setVisible(loopbackEnabled);
    loopbackDeviceLabel.setEnabled (loopbackEnabled);
    loopbackDeviceCombo.setEnabled (loopbackEnabled && ! isDeviceEditingBlocked());
    const auto avr=audioEngine.getVirtualAvrDiagnostics();
    const bool showAccess=layoutMode==LayoutMode::options&&audioEngine.isUsingVirtualAvrInput()&&!avr.connected;
    const bool accessChanged=refreshLoopbackDevicesButton.isVisible()!=(loopbackEnabled||showAccess);
    refreshLoopbackDevicesButton.setVisible(loopbackEnabled||showAccess);
    refreshLoopbackDevicesButton.setEnabled ((loopbackEnabled||(showAccess&&!avr.connecting))&&!isDeviceEditingBlocked());
    refreshLoopbackDevicesButton.setButtonText (audioEngine.isUsingVirtualAvrInput() ? (avr.connecting?juce::String::fromUTF8("연결 중..."):juce::String::fromUTF8("AVR 다시 연결")) : juce::String::fromUTF8("새로 고침"));
    refreshLoopbackDevicesButton.setTooltip (audioEngine.isUsingVirtualAvrInput()
        ? juce::String::fromUTF8("설치된 가상 AVR에 다시 연결합니다. 시험용 드라이버 파일과 안내는 아래 가상 AVR 설정에서 확인하세요.")
        : mode==ProcessorInputSourceMode::wasapiSystemLoopback ? juce::String::fromUTF8("루프백 소스 새로 고침") : juce::String::fromUTF8("입력 장치 새로 고침"));
    if(fileMode)
    {
        if(listedInputMode!=int(mode)) refreshLoopbackDeviceList();
        refreshLoopbackDevicesButton.setButtonText(juce::String::fromUTF8("열기"));
        refreshLoopbackDevicesButton.setTooltip(juce::String::fromUTF8("WAV / FLAC / MKV 또는 이름순 동기 FLAC 두 개"));
        loopbackDeviceCombo.setTextWhenNothingSelected(buildLoopbackStatusText());
    }
    const auto statusText = buildLoopbackStatusText();
    // Long driver errors must remain readable and selectable at narrow widths.
    // Avoid resetting a user's selection/scroll position on identical refreshes.
    if (loopbackStatusLabel.getText() != statusText)
        loopbackStatusLabel.setText (statusText, false);
    loopbackStatusLabel.setTooltip (statusText);
    if(visibilityChanged||accessChanged)resized();
}

void AudioDevicePanelComponent::refreshCommonOutputTimingControls()
{
    const juce::ScopedValueSetter<bool> scopedRefresh (refreshingCommonOutputTimingControls, true);
    const auto currentRate = audioEngine.getCurrentOutputSampleRate();
    const auto currentBufferSize = audioEngine.getCurrentOutputBufferSize();

    const auto nextRates = audioEngine.getAvailableOutputSampleRates();
    const auto rebuildRates = nextRates != commonSampleRates || commonSampleRateCombo.getNumItems() == 0;
    commonSampleRates = nextRates;
    if (rebuildRates) commonSampleRateCombo.clear (juce::dontSendNotification);
    int selectedSampleRateId = 0;
    for (int index = 0; index < (int) commonSampleRates.size(); ++index)
    {
        const auto comboId = index + 1;
        const auto rate = commonSampleRates[(size_t) index];
        if (rebuildRates) commonSampleRateCombo.addItem (juce::String (rate, 0) + " Hz", comboId);
        if (std::abs (rate - currentRate) < 1.0)
            selectedSampleRateId = comboId;
    }
    commonSampleRateCombo.setSelectedId (selectedSampleRateId, juce::dontSendNotification);

    auto nextBuffers = audioEngine.getAvailableOutputBufferSizes();
    if (currentBufferSize > 0
        && std::find (nextBuffers.begin(), nextBuffers.end(), currentBufferSize) == nextBuffers.end())
    {
        nextBuffers.push_back (currentBufferSize);
        std::sort (nextBuffers.begin(), nextBuffers.end());
    }
    const auto rebuildBuffers = nextBuffers != commonBufferSizes || displayedTimingRate != currentRate
        || commonBufferSizeCombo.getNumItems() == 0;
    commonBufferSizes = std::move (nextBuffers);
    displayedTimingRate = currentRate;
    if (rebuildBuffers) commonBufferSizeCombo.clear (juce::dontSendNotification);
    int selectedBufferSizeId = 0;
    for (int index = 0; index < (int) commonBufferSizes.size(); ++index)
    {
        const auto comboId = index + 1;
        const auto bufferSize = commonBufferSizes[(size_t) index];
        juce::String label = juce::String (bufferSize) + juce::String::fromUTF8(" 샘플");
        if (currentRate > 0.0)
            label << " (" << juce::String (1000.0 * (double) bufferSize / currentRate, 1) << " ms/block)";
        if (rebuildBuffers) commonBufferSizeCombo.addItem (label, comboId);
        if (bufferSize == currentBufferSize)
            selectedBufferSizeId = comboId;
    }
    commonBufferSizeCombo.setSelectedId (selectedBufferSizeId, juce::dontSendNotification);

    const auto hasDevice = audioEngine.getDeviceManager().getCurrentAudioDevice() != nullptr;
    const auto asio = audioEngine.getDeviceManager().getCurrentAudioDeviceType().equalsIgnoreCase ("ASIO");
    commonBufferSizeLabel.setText (asio ? juce::String::fromUTF8("ASIO 버퍼 크기") : juce::String::fromUTF8("출력 버퍼 크기"), juce::dontSendNotification);
    commonSampleRateCombo.setEnabled (false);
    commonBufferSizeCombo.setEnabled (hasDevice && ! isDeviceEditingBlocked());
    const auto rateIsRequired = std::isfinite (currentRate) && std::abs (currentRate - 48000.0) < 1.0;
    commonOutputTimingStatusLabel.setText (hasDevice
                                               ? (rateIsRequired
                                                      ? (audioEngine.getCommonOutputPresentationMs() > 0.0
                                                          ? juce::String::fromUTF8("48000 Hz | 예상 공통 출력 지연: ")
                                                            + juce::String (audioEngine.getCommonOutputPresentationMs(), 1)
                                                            + juce::String::fromUTF8(" ms (DSP 처리 전). 서로 다른 장치의 타이밍은 추정값입니다.")
                                                          : juce::String (juce::String::fromUTF8("48000 Hz | 단일 출력이며 추가 동기화 버퍼는 없습니다.")))
                                                      : juce::String::fromUTF8("SPARC DSP에는 48000 Hz가 필요합니다. 선택 장치를 재설정 중이거나 지원하지 않는 장치입니다."))
                                               : juce::String::fromUTF8("48000 Hz를 지원하는 출력 장치를 선택하세요."),
                                           juce::dontSendNotification);
}

void AudioDevicePanelComponent::refreshAuxOutputControls()
{
    if ((int) auxOutputSelectors.size() != audioEngine.getAuxOutputDeviceCount())
        rebuildAuxOutputSelectors();

    for (int index = 0; index < (int) auxOutputSelectors.size(); ++index)
    {
        if (auto& selector = auxOutputSelectors[(size_t) index])
        {
            selector->setEnabled (! isDeviceEditingBlocked() && audioEngine.isAuxOutputEnabled (index));
            selector->setVisible (true);
        }

        if (juce::isPositiveAndBelow (index, (int) auxOutputStatusLabels.size()))
        {
            auxOutputStatusLabels[(size_t) index]->setVisible (true);
            refreshAuxOutputPresentation (index);
        }
    }

    addOutputDeviceButton.setVisible (true);
    // The owner includes sibling cards in its content height. A device panel
    // must never resize that owner to just its own preferred height.
    if (auxLayoutPending)
    {
        auxLayoutPending = false;
        if (preferredHeightChangedCallback != nullptr) preferredHeightChangedCallback();
        resized();
        repaint();
    }
}

void AudioDevicePanelComponent::refreshLoopbackDeviceList()
{
    if (ux_lab::isReviewMode()) {loopbackDeviceCombo.setTextWhenNothingSelected(juce::String::fromUTF8("장치 미연결"));return;}
    if(inputSourceCombo.getSelectedId()==5)
    {
        loopbackDeviceCombo.clear(juce::dontSendNotification);
        listedInputMode=int(ProcessorInputSourceMode::filePlayer);
        loopbackDeviceCombo.addItem(juce::String::fromUTF8("처음부터 재생"),1);
        loopbackDeviceCombo.addItem(juce::String::fromUTF8("10초 뒤로"),2);
        loopbackDeviceCombo.addItem(juce::String::fromUTF8("10초 앞으로"),3);
        loopbackDeviceCombo.addItem(juce::String::fromUTF8("정지"),4);
        return;
    }
    loopbackDeviceCombo.setTextWhenNothingSelected({});
    const bool physical=inputSourceCombo.getSelectedId()==1;
    const auto selectedId=physical?audioEngine.getPhysicalCaptureDeviceId():audioEngine.getLoopbackDeviceId();
    listedInputMode = (int) audioEngine.getInputSourceMode();
    listedInputDeviceId = selectedId;
    loopbackDevices=physical?AudioEngine::getAvailablePhysicalCaptureDevices():AudioEngine::getAvailableSystemLoopbackDevices();

    loopbackDeviceCombo.clear (juce::dontSendNotification);

    constexpr int primaryInputId=10000;
    if(physical)loopbackDeviceCombo.addItem (audio_device::usesAsio (audioEngine.getDeviceManager())
        ? juce::String::fromUTF8 ("ASIO 공유 장치 입력") : juce::String::fromUTF8 ("기본 오디오 장치 입력"), primaryInputId);
    int selectedComboId=physical&&audioEngine.getInputSourceMode()!=ProcessorInputSourceMode::wasapiPhysicalInput?primaryInputId:0;
    for (size_t index = 0; index < loopbackDevices.size(); ++index)
    {
        const auto& device = loopbackDevices[index];
        const auto comboId = (int) index + 1;
        auto label = device.name;
        if (device.isDefault)
            label << juce::String::fromUTF8(" (기본값)");
        loopbackDeviceCombo.addItem (label, comboId);
        if (device.id == selectedId && (!physical||audioEngine.getInputSourceMode()==ProcessorInputSourceMode::wasapiPhysicalInput))
            selectedComboId = comboId;
    }

    if(selectedComboId==0&&selectedId.isNotEmpty())
    {loopbackDevices.push_back({selectedId,juce::String::fromUTF8("저장된 소스 사용 불가"),false});selectedComboId=(int)loopbackDevices.size();loopbackDeviceCombo.addItem(juce::String::fromUTF8("저장된 소스 사용 불가"),selectedComboId);}
    const auto defaultLabel = physical ? juce::String::fromUTF8("Windows 기본 입력")
                                       : juce::String::fromUTF8("Windows 기본 재생 장치");
    loopbackDevices.push_back({{}, defaultLabel, true});
    const auto followDefaultId = (int) loopbackDevices.size();
    loopbackDeviceCombo.addItem(defaultLabel, followDefaultId);
    if (selectedComboId == 0)
        selectedComboId = followDefaultId;

    loopbackDeviceCombo.setSelectedId (selectedComboId, juce::dontSendNotification);
}

void AudioDevicePanelComponent::applyInputSourceSelection()
{
    if (isDeviceEditingBlocked())
    {
        refreshInputSourceControls();
        return;
    }

    auto mode = inputSourceCombo.getSelectedId()==5 ? ProcessorInputSourceMode::filePlayer : (ProcessorInputSourceMode) juce::jlimit (0, 2, inputSourceCombo.getSelectedId() - 1);
    if(mode==ProcessorInputSourceMode::physicalInput&&loopbackDeviceCombo.getSelectedId()!=10000)mode=ProcessorInputSourceMode::wasapiPhysicalInput;

    juce::String deviceId;
    const auto loopbackIndex = loopbackDeviceCombo.getSelectedId() - 1;
    if (juce::isPositiveAndBelow (loopbackIndex, (int) loopbackDevices.size()))
        deviceId = loopbackDevices[(size_t) loopbackIndex].id;

    audioEngine.setInputSourceMode (mode, deviceId,mode==ProcessorInputSourceMode::virtualAvr);
    listedInputMode = (int) audioEngine.getInputSourceMode();
    listedInputDeviceId = mode == ProcessorInputSourceMode::wasapiSystemLoopback
        ? audioEngine.getLoopbackDeviceId() : audioEngine.getPhysicalCaptureDeviceId();
    saveInputSourceState();
    refreshInputSourceControls();
    requestPresentationRefresh();
}

void AudioDevicePanelComponent::applyCommonOutputTimingSelection()
{
    if (refreshingCommonOutputTimingControls || isDeviceEditingBlocked())
    {
        refreshCommonOutputTimingControls();
        return;
    }

    const auto bufferSizeIndex = commonBufferSizeCombo.getSelectedId() - 1;
    if (! juce::isPositiveAndBelow (bufferSizeIndex, (int) commonBufferSizes.size()))
    {
        return;
    }

    constexpr auto sampleRate = 48000.0;
    const auto bufferSize = commonBufferSizes[(size_t) bufferSizeIndex];
    juce::String error;
    if (! audioEngine.applyCommonOutputDeviceTiming (sampleRate, bufferSize, error))
    {
        refreshCommonOutputTimingControls();
        commonOutputTimingStatusLabel.setText (juce::String::fromUTF8("공통 타이밍 오류: ") + error, juce::dontSendNotification);
        return;
    }

    appStateStore.saveAudioDeviceStateXml (audioEngine.serialiseDeviceState());
    appStateStore.saveAuxOutputDeviceStateXmls (audioEngine.serialiseAuxOutputDeviceStates());
    refreshCommonOutputTimingControls();
    refreshAuxOutputControls();
}

void AudioDevicePanelComponent::addAuxOutputDevice()
{
    if (isDeviceEditingBlocked())
        return;
    audioEngine.addAuxOutputDevice();
    saveAuxOutputState();
    rebuildAuxOutputSelectors();
    refreshAuxOutputControls();
}

void AudioDevicePanelComponent::removeAuxOutputDevice (int index)
{
    if (isDeviceEditingBlocked())
        return;
    audioEngine.removeAuxOutputDevice (index);
    saveAuxOutputState();
    rebuildAuxOutputSelectors();
    refreshAuxOutputControls();
}

void AudioDevicePanelComponent::saveInputSourceState() const
{
    auto state = appStateStore.loadMainViewState();
    state.processorInputSourceModeIndex = (int) audioEngine.getInputSourceMode();
    state.processorLoopbackDeviceId = audioEngine.getLoopbackDeviceId();
    state.processorPhysicalCaptureDeviceId=audioEngine.getPhysicalCaptureDeviceId();
    appStateStore.saveMainViewState (state);
}

void AudioDevicePanelComponent::saveAuxOutputState() const
{
    auto state = appStateStore.loadMainViewState();
    state.auxOutputDeviceCount = audioEngine.getAuxOutputDeviceCount();
    state.auxOutputEnabled = state.auxOutputDeviceCount > 0;
    appStateStore.saveMainViewState (state);
    appStateStore.saveAuxOutputDeviceStateXmls (audioEngine.serialiseAuxOutputDeviceStates());
}

juce::String AudioDevicePanelComponent::buildLoopbackStatusText() const
{
    if(audioEngine.getInputSourceMode()==ProcessorInputSourceMode::filePlayer)
    {
        const auto& player=audioEngine.fileInput();
        using State=BuiltinMultichannelPlayer::State;
        switch(player.state())
        {
            case State::idle: return juce::String::fromUTF8("파일 열기 대기");
            case State::failed: return juce::String::fromUTF8("형식 또는 FFmpeg 확인");
            case State::buffering: return juce::String::fromUTF8("버퍼 준비 중");
            case State::loading: return juce::String::fromUTF8("읽는 중");
            case State::ended: return juce::String::fromUTF8("재생 완료");
            case State::playing: return juce::String(player.channels())+"ch · "+juce::String(int(player.position()/48000))+" s";
        }
    }
    if (ux_lab::isReviewMode())
        return juce::String::fromUTF8("장치가 연결되지 않았습니다.\n선택한 입력 방식: ")
            + inputSourceCombo.getText()
            + juce::String::fromUTF8("\n실제 입력 신호와 출력 재생은 확인되지 않았습니다.");
    if (audioEngine.isUsingVirtualAvrInput())
    {
        const auto d = audioEngine.getVirtualAvrDiagnostics();
        auto message = ui::korean::text (juce::String (d.message));
        // Display-only translations retain OS codes and original technical detail.
        const std::pair<const char*, const char*> inputPhrases[] {
            { "SPARC input unavailable (Windows ", "SPARC 입력 사용 불가 (Windows " },
            { "Waiting for the device; reconnecting automatically.", "장치를 기다리며 자동으로 다시 연결합니다." },
            { "Choose Set up automatic input access once. Later connections need no administrator prompt.", "‘AVR 다시 연결’을 한 번 실행하세요. 이후 연결에는 관리자 확인이 필요하지 않습니다." },
            { "Connecting to SPARC Virtual AVR...", "SPARC Virtual AVR에 연결 중..." },
            { "Waiting for Windows input authorization...", "Windows 입력 접근 승인을 기다리는 중..." },
            { "Connected; waiting for audio from Windows.", "연결됨. Windows의 오디오 신호를 기다리는 중입니다." },
            { "SPARC input stopped: ", "SPARC 입력 중지: " },
            { "Input stalled; stale decoder state discarded. Waiting for a fresh segment.", "입력이 멈춰 이전 디코더 상태를 비웠습니다. 새 신호를 기다립니다." }
        };
        for (const auto& phrase : inputPhrases)
            message = message.replace (juce::String (phrase.first), juce::String::fromUTF8 (phrase.second));
        const auto state = d.renderBlocked ? juce::String::fromUTF8("자동 입력 차단됨")
            : d.connected ? juce::String::fromUTF8("자동 입력 연결됨")
            : d.connecting ? juce::String::fromUTF8("자동 입력 연결 중")
                           : juce::String::fromUTF8("자동 입력 미연결");
        if (!d.connected && !d.connecting)
            message = juce::String::fromUTF8 ("장치 및 접근 권한을 확인하세요. 아래 가상 AVR 설정에서 시험 드라이버 안내를 열 수 있습니다.") + "\n" + message;
        return state + "\n" + message + "\n" + juce::String (d.channels) + juce::String::fromUTF8("개 디코딩 채널 | 버퍼 ") + juce::String (d.bufferMs, 1)
            + juce::String::fromUTF8(" ms | 패킷 ") + juce::String ((juce::int64) d.packets) + juce::String::fromUTF8(" | 재설정 ") + juce::String ((juce::int64) d.resets)
            + juce::String::fromUTF8(" | 부족/초과 ") + juce::String ((juce::int64) d.underruns) + "/" + juce::String ((juce::int64) d.overruns)
            + juce::String::fromUTF8("\n마지막 입력: ") + juce::String(d.format.carrier_rate) + juce::String::fromUTF8(" Hz 전송 / ") + juce::String(d.format.content_rate) + juce::String::fromUTF8(" Hz 콘텐츠")
            + juce::String::fromUTF8(" | 형식 0x") + juce::String::toHexString((juce::int64)d.format.subformat.data1)
            + juce::String::fromUTF8(" | 세대 ") + juce::String((juce::int64)d.generation) + juce::String::fromUTF8(" | 드라이버 누락 ") + juce::String((juce::int64)d.driverDrops)
            + juce::String::fromUTF8(" | 클록 ") + juce::String((d.readRatio-1)*1.e6,1) + " ppm";
    }
    if (audioEngine.getInputSourceMode() == ProcessorInputSourceMode::physicalInput)
    {
        auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice();
        if (device == nullptr)
            return juce::String::fromUTF8("물리 입력 미연결: 기본 오디오 장치를 선택하세요.");
        const auto setup = audioEngine.getDeviceManager().getAudioDeviceSetup();
        if (setup.inputDeviceName.isEmpty())
            return juce::String::fromUTF8("드라이버 입력 장치를 선택하세요.");
        const auto channels = device->getActiveInputChannels().countNumberOfSetBits();
        return juce::String::fromUTF8("선택한 입력 장치: ") + setup.inputDeviceName
            + (audio_device::usesAsio (audioEngine.getDeviceManager()) ? " (ASIO)" : juce::String())
            + "\n" + (channels > 0 ? juce::String(channels) + juce::String::fromUTF8("개 물리 입력 채널 켜짐. 신호 수신 여부는 입력 미터에서 확인하세요.")
                                  : juce::String::fromUTF8("켜진 물리 입력 채널 없음. 장치의 입력 채널을 선택하세요."));
    }

    const auto diagnostics = audioEngine.getLoopbackCaptureDiagnostics();
    if (! diagnostics.supported)
        return juce::String::fromUTF8("WASAPI 시스템 루프백은 Windows에서만 사용할 수 있습니다.");

    if (diagnostics.lastError.isNotEmpty())
        return juce::String::fromUTF8("입력 오류: ") + diagnostics.lastError;

    if (! diagnostics.running)
        return juce::String::fromUTF8("Windows 입력 시작 중 또는 장치 대기 중. 입력·출력 모두 48 kHz여야 합니다.");

    juce::String warning;
    if (auto* outputDevice = audioEngine.getDeviceManager().getCurrentAudioDevice())
    {
        if (audioEngine.getInputSourceMode()==ProcessorInputSourceMode::wasapiSystemLoopback&&diagnostics.deviceName.isNotEmpty()
            && outputDevice->getName().equalsIgnoreCase (diagnostics.deviceName))
        {
            warning = juce::String::fromUTF8("경고: 루프백 소스와 활성 출력 장치가 같습니다. 피드백·이중 처리가 발생할 수 있습니다. ");
        }
    }

    return warning
         + (audioEngine.isUsingPhysicalInput()?juce::String::fromUTF8("물리 입력 사용 중: "):juce::String::fromUTF8("루프백 사용 중: ")) + diagnostics.deviceName
         + " | " + juce::String (diagnostics.sampleRate, 0) + " Hz"
         + " | " + juce::String (diagnostics.sourceChannels) + " ch"
         + juce::String::fromUTF8(" | 버퍼 ") + juce::String (diagnostics.bufferFillMs, 1) + " ms"
         + juce::String::fromUTF8(" | 읽기 비율 ") + juce::String (diagnostics.readRatio, 6)
         + juce::String::fromUTF8(" | 부족 프레임 ") + juce::String ((juce::int64) diagnostics.underrunFrames)
         + juce::String::fromUTF8(" | 재동기화 ") + juce::String ((juce::int64) diagnostics.resyncCount);
}

void AudioDevicePanelComponent::refreshAuxOutputPresentation (int index)
{
    const auto diagnostics = audioEngine.getAuxOutputDeviceDiagnostics (index);
    auxOutputSelectors[(size_t) index]->setAuxTitle (index, diagnostics.sourceChannelOffset);
    auxOutputStatusLabels[(size_t) index]->setText (buildAuxOutputStatusText (index, diagnostics), juce::dontSendNotification);
}

juce::String AudioDevicePanelComponent::buildAuxOutputStatusText (int index, const AuxOutputDeviceDiagnostics& diagnostics) const
{
    if (! diagnostics.enabled)
        return juce::String::fromUTF8("추가 출력 ") + juce::String (index + 1) + juce::String::fromUTF8(": 사용하지 않음");

    if (! diagnostics.running)
        return juce::String::fromUTF8("추가 출력 ") + juce::String (index + 1) + juce::String::fromUTF8(": 켜져 있지만 작동 중인 장치가 없습니다.");

    if (diagnostics.sampleRateMismatch)
        return juce::String::fromUTF8("추가 출력 ") + juce::String (index + 1) + juce::String::fromUTF8(": 음소거됨. 기본 장치는 ") + juce::String (diagnostics.primarySampleRate, 0)
             + juce::String::fromUTF8(" Hz, 추가 장치는 ") + juce::String (diagnostics.deviceSampleRate, 0)
             + juce::String::fromUTF8(" Hz입니다. 추가 출력은 공통 출력 타이밍을 따릅니다.");

    if (! diagnostics.transportTimingReady)
        return juce::String::fromUTF8("추가 출력 ") + juce::String (index + 1)
             + juce::String::fromUTF8(": 공통 타이밍이 준비되지 않았거나 버퍼 용량을 넘어 음소거했습니다.");

    const auto sourceStart = diagnostics.sourceChannelOffset + 1;
    const auto sourceEnd = diagnostics.sourceChannelOffset + juce::jmax (diagnostics.sourceChannels, diagnostics.deviceChannels);

    return juce::String::fromUTF8("추가 출력 ") + juce::String (index + 1) + juce::String::fromUTF8(" 사용 중: ") + diagnostics.deviceName
         + juce::String::fromUTF8(" | SPARC 출력 ") + juce::String (sourceStart) + "-" + juce::String (sourceEnd)
         + juce::String::fromUTF8(" → 추가 출력 1-") + juce::String (diagnostics.deviceChannels)
         + " | " + juce::String (diagnostics.deviceSampleRate, 0) + " Hz"
         + juce::String::fromUTF8(" | 예상 공통 출력 ") + juce::String (diagnostics.commonPresentationMs, 1) + " ms"
         + juce::String::fromUTF8(" | 블록 ") + juce::String (diagnostics.deviceBlockSize) + juce::String::fromUTF8(" 샘플")
         + juce::String::fromUTF8(" | 정렬 오차 ") + juce::String (diagnostics.alignmentErrorMs, 2) + " ms"
         + juce::String::fromUTF8(" | 대기 ") + juce::String (diagnostics.bufferFillMs, 1) + " ms"
         + juce::String::fromUTF8(" | 읽기 비율 ") + juce::String (diagnostics.readRatio, 6)
         + juce::String::fromUTF8(" | 부족 프레임 ") + juce::String ((juce::int64) diagnostics.underrunFrames)
         + juce::String::fromUTF8(" | 초과 프레임 ") + juce::String ((juce::int64) diagnostics.overrunFrames)
         + juce::String::fromUTF8(" | 재동기화 ") + juce::String ((juce::int64) diagnostics.resyncCount);
}

void AudioDevicePanelComponent::refreshOutputSelectors()
{
    if (audioSelector != nullptr)
    {
        audioSelector->refreshFromDevice();
        if (physicalInputChannels != nullptr) physicalInputChannels->refreshFromDevice();
        const auto physicalInputCount = physicalInputChannels != nullptr ? physicalInputChannels->getPhysicalInputCount() : 0;
        if (displayedPhysicalInputCount != physicalInputCount)
        {
            // Construction has no previous layout to invalidate. Its initial
            // bounds already use the current selector's preferred height.
            if (displayedPhysicalInputCount >= 0) auxLayoutPending = true;
            displayedPhysicalInputCount = physicalInputCount;
        }
    }

    for (auto& selector : auxOutputSelectors)
    {
        if (selector != nullptr)
        {
            selector->refreshFromDevice();
        }
    }
}

void AudioDevicePanelComponent::setTerminalCommandHandler (std::function<juce::String (const juce::String&)> handler)
{
    terminalPanel.setCommandHandler (std::move (handler));
}

void AudioDevicePanelComponent::setAudioDeviceResetHandler (std::function<juce::String()> handler)
{
    audioDeviceResetHandler = std::move (handler);
    refreshEditingPolicy();
}

void AudioDevicePanelComponent::requestAudioDeviceReset()
{
    if (audioResetConfirmationPending || isDeviceEditingBlocked()
        || layoutMode != LayoutMode::options || audioDeviceResetHandler == nullptr)
        return;

    audioResetConfirmationPending = true;
    refreshEditingPolicy();
    const juce::Component::SafePointer<AudioDevicePanelComponent> safe (this);
    audioResetConfirmation = ui::StudioModal::confirm (*this,
        juce::MessageBoxOptions().withIconType (juce::MessageBoxIconType::WarningIcon)
            .withTitle (juce::String::fromUTF8("SPARC 오디오 설정을 초기화할까요?"))
            .withMessage (audio_device_reset::confirmationMessage())
            .withButton (juce::String::fromUTF8("오디오 설정 초기화")).withButton (juce::String::fromUTF8("취소"))
            .withAssociatedComponent (this),
        [safe] (int choice)
        {
            if (safe != nullptr) safe->finishAudioDeviceResetConfirmation (choice);
        });
}

void AudioDevicePanelComponent::finishAudioDeviceResetConfirmation (int choice)
{
    if (! audioResetConfirmationPending) return;
    audioResetConfirmationPending = false;
    refreshEditingPolicy();
    if (choice != 1) return;

    // Recheck after the asynchronous dialog: capture can start while it is open.
    if (isDeviceEditingBlocked())
    {
        audioResetStatusLabel.setText (juce::String::fromUTF8("오디오 초기화 미실행: 측정이 진행 중입니다."), juce::dontSendNotification);
        return;
    }
    if (audioDeviceResetHandler == nullptr)
    {
        audioResetStatusLabel.setText (juce::String::fromUTF8("오디오 초기화를 사용할 수 없습니다. 설정은 유지됩니다."), juce::dontSendNotification);
        return;
    }

    // This is a control-path operation owned by the engine/persistence integrator.
    // Merely clearing UI controls or stored XML would leave live devices running.
    const auto error = audioDeviceResetHandler();
    audioResetStatusLabel.setText (audio_device_reset::resultMessage (error), juce::dontSendNotification);
    refreshLoopbackDeviceList();
    requestPresentationRefresh();
}

bool AudioDevicePanelComponent::isDeviceEditingBlocked() const noexcept
{
    return ux_lab::isReviewMode() || measurementCaptureActive || audioEngine.getMeasurementSession().isMeasurementWorkflowBusy();
}

void AudioDevicePanelComponent::rebuildAuxOutputSelectors()
{
    auxLayoutPending = true;
    auxOutputSelectors.clear();
    auxOutputStatusLabels.clear();

    for (int index = 0; index < audioEngine.getAuxOutputDeviceCount(); ++index)
    {
        auto selector = std::make_unique<OutputDeviceSelectorComponent> (juce::String(),
                                                                         audioEngine.getAuxOutputDeviceManager (index),
                                                                         [this]
                                                                         {
                                                                             saveAuxOutputState();
                                                                             audioEngine.handleOutputDeviceConfigurationChanged();
                                                                             refreshCommonOutputTimingControls();
                                                                             refreshAuxOutputControls();
                                                                         },
                                                                         [this] { return isDeviceEditingBlocked(); },
                                                                         true,
                                                                         [this, index] { removeAuxOutputDevice (index); });
        addAndMakeVisible (*selector);
        ui::applyThemeRecursively (*selector);
        auxOutputSelectors.push_back (std::move (selector));

        auto status = std::make_unique<juce::Label>();
        status->setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.72f));
        status->setFont (juce::FontOptions (16.0f));
        addAndMakeVisible (*status);
        auxOutputStatusLabels.push_back (std::move (status));

        refreshAuxOutputPresentation (index);
    }
}
} // namespace xtc
