#include "MicrophoneCalibrationPreferencesComponent.h"

#include "Persistence/AppStateStore.h"
#include "UiTheme.h"

namespace xtc
{
class MicrophoneCalibrationPreferencesComponent::LoadJob final : public juce::ThreadPoolJob
{
public:
    LoadJob (juce::Component::SafePointer<MicrophoneCalibrationPreferencesComponent> ownerToUse,
             int generationToUse, juce::File fileToUse)
        : juce::ThreadPoolJob ("preferences-microphone-fr-load"), owner (std::move (ownerToUse)),
          generation (generationToUse), file (std::move (fileToUse)) {}
    JobStatus runJob() override
    {
        auto result = measurements::loadMicrophoneCalibrationFile (file);
        if (shouldExit()) return jobHasFinished;
        juce::MessageManager::callAsync ([owner = owner, generation = generation, result = std::move (result)] () mutable
        {
            if (owner != nullptr) owner->installLoad (generation, std::move (result));
        });
        return jobHasFinished;
    }
private:
    juce::Component::SafePointer<MicrophoneCalibrationPreferencesComponent> owner;
    int generation = 0;
    juce::File file;
};

MicrophoneCalibrationPreferencesComponent::MicrophoneCalibrationPreferencesComponent (
    AppStateStore& stateStore, std::shared_ptr<measurements::RoomCorrectionWorkspace> workspaceToUse)
    : appStateStore (stateStore), workspace (std::move (workspaceToUse))
{
    jassert (workspace != nullptr);
    loadWorkspaceGeneration = workspace->replacementGeneration();
    workspace->addChangeListener (this);
    for (auto* component : { static_cast<juce::Component*> (&title), static_cast<juce::Component*> (&status),
                             static_cast<juce::Component*> (&loadButton), static_cast<juce::Component*> (&clearButton),
                             static_cast<juce::Component*> (&useFrToggle), static_cast<juce::Component*> (&conventionBox) })
        addAndMakeVisible (*component);
    title.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    title.setMinimumHorizontalScale (0.72f);
    setComponentID ("preferences-microphone-fr-card");
    status.setJustificationType (juce::Justification::topLeft);
    status.setMinimumHorizontalScale (0.75f);
    conventionBox.addItem (juce::String::fromUTF8 ("측정 응답 곡선 (빼기)"), 1);
    conventionBox.addItem (juce::String::fromUTF8 ("보정 곡선 (더하기)"), 2);
    conventionBox.addItem (juce::String::fromUTF8 ("곡선 기준을 선택하세요"), 3);
    loadButton.onClick = [this] { beginLoad(); };
    clearButton.onClick = [this] { clear(); };
    useFrToggle.onClick = [this]
    {
        auto calibration = workspace->microphoneCalibration();
        calibration.applyFrequencyResponse = useFrToggle.getToggleState();
        calibration.applySpl = false;
        publish (std::move (calibration), juce::String::fromUTF8 ("마이크 FR 보정 사용 설정을 변경했습니다."));
    };
    conventionBox.onChange = [this]
    {
        auto calibration = workspace->microphoneCalibration();
        if (! calibration.profile || (conventionBox.getSelectedId() != 1 && conventionBox.getSelectedId() != 2)) { refreshControls(); return; }
        calibration.profile->convention = conventionBox.getSelectedId() == 2
            ? measurements::MicrophoneCalibrationCurveConvention::correctionToAdd
            : measurements::MicrophoneCalibrationCurveConvention::responseToSubtract;
        // Only the first answer switches the correction on. Later changes keep the user's choice.
        calibration.applyFrequencyResponse |= calibration.profile->conventionAmbiguous;
        calibration.profile->conventionAmbiguous = false;
        calibration.applySpl = false;
        loadWarnings.clear();
        publish (std::move (calibration), juce::String::fromUTF8 ("마이크 FR 보정 곡선의 기준을 확인했습니다."));
    };
    ui::styleSecondaryButton (loadButton);
    ui::styleDangerButton (clearButton);
    ui::applyThemeRecursively (*this);
    refreshControls();
}

MicrophoneCalibrationPreferencesComponent::~MicrophoneCalibrationPreferencesComponent()
{
    ++loadGeneration;
    loadPool.removeAllJobs (true, 1000);
    if (workspace != nullptr) workspace->removeChangeListener (this);
}

int MicrophoneCalibrationPreferencesComponent::getPreferredHeight (int width) const noexcept
{
    return width < 420 ? 356 : 270;
}
void MicrophoneCalibrationPreferencesComponent::paint (juce::Graphics& g)
{
    ui::paintCard (g, getLocalBounds());
}
void MicrophoneCalibrationPreferencesComponent::resized()
{
    auto area = getLocalBounds().reduced (18);
    title.setBounds (area.removeFromTop (getWidth() < 420 ? 46 : 26));
    area.removeFromTop (8);
    if (getWidth() < 420)
    {
        loadButton.setBounds (area.removeFromTop (34));
        area.removeFromTop (8);
        clearButton.setBounds (area.removeFromTop (34));
    }
    else
    {
        auto actions = area.removeFromTop (34);
        loadButton.setBounds (actions.removeFromLeft (juce::jmax (180, actions.getWidth() / 2 - 8)));
        actions.removeFromLeft (16); clearButton.setBounds (actions);
    }
    area.removeFromTop (10);
    useFrToggle.setBounds (area.removeFromTop (28));
    conventionBox.setBounds (area.removeFromTop (30));
    area.removeFromTop (8); status.setBounds (area);
}

void MicrophoneCalibrationPreferencesComponent::beginLoad()
{
    if (loading) return;
    chooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8 ("측정 마이크 FR 보정 파일 불러오기"), appStateStore.getSharedMicCalibrationDirectory(), "*.cal;*.txt;*.csv;*.frd");
    juce::Component::SafePointer<MicrophoneCalibrationPreferencesComponent> safeThis (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [safeThis, project = workspace->replacementGeneration()] (const juce::FileChooser& fileChooser)
    {
        if (safeThis == nullptr) return;
        const auto file = fileChooser.getResult(); safeThis->chooser.reset();
        if (file != juce::File() && project == safeThis->workspace->replacementGeneration())
            safeThis->loadFile (file);
    });
}

