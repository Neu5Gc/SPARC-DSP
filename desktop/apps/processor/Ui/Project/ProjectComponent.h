#pragma once
#include "../StudioModal.h"
#include "JuceIncludes.h"
#include "Ui/MainWindow/StudioTheme.h"
#include <functional>
#include <cstdint>

namespace xtc
{
// File-based document presentation. ProjectController owns persistence and audio.
class ProjectComponent final : public juce::Component
{
public:
    explicit ProjectComponent(juce::File projectDirectory = {});
    ~ProjectComponent() override;
    const juce::File& getProjectDirectory() const noexcept { return directory; }
    std::function<void()> onNew,onOpen,onSave,onSaveAs,onCancel;
    std::function<void()> onPresentationChanged;
    enum class Action { open, save, saveAs, createNew };
    bool performAction(Action);
    bool actionsAvailable() const noexcept { return !busy&&!confirmationPending&&!shuttingDown; }
    juce::String getSummary() const;
    juce::String getStatus() const { return status.getText(); }
    bool isModified() const noexcept { return presentedDirty; }
    void setDialogParent(juce::Component* parent) { dialogParent=parent; }
    void setPresentation(const juce::File&,bool dirty,bool busy,juce::String status);
    void setCancellationAvailable(bool);
    void setToolbarManaged(bool);
    bool cancellationAvailable() const noexcept { return canCancel&&!confirmationPending; }
    void cancelOperation() { if(cancellationAvailable()&&onCancel)onCancel(); }
    // 1 Yes (save), 2 No (discard), 0 Cancel/close. One outstanding question.
    bool confirmUnsaved(std::function<void(int)>);
    void paint(juce::Graphics&) override;
    void resized() override;
private:
    friend struct ProjectPromptTestAccess;
    // Tests replace only the native prompt; the real document/controller flow remains unchanged.
    std::function<void(std::function<void(int)>)> unsavedPromptOverride;
    std::uint64_t confirmationGeneration=0;
    void updateButtons();
    const juce::File directory;
    juce::Label title{{},juce::String::fromUTF8("프로젝트")};
    juce::Label description{{},juce::String::fromUTF8("프로젝트는 이동 가능한 파일입니다. 새 프로젝트·열기·저장·다른 이름으로 저장을 사용하세요. 파일 이름 변경과 삭제는 파일 탐색기에서 관리합니다.")};
    juce::Label heading,state,path,status,folderHeading{{},juce::String::fromUTF8("기본 저장 폴더")},folder;
    juce::TextButton newButton{juce::String::fromUTF8("새 프로젝트")},openButton{juce::String::fromUTF8("열기...")},saveButton{juce::String::fromUTF8("저장")},saveAsButton{juce::String::fromUTF8("다른 이름으로 저장...")},cancelButton{juce::String::fromUTF8("열기 취소")};
    juce::File presentedFile;
    juce::Component::SafePointer<juce::Component> dialogParent;
    bool busy=false,confirmationPending=false,shuttingDown=false,presentedDirty=false,toolbarManaged=false,canCancel=false;
    juce::Component::SafePointer<ui::StudioModal> confirmation;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProjectComponent)
};

// A persistent document strip. All intents use the same guarded Project actions.
class ProjectToolbarComponent final : public juce::Component
{
public:
    ProjectToolbarComponent();
    ~ProjectToolbarComponent() override;
    void bind(ProjectComponent&);
    std::function<void()> onShowProject;
    void resized() override;
    void paint(juce::Graphics&) override;
    static constexpr int height=42;
    void setDark(bool dark)
    {
        theme.dark=dark;
        summary.setColour(juce::Label::textColourId,theme.ink());
        status.setColour(juce::Label::textColourId,theme.secondary());
        repaint();
    }
private:
    void refresh();
    juce::Component::SafePointer<ProjectComponent> project;
    ui::StudioTheme theme;
    std::unique_ptr<juce::Drawable> lightLogo,darkLogo;
    juce::Label summary,status;
    juce::TextButton open{juce::String::fromUTF8("열기...")},save{juce::String::fromUTF8("저장")},saveAs{juce::String::fromUTF8("다른 이름으로 저장...")},details{juce::String::fromUTF8("새 프로젝트")},cancel{juce::String::fromUTF8("열기 취소")};
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProjectToolbarComponent)
};
}
