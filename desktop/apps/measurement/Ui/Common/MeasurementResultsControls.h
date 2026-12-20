#pragma once

#include "MeasurementPageLayout.h"
#include "Measurements/MeasurementResultSet.h"
#include "UiTheme.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace xtc::measurement_ui
{
enum class MeasurementExportFormat
{
    measurementSet = 1,
    brir4Channel = 2,
    headTrackedBrirBundle = 3
};

/** Menu snapshots contain identities and flags only, never copied IR buffers. */
struct MeasurementPathSelectionItem
{
    measurements::MeasurementPathKey key;
    juce::String label;
    bool selected = false;
};

struct MeasurementPathSelectionChange
{
    std::vector<measurements::MeasurementPathKey> keys;
    bool selected = false;
};

inline juce::String describeMeasurementPathSelection (
    const std::vector<MeasurementPathSelectionItem>& items)
{
    if (items.empty())
        return juce::String::fromUTF8("측정된 경로 없음");

    juce::StringArray selected;
    for (const auto& item : items)
        if (item.selected)
            selected.add (item.label);

    const auto total = juce::String ((int) items.size());
    if (selected.isEmpty())
        return juce::String::fromUTF8("선택 없음 (0 / 전체 ") + total + ")";
    if (selected.size() == (int) items.size())
        return juce::String::fromUTF8("모두 (") + total + ")";
    return juce::String (selected.size()) + juce::String::fromUTF8(" / 전체 ") + total + ": "
         + selected.joinIntoString (", ");
}

/** Menu IDs: 1 selects all, 2 clears selection, 3+ toggles one snapshot item. */
inline std::optional<MeasurementPathSelectionChange> resolveMeasurementPathSelection (
    const std::vector<MeasurementPathSelectionItem>& items, int menuResult)
{
    if (items.empty() || menuResult <= 0)
        return std::nullopt;

    MeasurementPathSelectionChange change;
    if (menuResult == 1 || menuResult == 2)
    {
        change.selected = menuResult == 1;
        for (const auto& item : items)
            change.keys.push_back (item.key);
    }
    else
    {
        const auto index = menuResult - 3;
        if (! juce::isPositiveAndBelow (index, (int) items.size()))
            return std::nullopt;
        change.keys.push_back (items[(size_t) index].key);
        change.selected = ! items[(size_t) index].selected;
    }
    return change;
}

/** Own the custom menu even when opened without ComboBox's mouse dispatcher. */
class MeasurementPathSelectionDropdown final : public juce::ComboBox
{
public:
    std::function<void()> onShowMenu;

    ~MeasurementPathSelectionDropdown() override { dismissSelectionPopup(); }

    void showPopup() override
    {
        if (! isEnabled() || onShowMenu == nullptr)
        {
            dismissSelectionPopup();
            return;
        }
        if (selectionPopupActive)
            return;
        selectionPopupActive = true;
        ++selectionPopupGeneration;
        onShowMenu();
    }

    std::uint64_t popupGeneration() const noexcept { return selectionPopupGeneration; }

    void dismissSelectionPopup()
    {
        if (selectionPopupActive)
        {
            selectionPopupActive = false;
            ++selectionPopupGeneration;
            juce::PopupMenu::dismissAllActiveMenus();
        }
        juce::ComboBox::hidePopup();
    }

    bool selectionPopupFinished (std::uint64_t expectedGeneration)
    {
        if (! selectionPopupActive || expectedGeneration != selectionPopupGeneration)
            return false;
        selectionPopupActive = false;
        juce::ComboBox::hidePopup();
        return true;
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        if (key == juce::KeyPress::returnKey || key == juce::KeyPress::spaceKey
            || key == juce::KeyPress::downKey || key == juce::KeyPress::upKey)
        {
            showPopup();
            return true;
        }
        return juce::ComboBox::keyPressed (key);
    }

private:
    bool selectionPopupActive = false;
    std::uint64_t selectionPopupGeneration = 0;
};

inline void dismissMeasurementPathSelectionMenu (juce::Component& target)
{
    if (auto* dropdown = dynamic_cast<MeasurementPathSelectionDropdown*> (&target))
        dropdown->dismissSelectionPopup();
    else if (auto* combo = dynamic_cast<juce::ComboBox*> (&target))
        combo->hidePopup();
}

inline void showMeasurementPathSelectionMenu (
    juce::Component& target,
    std::vector<MeasurementPathSelectionItem> items,
    std::function<void(const std::vector<measurements::MeasurementPathKey>&, bool)> callback)
{
    if (! target.isEnabled() || ! target.isShowing())
    {
        dismissMeasurementPathSelectionMenu (target);
        return;
    }
    juce::PopupMenu menu;
    if (items.empty())
        menu.addItem (1, juce::String::fromUTF8("측정된 경로 없음"), false);
    else
    {
        const auto selectedCount = std::count_if (
            items.begin(), items.end(), [] (const auto& item) { return item.selected; });
        menu.addItem (1, juce::String::fromUTF8("모두 선택"), selectedCount != (int) items.size());
        menu.addItem (2, juce::String::fromUTF8("선택 해제"), selectedCount != 0);
        menu.addSeparator();
        for (size_t index = 0; index < items.size(); ++index)
            menu.addItem ((int) index + 3, items[index].label, true, items[index].selected);
    }

    menu.setLookAndFeel (&target.getLookAndFeel());
    const auto* dropdown = dynamic_cast<MeasurementPathSelectionDropdown*> (&target);
    const auto popupGeneration = dropdown != nullptr ? dropdown->popupGeneration() : 0;
    menu.showMenuAsync (
        juce::PopupMenu::Options().withTargetComponent (&target)
                                 .withMinimumWidth (target.getWidth())
                                 .withStandardItemHeight (28),
        [safeTarget = juce::Component::SafePointer<juce::Component> (&target),
         popupGeneration, items = std::move (items), callback = std::move (callback)] (int result)
        {
            if (safeTarget == nullptr)
                return;
            if (auto* dropdown = dynamic_cast<MeasurementPathSelectionDropdown*> (safeTarget.getComponent()))
            {
                if (! dropdown->selectionPopupFinished (popupGeneration))
                    return;
            }
            else
                dismissMeasurementPathSelectionMenu (*safeTarget);
            if (! safeTarget->isEnabled() || ! safeTarget->isShowing())
                return;
            if (auto change = resolveMeasurementPathSelection (items, result);
                change.has_value() && callback != nullptr)
                callback (change->keys, change->selected);
        });
}

struct MeasurementExportAvailability
{
    bool enabled = false;
    juce::String message;

    static MeasurementExportAvailability evaluate (MeasurementExportFormat format,
                                                    bool busy,
                                                    int availablePaths,
                                                    int selectedPaths,
                                                    bool completeBrirReady,
                                                    bool completeHeadTrackedBundleReady = false)
    {
        if (busy)
            return { false, juce::String::fromUTF8("측정 작업 중에는 내보낼 수 없습니다.") };
        if (availablePaths <= 0)
            return { false, juce::String::fromUTF8("내보내기 전에 경로를 하나 이상 측정하세요.") };
        if (format == MeasurementExportFormat::brir4Channel)
        {
            if (! completeBrirReady || availablePaths != 4)
                return { false, juce::String::fromUTF8("4채널 BRIR에는 양쪽 입력과 네 경로가 모두 필요합니다. 일부 녹음은 측정 세트로 내보내세요.") };
            if (selectedPaths != 4)
                return { false, juce::String::fromUTF8("4채널 BRIR은 네 경로를 모두 선택하세요. 일부 경로는 측정 세트를 선택하세요.") };
            return { true, juce::String::fromUTF8("4채널 BRIR WAV 순서: FLL, FLR, FRL, FRR.") };
        }
        if (format == MeasurementExportFormat::headTrackedBrirBundle)
        {
            if (! completeHeadTrackedBundleReady)
                return { false, juce::String::fromUTF8("머리 추적 BRIR 묶음을 내보내기 전에 안내된 좌우 아홉 위치를 모두 녹음하세요.") };
            return { true, juce::String::fromUTF8("재생·품질 검증·실측 머리 자세 정보를 포함한 좌우 아홉 위치 BRIR 묶음입니다.") };
        }
        if (selectedPaths <= 0 || selectedPaths > availablePaths)
            return { false, juce::String::fromUTF8("내보낼 경로를 하나 이상 선택하세요.") };
        return { true, juce::String::fromUTF8("내보낼 경로 ") + juce::String (selectedPaths) + juce::String::fromUTF8(" / 전체 ")
                           + juce::String (availablePaths) + juce::String::fromUTF8("개를 WAV + JSON 쌍으로 내보냅니다.") };
    }
};

/** Both measurement pages share the same selection/format/action hierarchy. */
class MeasurementResultsControls final : public juce::Component
{
public:
    explicit MeasurementResultsControls (bool supportsBrir = false)
        : supportsBrirFormat (supportsBrir)
    {
        showLabel.setText (juce::String::fromUTF8("표시할 경로"), juce::dontSendNotification);
        exportLabel.setText (juce::String::fromUTF8("내보낼 경로"), juce::dontSendNotification);
        formatLabel.setText (juce::String::fromUTF8("형식"), juce::dontSendNotification);
        for (auto* label : { &showLabel, &exportLabel, &formatLabel, &statusLabel })
        {
            addAndMakeVisible (*label);
            label->setColour (juce::Label::textColourId, ui::textColour());
        }
        statusLabel.setFont (juce::FontOptions (16.0f));
        statusLabel.setJustificationType (juce::Justification::topLeft);
        statusLabel.setMinimumHorizontalScale (1.0f);
        for (auto* combo : { static_cast<juce::ComboBox*> (&showPathsBox),
                            static_cast<juce::ComboBox*> (&exportPathsBox), &formatBox })
        {
            addAndMakeVisible (*combo);
            combo->setScrollWheelEnabled (false);
            ui::styleComboBox (*combo);
        }
        showPathsBox.setComponentID ("measurement-show-paths");
        exportPathsBox.setComponentID ("measurement-export-paths");
        formatBox.setComponentID ("measurement-export-format");
        exportButton.setComponentID ("measurement-export-action");
        statusLabel.setComponentID ("measurement-export-status");
        showPathsBox.setTitle (juce::String::fromUTF8("측정 경로 표시"));
        exportPathsBox.setTitle (juce::String::fromUTF8("내보낼 측정 경로 선택"));
        formatBox.setTitle (juce::String::fromUTF8("측정 내보내기 형식"));
        showPathsBox.onShowMenu = [this]
        {
            if (onShowPathSelection != nullptr)
                onShowPathSelection (false, showPathsBox);
            else
                showPathsBox.dismissSelectionPopup();
        };
        exportPathsBox.onShowMenu = [this]
        {
            if (onShowPathSelection != nullptr)
                onShowPathSelection (true, exportPathsBox);
            else
                exportPathsBox.dismissSelectionPopup();
        };

        formatBox.addItem (juce::String::fromUTF8("측정 세트 (WAV + JSON)"), (int) MeasurementExportFormat::measurementSet);
        if (supportsBrirFormat)
        {
            formatBox.addItem (juce::String::fromUTF8("BRIR (4채널 WAV)"), (int) MeasurementExportFormat::brir4Channel);
            formatBox.addItem (juce::String::fromUTF8("머리 추적 BRIR 묶음 (.sparcbrir)"), (int) MeasurementExportFormat::headTrackedBrirBundle);
        }
        formatBox.setSelectedId ((int) (supportsBrirFormat ? MeasurementExportFormat::brir4Channel
                                                         : MeasurementExportFormat::measurementSet),
                                 juce::dontSendNotification);
        formatBox.setTooltip (supportsBrirFormat
            ? juce::String::fromUTF8("4채널 BRIR은 녹음 측 FDW를 적용하지 않은 잘린 원본 응답을 내보내며 프로세서 캐시 전달을 유지합니다. "
              "측정 세트는 선택한 저장 응답을 JSON 정보 파일과 함께 내보냅니다. "
              "머리 추적 BRIR 묶음은 완전한 좌우 아홉 위치와 자세 정보를 저장합니다.")
            : juce::String::fromUTF8("실내 보정은 채널·타이밍 정보를 담은 WAV와 대응 JSON을 측정 세트로 내보냅니다."));
        formatBox.onChange = [this] { refreshAvailability(); };
        addAndMakeVisible (exportButton);
        ui::stylePrimaryButton (exportButton);
        exportButton.onClick = [this]
        {
            if (exportButton.isEnabled() && onExport != nullptr)
                onExport (selectedFormat());
        };
        setPathSummaries (juce::String::fromUTF8("측정된 경로 없음"), juce::String::fromUTF8("측정된 경로 없음"));
        refreshAvailability();
        visibilityWatcher = std::make_unique<VisibilityWatcher> (*this);
    }

    std::function<void(bool forExport, juce::Component& target)> onShowPathSelection;
    std::function<void(MeasurementExportFormat)> onExport;

    static int preferredHeightFor (int width) noexcept
    {
        return MeasurementResultsControlsLayout::preferredHeightFor (width);
    }

    MeasurementExportFormat selectedFormat() const noexcept
    {
        if (! supportsBrirFormat)
            return MeasurementExportFormat::measurementSet;
        if (formatBox.getSelectedId() == (int) MeasurementExportFormat::headTrackedBrirBundle)
            return MeasurementExportFormat::headTrackedBrirBundle;
        return formatBox.getSelectedId() == (int) MeasurementExportFormat::brir4Channel
            ? MeasurementExportFormat::brir4Channel : MeasurementExportFormat::measurementSet;
    }

    void setPathSummaries (const juce::String& show, const juce::String& exportSelection)
    {
        showPathsBox.setText (show, juce::dontSendNotification);
        exportPathsBox.setText (exportSelection, juce::dontSendNotification);
        showPathsBox.setTooltip (juce::String::fromUTF8("도달 시간·미리 보기에 표시할 경로를 선택하세요. 내보내기 선택은 유지됩니다.\n") + show);
        exportPathsBox.setTooltip (juce::String::fromUTF8("내보내기에 포함할 경로를 선택하세요. 그래프 표시는 유지됩니다.\n") + exportSelection);
    }

    void setAvailability (bool busy, int availablePaths, int selectedPaths, bool completeBrirReady = false,
                          bool completeHeadTrackedBundleReady = false)
    {
        if (busy == stateBusy && availablePaths == stateAvailable && selectedPaths == stateSelected
            && completeBrirReady == stateBrirReady
            && completeHeadTrackedBundleReady == stateHeadTrackedBundleReady)
            return;
        stateBusy = busy;
        stateAvailable = availablePaths;
        stateSelected = selectedPaths;
        stateBrirReady = completeBrirReady;
        stateHeadTrackedBundleReady = completeHeadTrackedBundleReady;
        refreshAvailability();
    }

    void resized() override
    {
        const auto layout = MeasurementResultsControlsLayout::calculate (getWidth());
        showLabel.setBounds (layout.showLabel);
        showPathsBox.setBounds (layout.showPaths);
        exportLabel.setBounds (layout.exportLabel);
        exportPathsBox.setBounds (layout.exportPaths);
        formatLabel.setBounds (layout.formatLabel);
        formatBox.setBounds (layout.format);
        exportButton.setBounds (layout.exportAction);
        statusLabel.setBounds (layout.status);
    }

    void visibilityChanged() override
    {
        if (! isShowing())
            dismissMenus();
    }

private:
    class VisibilityWatcher final : public juce::ComponentMovementWatcher
    {
    public:
        explicit VisibilityWatcher (MeasurementResultsControls& ownerToWatch)
            : juce::ComponentMovementWatcher (&ownerToWatch), owner (ownerToWatch) {}
        void componentMovedOrResized (bool, bool) override {}
        void componentPeerChanged() override { componentVisibilityChanged(); }
        void componentVisibilityChanged() override
        {
            if (! owner.isShowing())
                owner.dismissMenus();
        }
    private:
        MeasurementResultsControls& owner;
    };

    void dismissMenus()
    {
        showPathsBox.dismissSelectionPopup();
        exportPathsBox.dismissSelectionPopup();
        formatBox.hidePopup();
    }

    void refreshAvailability()
    {
        const auto availability = MeasurementExportAvailability::evaluate (
            selectedFormat(), stateBusy, stateAvailable, stateSelected, stateBrirReady,
            stateHeadTrackedBundleReady);
        showPathsBox.setEnabled (! stateBusy && stateAvailable > 0);
        exportPathsBox.setEnabled (! stateBusy && stateAvailable > 0);
        formatBox.setEnabled (supportsBrirFormat && ! stateBusy);
        exportButton.setEnabled (availability.enabled);
        exportButton.setTooltip (availability.message);
        statusLabel.setText (availability.message, juce::dontSendNotification);
        statusLabel.setTooltip (availability.message);
        if (stateBusy)
            dismissMenus();
    }

    bool supportsBrirFormat = false;
    bool stateBusy = false;
    int stateAvailable = 0, stateSelected = 0;
    bool stateBrirReady = false;
    bool stateHeadTrackedBundleReady = false;
    juce::Label showLabel, exportLabel, formatLabel, statusLabel;
    MeasurementPathSelectionDropdown showPathsBox, exportPathsBox;
    juce::ComboBox formatBox;
    juce::TextButton exportButton { juce::String::fromUTF8("내보내기") };
    std::unique_ptr<VisibilityWatcher> visibilityWatcher;
};
} // namespace xtc::measurement_ui