void MicrophoneCalibrationPreferencesComponent::loadFile (const juce::File& file)
{
    loading = true;
    const auto generation = ++loadGeneration;
    loadWorkspaceGeneration = workspace->replacementGeneration();
    status.setText (juce::String::fromUTF8 ("불러오는 중: ") + file.getFileName() + "...", juce::dontSendNotification);
    refreshControls();
    loadPool.addJob (new LoadJob (this, generation, file), true);
}

void MicrophoneCalibrationPreferencesComponent::installLoad (int generation, measurements::MicrophoneCalibrationLoadResult result)
{
    if (generation != loadGeneration) return;
    loading = false;
    if (loadWorkspaceGeneration != workspace->replacementGeneration())
    {
        loadWarnings.clear();
        refreshControls();
        return;
    }
    if (! result) { refreshControls(); status.setText (juce::String::fromUTF8 ("FR 파일을 불러오지 못했습니다: ") + result.error
        + (workspace->microphoneCalibration().profile ? juce::String::fromUTF8 (" 기존 보정은 그대로 사용합니다.") : juce::String()), juce::dontSendNotification); status.setTooltip (status.getText()); return; }
    loadWarnings = result.warnings.joinIntoString (" ");
    measurements::MicrophoneCalibrationState calibration;
    calibration.profile = std::move (result.profile);
    calibration.applyFrequencyResponse = calibration.profile->points.size() >= 2 && ! calibration.profile->conventionAmbiguous;
    calibration.applySpl = false;
    if (calibration.profile->fileSplOffsetDb().has_value())
    {
        if (loadWarnings.isNotEmpty()) loadWarnings << " ";
        loadWarnings << juce::String::fromUTF8 ("주파수 응답(FR) 외의 메타데이터는 사용하지 않습니다.");
    }
    publish (std::move (calibration), juce::String::fromUTF8 ("마이크 FR 보정 파일을 불러왔습니다."));
}

