#include "BrandLogoData.h"
#include "Persistence/UxLabProfile.h"
#include "ProjectComponent.h"
#include "UiTheme.h"
#include <algorithm>
#include <utility>

namespace xtc
{
ProjectComponent::ProjectComponent(juce::File requestedDirectory)
    :directory(requestedDirectory==juce::File{}?ux_lab::projectDirectory():std::move(requestedDirectory))
{
    setComponentID("project.page");
    for(auto* label:{&title,&description,&heading,&state,&path,&status,&folderHeading,&folder})
    {
        addAndMakeVisible(*label);label->setFont(juce::FontOptions(18.0f));
        label->setColour(juce::Label::textColourId,ui::textColour());
        label->setJustificationType(juce::Justification::topLeft);
    }
    title.setFont(juce::FontOptions(26.0f,juce::Font::bold));
    state.setFont(juce::FontOptions(18.0f,juce::Font::bold));
    state.setComponentID("project.state");path.setComponentID("project.path");status.setComponentID("project.status");
    folder.setComponentID("project.folder");folder.setText(directory.getFullPathName(),juce::dontSendNotification);
    folder.setTooltip(directory.getFullPathName());
    for(auto* button:{&newButton,&openButton,&saveButton,&saveAsButton})
    {addAndMakeVisible(*button);ui::styleSecondaryButton(*button);}
    ui::stylePrimaryButton(saveButton);
    newButton.setComponentID("project.new");openButton.setComponentID("project.open");
    saveButton.setComponentID("project.save");saveAsButton.setComponentID("project.saveAs");
    newButton.onClick=[this]{if(!busy&&!confirmationPending&&onNew)onNew();};
    openButton.onClick=[this]{performAction(Action::open);};
    saveButton.onClick=[this]{performAction(Action::save);};
    saveAsButton.onClick=[this]{performAction(Action::saveAs);};
    addChildComponent(cancelButton);ui::styleSecondaryButton(cancelButton);
    cancelButton.setComponentID("project.cancelOpen");
    cancelButton.onClick=[this]{if(!confirmationPending&&onCancel)onCancel();};
    setPresentation({},false,false,{});
}
ProjectComponent::~ProjectComponent()
{shuttingDown=true;++confirmationGeneration;confirmationPending=false;delete confirmation.getComponent();}
void ProjectComponent::setPresentation(const juce::File& file,bool dirty,bool working,juce::String message)
{
    presentedFile=file;busy=working;presentedDirty=dirty;
    const bool untitled=file==juce::File{};
    heading.setText(untitled?juce::String::fromUTF8("제목 없는 프로젝트"):juce::String::fromUTF8("현재 프로젝트: ")+file.getFileNameWithoutExtension(),juce::dontSendNotification);
    state.setText(untitled?(dirty?juce::String::fromUTF8("제목 없음 · 수정됨"):juce::String::fromUTF8("제목 없음")):(dirty?juce::String::fromUTF8("수정됨"):juce::String::fromUTF8("저장됨")),juce::dontSendNotification);
    state.setColour(juce::Label::textColourId,dirty?ui::warningColour():ui::textColour());
    path.setText(untitled?juce::String::fromUTF8("저장하여 프로젝트 파일 이름을 지정하세요."):file.getFullPathName(),juce::dontSendNotification);
    path.setTooltip(untitled?juce::String{}:file.getFullPathName());
    status.setText(message.isEmpty()&&busy?juce::String::fromUTF8("작업 중..."):message,juce::dontSendNotification);
    status.setTooltip(message);
    updateButtons();
}
void ProjectComponent::updateButtons()
{
    for(auto* button:{&newButton,&openButton,&saveButton,&saveAsButton})button->setEnabled(!busy&&!confirmationPending);
    cancelButton.setEnabled(!confirmationPending);
    if(onPresentationChanged)onPresentationChanged();
}
bool ProjectComponent::performAction(Action action)
{
    if(!actionsAvailable())return false;
    const auto callback=action==Action::open?onOpen:action==Action::save?onSave:action==Action::saveAs?onSaveAs:onNew;
    if(!callback)return false;
    callback();return true;
}
juce::String ProjectComponent::getSummary() const
{
    const auto name=presentedFile==juce::File{}?juce::String(juce::String::fromUTF8("제목 없는 프로젝트")):presentedFile.getFileNameWithoutExtension();
    if(presentedFile==juce::File{}&&!presentedDirty)return name;
    return name+(presentedDirty?juce::String::fromUTF8(" · 수정됨"):juce::String::fromUTF8(" · 저장됨"));
}
void ProjectComponent::setCancellationAvailable(bool available)
{canCancel=available;cancelButton.setVisible(available&&!toolbarManaged);cancelButton.setEnabled(available&&!confirmationPending);resized();if(onPresentationChanged)onPresentationChanged();}
void ProjectComponent::setToolbarManaged(bool value)
{
    toolbarManaged=value;
    for(auto* button:{&newButton,&openButton,&saveButton,&saveAsButton})button->setVisible(!value);
    cancelButton.setVisible(canCancel&&!value);resized();
}
bool ProjectComponent::confirmUnsaved(std::function<void(int)> choice)
{
    if(confirmationPending||shuttingDown)return false;
    const auto token=++confirmationGeneration;
    confirmationPending=true;updateButtons();
    const juce::Component::SafePointer<ProjectComponent> safe(this);
    auto complete=[safe,token,choice=std::move(choice)](int result)
    {
        if(!safe||safe->shuttingDown||!safe->confirmationPending||safe->confirmationGeneration!=token)return;
        safe->confirmationPending=false;safe->updateButtons();
        if(choice)choice(result==1||result==2?result:0);
    };
    if(unsavedPromptOverride){unsavedPromptOverride(std::move(complete));return true;}
    const auto name=presentedFile==juce::File{}?juce::String(juce::String::fromUTF8("제목 없는 프로젝트")):presentedFile.getFileName();
    confirmation=ui::StudioModal::confirm(*this,juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::QuestionIcon).withTitle(juce::String::fromUTF8("프로젝트 변경 내용을 저장할까요?"))
        .withMessage(juce::String::fromUTF8("변경 내용을 저장할까요? 대상: ")+name+juce::String::fromUTF8(" · 계속하기 전에 저장할 수 있습니다."))
        .withButton(juce::String::fromUTF8("저장")).withButton(juce::String::fromUTF8("저장하지 않음")).withButton(juce::String::fromUTF8("취소")).withAssociatedComponent(dialogParent?dialogParent.getComponent():this),
        std::move(complete));
    return true;
}
void ProjectComponent::paint(juce::Graphics& g)
{
    g.fillAll(ui::bodyColour());auto bounds=getLocalBounds();bounds.setHeight(std::min(540,getHeight()));auto card=bounds.reduced(16);
    if(card.getWidth()>1500)card=card.withSizeKeepingCentre(1500,card.getHeight());
    ui::paintCard(g,card);
}
void ProjectComponent::resized()
{
    auto bounds=getLocalBounds();bounds.setHeight(std::min(540,getHeight()));auto area=bounds.reduced(32);
    if(area.getWidth()>1468)area=area.withSizeKeepingCentre(1468,area.getHeight());
    title.setBounds(area.removeFromTop(36));description.setBounds(area.removeFromTop(54));
    auto actions=area.removeFromTop(38);
    for(auto* button:{&newButton,&openButton,&saveButton,&saveAsButton})
    {button->setBounds(actions.removeFromLeft(128).reduced(0,3));actions.removeFromLeft(8);}
    area.removeFromTop(16);
    if(cancelButton.isVisible()){cancelButton.setBounds(area.removeFromTop(32).removeFromLeft(160));area.removeFromTop(8);}
    auto file=area;
    if(area.getWidth()>=780){file=area.removeFromLeft(area.getWidth()/2);area.removeFromLeft(24);}
    else area.removeFromTop(142);
    state.setBounds(file.removeFromTop(30));heading.setBounds(file.removeFromTop(28));path.setBounds(file.removeFromTop(64));
    folderHeading.setBounds(file.removeFromTop(26));folder.setBounds(file);
    status.setBounds(area);
}