void MicrophoneCalibrationPreferencesComponent::clear()
{
    ++loadGeneration; loadPool.removeAllJobs (false, 0); loading = false; loadWarnings.clear(); publish ({}, juce::String::fromUTF8 ("마이크 FR 보정을 지웠습니다."));
}
void MicrophoneCalibrationPreferencesComponent::publish (measurements::MicrophoneCalibrationState calibration, const juce::String& message)
{
    calibration.applySpl = false;
    juce::String error;
    if (! workspace->setMicrophoneCalibration (std::move (calibration), error)) { refreshControls(); status.setText (juce::String::fromUTF8 ("마이크 FR 보정 설정을 반영하지 못했습니다: ") + error, juce::dontSendNotification); return; }
    if (message.isNotEmpty()) status.setText (message, juce::dontSendNotification);
    refreshControls();
}
void MicrophoneCalibrationPreferencesComponent::refreshControls()
{
    const auto& calibration = workspace->microphoneCalibration();
    const auto hasProfile = calibration.profile.has_value();
    const auto hasFr = hasProfile && calibration.profile->points.size() >= 2;
    const auto ambiguous = hasFr && calibration.profile->conventionAmbiguous;
    loadButton.setEnabled (! loading); clearButton.setEnabled (! loading && hasProfile);
    const bool canEditFr = ! loading && hasFr && ! ambiguous;
    // JUCE ignores toggle changes while disabled. Project authoritative state
    // even after an external clear/restore, then restore the edit policy.
    if (canEditFr || (useFrToggle.getToggleState() != calibration.applyFrequencyResponse && ! useFrToggle.isEnabled()))
        useFrToggle.setEnabled (true);
    useFrToggle.setToggleState (calibration.applyFrequencyResponse, juce::dontSendNotification);
    useFrToggle.setEnabled (canEditFr);
    conventionBox.setVisible (hasFr);
    conventionBox.setEnabled (! loading && hasFr);
    if (hasProfile) conventionBox.setSelectedId (ambiguous ? 3 : calibration.profile->convention == measurements::MicrophoneCalibrationCurveConvention::correctionToAdd ? 2 : 1, juce::dontSendNotification);
    if (loading) return;
    juce::String text;
    if (hasProfile)
    {
        text = calibration.profile->sourceFormat.isNotEmpty()
            ? calibration.profile->sourceFormat : juce::String::fromUTF8 ("측정 마이크 FR 보정");
        text << ": " << calibration.profile->points.size() << juce::String::fromUTF8 ("개 FR 지점");
        if (calibration.profile->serialNumber.isNotEmpty()) text << ", S/N " << calibration.profile->serialNumber;
    }
    else text = juce::String::fromUTF8 (".cal, .txt, .csv, .frd 형식의 측정 마이크 보정 파일을 불러오세요.");
    if (hasProfile) text << "  FR: " << (ambiguous ? juce::String::fromUTF8 ("곡선 기준을 선택하세요.") : calibration.applyFrequencyResponse ? juce::String::fromUTF8 ("켜짐.") : juce::String::fromUTF8 ("꺼짐."));
    if (hasFr && ! ambiguous)
    {
        const auto correction = calibration.profile->frequencyCorrectionDbAt (20.0);
        text << juce::String::fromUTF8 ("  20 Hz 보정값 ") << (correction > 0.0 ? "+" : "") << juce::String (correction, 1)
             << juce::String::fromUTF8 (" dB, 파일 범위 ") << juce::roundToInt (calibration.profile->points.front().frequencyHz) << "-"
             << juce::roundToInt (calibration.profile->points.back().frequencyHz) << " Hz.";
    }
    if (loadWarnings.isNotEmpty()) text << "  " << loadWarnings;
    status.setText (text, juce::dontSendNotification);
    status.setTooltip (text);
    resized();
}
void MicrophoneCalibrationPreferencesComponent::changeListenerCallback (juce::ChangeBroadcaster*) { refreshControls(); }
} // namespace xtc