ProjectToolbarComponent::ProjectToolbarComponent()
{
    lightLogo=juce::Drawable::createFromImageData(ui::brand::signature,sizeof(ui::brand::signature)-1);
    darkLogo=juce::Drawable::createFromImageData(ui::brand::white,sizeof(ui::brand::white)-1);
    jassert(lightLogo&&darkLogo);
    setComponentID("project.toolbar");setLookAndFeel(&theme);
    for(auto* label:{&summary,&status})
    {addAndMakeVisible(*label);label->setColour(juce::Label::textColourId,ui::textColour());}
    summary.setComponentID("project.toolbar.summary");status.setComponentID("project.toolbar.status");
    summary.setFont(juce::FontOptions(ui::bodyFontSize,juce::Font::bold));status.setFont(juce::FontOptions(ui::secondaryFontSize));
    int index=0;
    for(auto* button:{&open,&save,&saveAs,&details})
    {addAndMakeVisible(*button);ui::styleSecondaryButton(*button);button->setComponentID("project.toolbar.action."+juce::String(index++));}
    details.setButtonText(juce::String::fromUTF8("+ 새로"));details.setTooltip(juce::String::fromUTF8("새 프로젝트"));
    saveAs.setButtonText(juce::String::fromUTF8("…"));open.setButtonText(juce::String::fromUTF8("열기"));
    open.setTooltip(juce::String::fromUTF8("프로젝트 열기"));save.setTooltip(juce::String::fromUTF8("프로젝트 저장"));saveAs.setTooltip(juce::String::fromUTF8("프로젝트 다른 이름으로 저장"));
    open.onClick=[this]{if(project)project->performAction(ProjectComponent::Action::open);};
    save.onClick=[this]{if(project)project->performAction(ProjectComponent::Action::save);};
    saveAs.onClick=[this]{if(project)project->performAction(ProjectComponent::Action::saveAs);};
    details.onClick=[this]{if(project)project->performAction(ProjectComponent::Action::createNew);};
    addChildComponent(cancel);ui::styleSecondaryButton(cancel);cancel.setComponentID("project.toolbar.cancel");
    cancel.onClick=[this]{if(project)project->cancelOperation();};
}
ProjectToolbarComponent::~ProjectToolbarComponent()
{setLookAndFeel(nullptr);if(project){project->onPresentationChanged={};project->setDialogParent(nullptr);}}
void ProjectToolbarComponent::bind(ProjectComponent& page)
{
    if(project){project->onPresentationChanged={};project->setDialogParent(nullptr);}
    project=&page;const juce::Component::SafePointer<ProjectToolbarComponent> safe(this);
    // A hidden tab may have no native peer. Keep global Open/close prompts
    // associated with the visible strip and its owning application window.
    page.setDialogParent(this);page.setToolbarManaged(true);
    page.onPresentationChanged=[safe]{if(safe)safe->refresh();};refresh();
}
void ProjectToolbarComponent::refresh()
{
    if(!project)return;
    const auto title=project->getSummary(),message=project->getStatus();
    if(summary.getText()!=title)summary.setText(title,juce::dontSendNotification);
    const auto brief=message.upToFirstOccurrenceOf(juce::String::fromUTF8(" (수정됨: "),false,false);
    if(status.getText()!=brief)status.setText(brief,juce::dontSendNotification);
    summary.setTooltip(title+"\n"+message);status.setTooltip(message);
    resized();
    summary.setColour(juce::Label::textColourId,theme.ink());
    for(auto* button:{&open,&save,&saveAs,&details})button->setEnabled(project->actionsAvailable());
    const bool showCancel=project->cancellationAvailable();
    if(cancel.isVisible()!=showCancel){cancel.setVisible(showCancel);resized();}
}
void ProjectToolbarComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme.bar());
    if(auto* logo=theme.dark?darkLogo.get():lightLogo.get())
        logo->drawWithin(g,{13.f,6.f,118.f,22.f},juce::RectanglePlacement::centred,1.f);
}
void ProjectToolbarComponent::resized()
{
    auto area=getLocalBounds().reduced(6,3).withTrimmedLeft(136);
    if(cancel.isVisible())cancel.setBounds(area.removeFromRight(76));
    const auto font=ui::StudioTheme::font(15.f,"SemiBold");
    summary.setFont(font);
    const int nameWidth=juce::roundToInt(juce::GlyphArrangement::getStringWidth(font,summary.getText()))+20;
    summary.setBounds(area.removeFromLeft(std::min(std::max(48,area.getWidth()-172),std::min(350,nameWidth))));
    summary.setMinimumHorizontalScale(1.f);
    for(auto* button:{&details,&open,&save,&saveAs})
        button->setBounds(area.removeFromLeft(button==&saveAs?30:button==&details?56:44));
    status.setBounds(area.getWidth()>100?area.withTrimmedLeft(10):juce::Rectangle<int>{});
}
}
