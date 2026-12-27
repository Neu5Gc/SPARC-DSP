#pragma once
#include "../../../measurement/Ui/Common/StudioCards.h"
#include "Ui/MainWindow/StudioTheme.h"
#include "Spatialization/Scene.h"
#include "UiTheme.h"
#include <cmath>

namespace xtc::spatial
{
// The canvas and inspector edit one draft. Neither prepares nor installs DSP.
class SceneInputEditor final : public juce::Component
{
public:
    SceneInputEditor(SceneSettings initial,int capacity,bool sideFirst,std::function<void(const SceneSettings&)> changed)
        :settings(std::move(initial)),inputs(capacity),apply(std::move(changed)),canvas(*this)
    {
        if(settings.sources.empty())settings.sources=pcmScene(inputs,sideFirst);
        setComponentID("scene.editor");
        title.setText(juce::String::fromUTF8("입력 장면 · 소스를 선택하고 배치하세요"),juce::dontSendNotification);
        title.setFont(juce::FontOptions(18,juce::Font::bold));
        hint.setText(juce::String::fromUTF8("위에서 본 방향 · 앞쪽이 위 · +방위각은 왼쪽. 드래그는 방위각만 바꿉니다. 고도는 숫자로 입력하세요."),juce::dontSendNotification);
        for(auto* c:std::initializer_list<juce::Component*>{&title,&hint,&canvas,&inspectorView,&status,&save,&add,&remove})addAndMakeVisible(c);
        inspectorView.setViewedComponent(&inspector,false);inspectorView.setScrollBarsShown(true,false);
        for(auto* c:std::initializer_list<juce::Component*>{&sourceLabel,&source,&identity,&input,&kind,&redirect})inspector.addAndMakeVisible(c);
        const char* sectionIds[]{"position","source","bass"};
        const juce::String sectionNames[]{juce::String::fromUTF8("위치"),juce::String::fromUTF8("소스 속성"),juce::String::fromUTF8("전체 저역")};
        for(size_t i=0;i<sections.size();++i)
        {
            auto& button=sections[i];inspector.addAndMakeVisible(button);button.setButtonText(sectionNames[i]);
            button.setComponentID("scene.section."+juce::String(sectionIds[i]));button.setTitle(sectionNames[i]);
            button.onClick=[this,i]{selectInspectorSection((int)i);};ui::styleSecondaryButton(button);
        }
        source.setComponentID("scene.source");input.setComponentID("scene.input");kind.setComponentID("scene.kind");
        sourceLabel.setText(juce::String::fromUTF8("선택 소스"),juce::dontSendNotification);
        sourceLabel.setFont(juce::FontOptions(16.f,juce::Font::bold));
        source.setTitle(juce::String::fromUTF8("선택한 입력 소스"));input.setTitle(juce::String::fromUTF8("PCM 입력 채널"));kind.setTitle(juce::String::fromUTF8("소스 역할"));
        identity.setJustificationType(juce::Justification::centredLeft);
        for(int i=0;i<inputs;++i)input.addItem("PCM "+juce::String(i+1),i+1);
        kind.addItem("BED",1);kind.addItem("Object",2);kind.addItem("LFE",3);
        const char* ids[]{"azimuth","elevation","distance","gain","spread"};
        const juce::String names[]{juce::String::fromUTF8("방위각 (°)"),juce::String::fromUTF8("고도 (°)"),juce::String::fromUTF8("거리 (m)\n설명용"),juce::String::fromUTF8("게인 (배율)"),juce::String::fromUTF8("방향 퍼짐\n(0–1)")};
        const double lo[]{-180,-90,.05,0,0},hi[]{180,90,1000,4,1};
        for(size_t i=0;i<values.size();++i)
        {
            labels[i].setText(names[i],juce::dontSendNotification);inspector.addAndMakeVisible(labels[i]);
            auto& slider=values[i];inspector.addAndMakeVisible(slider);slider.setComponentID("scene."+juce::String(ids[i]));
            slider.setRange(lo[i],hi[i],.01);
            slider.setSliderStyle(i<2?juce::Slider::LinearHorizontal:juce::Slider::IncDecButtons);
            slider.setTextBoxStyle(i<2?juce::Slider::TextBoxRight:juce::Slider::TextBoxLeft,false,i<2?68:90,28);
            if(i<2)
            {
                inspector.addChildComponent(numbers[i]);
                numbers[i].setEditable(true,true);
                numbers[i].setJustificationType(juce::Justification::centred);
                numbers[i].onTextChange=[this,i]
                {
                    auto& v=values[i];
                    if(!syncing&&v.isEnabled())v.setValue(numbers[i].getText().getDoubleValue(),juce::sendNotificationSync);
                    syncAngles();
                };
            }
            if(i<2)slider.setTextValueSuffix(juce::String::fromUTF8("°"));
            slider.setTitle(names[i]);slider.onValueChange=[this]{editSelected();};
        }
        const juce::String bassNames[]{juce::String::fromUTF8("크로스오버\n(Hz)"),juce::String::fromUTF8("LFE 저역통과\n(Hz)"),juce::String::fromUTF8("헤드폰+SUB\n혼합")};
        for(size_t i=0;i<bass.size();++i)
        {
            bassLabels[i].setText(bassNames[i],juce::dontSendNotification);inspector.addAndMakeVisible(bassLabels[i]);
            auto& slider=bass[i];inspector.addAndMakeVisible(slider);slider.setRange(i<2?20:0,i<2?500:2,.01);slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,80,28);
            slider.setTitle(bassNames[i]);slider.onValueChange=[this]{if(syncing)return;settings.crossoverHz=bass[0].getValue();settings.lfeLowpassHz=bass[1].getValue();settings.headphoneBassMix=bass[2].getValue();edited();};
        }
        redirect.setButtonText(juce::String::fromUTF8("스피커 저역을 지정된 저역 출력으로 전달"));
        redirect.onClick=[this]{if(syncing)return;settings.redirectBass=redirect.getToggleState();edited();};
        source.onChange=[this]{if(syncing)return;cancelDrag();selected=source.getSelectedId()-1;syncInspector();canvas.repaint();};
        input.onChange=kind.onChange=[this]{editSelected();};
        add.onClick=[this]{if(!editable||settings.sources.size()>=32)return;cancelDrag();SceneSource s;s.id="Source-"+juce::Uuid().toString().substring(0,8);s.kind=SceneSourceKind::object;settings.sources.push_back(s);selected=(int)settings.sources.size()-1;refreshSources();edited();};
        remove.onClick=[this]{if(!editable||settings.sources.size()<=1||!hasSelection())return;cancelDrag();settings.sources.erase(settings.sources.begin()+selected);selected=std::min(selected,(int)settings.sources.size()-1);refreshSources();edited();};
        save.setComponentID("scene.apply");status.setComponentID("scene.status");add.setComponentID("scene.add");remove.setComponentID("scene.remove");
        save.onClick=[this]{submit();};
        for(auto* button:{&save,&add,&remove})ui::styleSecondaryButton(*button);
        for(size_t i=0;i<4;++i)
        {
            auto& step=nudge[i];inspector.addChildComponent(step);
            step.setButtonText(studio::tr(i%2?"+":"−"));
            step.setTitle(labels[i/2].getText()+step.getButtonText());
            step.onClick=[this,i]{auto& v=values[i/2];if(v.isEnabled())v.setValue(v.getValue()+(i%2?.1:-.1),juce::sendNotificationSync);};
        }
        selectInspectorSection(0);refreshSources();setSize(1000,650);ui::applyThemeRecursively(*this);
    }
    void setImmediateApply(bool value){immediate=value;save.setVisible(!value&&editable);resized();}
    void resetPositions(bool sideFirst)
    {
        if(!editable||!isEnabled())return;
        cancelDrag();const auto defaults=pcmScene(inputs,sideFirst);
        for(auto& item:settings.sources)
        {
            const auto found=std::find_if(defaults.begin(),defaults.end(),[&](const auto& d){return d.id==item.id;});
            const auto pose=found==defaults.end()?ScenePose{}:found->pose;
            item.pose.azimuth=pose.azimuth;item.pose.elevation=pose.elevation;
        }
        syncInspector();canvas.refreshGeometry();canvas.repaint();edited();
    }
    void setCompactLayout(bool value){compact=value;resized();}
    int getPreferredContentHeight(int width) const
    {
        if(width<560)return std::min(340,std::max(180,width-20))+(compact?400:460);
        // Reserve only the useful map size and existing control chrome. A wide
        // parent does not stretch this editor to consume its remaining height.
        if(width>=720)return std::clamp(width-336,360,440)+(compact?128:213);
        return 420;
    }
    void focusOfChildComponentChanged(FocusChangeType) override
    {if(auto* focused=juce::Component::getCurrentlyFocusedComponent();focused&&isParentOf(focused))revealControl(*focused);}
    // Called only from the control path. Decoder-owned poses are never copied
    // into this editable PCM draft or presented as a fabricated object count.
    void setScene(SceneSettings next,int capacity,bool sideFirst,bool canEdit)
    {
        cancelDrag();inputs=capacity;editable=canEdit;settings=std::move(next);
        title.setText(editable?juce::String::fromUTF8("입력 소스 배치"):juce::String::fromUTF8("입력 장면 · 읽기 전용"),juce::dontSendNotification);
        hint.setText(editable?juce::String::fromUTF8("드래그로 방위각을 바꾸세요. 고도는 위치에서 입력합니다."):juce::String::fromUTF8("채널과 객체의 위치는 입력 신호에서 결정됩니다. 수신 여부는 실시간 입력에서 확인하세요."),juce::dontSendNotification);
        inspectorView.setVisible(editable);add.setVisible(editable);remove.setVisible(editable);save.setVisible(editable&&!immediate);
        if(editable&&settings.sources.empty())settings.sources=pcmScene(inputs,sideFirst);
        if(!editable)settings.sources.clear();
        input.clear(juce::dontSendNotification);for(int i=0;i<inputs;++i)input.addItem("PCM "+juce::String(i+1),i+1);
        selected=std::clamp(selected,0,std::max(0,(int)settings.sources.size()-1));refreshSources();
        status.setText(editable?juce::String():juce::String::fromUTF8("이 입력의 채널·객체 위치는 디코더/메타데이터가 소유합니다. 실제 수신 신호는 현재 입력 모니터에서 확인하세요. 여기서 임의 위치를 만들지 않습니다."),juce::dontSendNotification);
    }
    std::function<void(const SceneSource*)> selectionChanged;
    void publishSelection()
    {
        syncAngles();if(selectionChanged)selectionChanged(hasSelection()?&settings.sources[(size_t)selected]:nullptr);
    }
    const SceneSettings& draft() const noexcept{return settings;}
    bool isSceneEditable() const noexcept{return editable;}
    bool keyPressed(const juce::KeyPress& key) override
    {if(key==juce::KeyPress::escapeKey&&dragging){cancelDrag();return true;}return false;}
    void enablementChanged() override { if(!isEnabled())cancelDrag(); }
    void syncAngles()
    {
        for(size_t i=0;i<2;++i)
        {
            numbers[i].setText(juce::String(values[i].getValue(),1)+studio::tr("°"),juce::dontSendNotification);
            numbers[i].setEnabled(editable&&hasSelection());
        }
    }
    // The overhead room view and the legacy canvas edit the same draft.
    bool beginPlanDrag(const juce::String& id)
    {
        if(!planInspector||!editable||!isEnabled())return false;
        for(size_t i=0;i<settings.sources.size();++i)
        {
            auto& item=settings.sources[i];
            if(item.kind==SceneSourceKind::lfe||juce::String(item.id)!=id)continue;
            cancelDrag();selected=int(i);source.setSelectedId(selected+1,juce::dontSendNotification);
            syncInspector();dragStart=item.pose;dragging=true;dragMoved=false;
            return true;
        }
        return false;
    }
    void movePlanSource(juce::Point<float> delta){canvas.dragDelta(delta);}
    void finishPlanDrag()
    {
        if(!dragging)return;
        dragging=false;
        if(dragMoved&&editable&&isEnabled())edited();
    }
    void setInspectorOnly(bool value,bool plan=false)
    {
        if(inspectorOnly==value&&planInspector==plan)return;
        cancelDrag();
        inspectorOnly=value;planInspector=plan;
        for(int i=0;i<2;++i)values[i].setTextBoxStyle(value?juce::Slider::NoTextBox:juce::Slider::TextBoxRight,false,68,28);
        if(value)selectInspectorSection(0);else resized();
    }
    void paint(juce::Graphics& g) override
    {
        if(inspectorOnly||planInspector)ui::StudioTheme::card(g,getLocalBounds(),{});
        else g.fillAll(ui::cardColour());
    }
    void resized() override
    {
        const bool stacked=getWidth()<560;
        auto a=getLocalBounds().reduced(compact?10:16);title.setBounds(a.removeFromTop(stacked?48:compact?24:30));hint.setBounds(a.removeFromTop(stacked?48:compact?26:45));
        auto footer=a.removeFromBottom(compact?30:36);const bool narrowFooter=footer.getWidth()<410;
        if(!immediate)save.setBounds(footer.removeFromRight(narrowFooter?footer.getWidth()/3:140));
        add.setBounds(footer.removeFromLeft(narrowFooter?footer.getWidth()/2:125));remove.setBounds(footer.removeFromLeft(narrowFooter?footer.getWidth():145));
        status.setBounds(a.removeFromBottom(compact?24:62));a.removeFromBottom(compact?4:8);
        if(stacked)
        {
            const int side=std::min(340,std::max(180,std::min(a.getWidth(),a.getHeight())));auto map=a.removeFromTop(side);canvas.setBounds(map.withSizeKeepingCentre(side,side));a.removeFromTop(12);
            inspectorView.setBounds(a);
        }
        else
        {
            const int inspectorWidth=std::min(compact?300:320,std::max(280,a.getWidth()/3));inspectorView.setBounds(a.removeFromRight(inspectorWidth));a.removeFromRight(16);
            const int side=std::min(a.getWidth(),a.getHeight());canvas.setBounds(compact?a.withSizeKeepingCentre(side,side):a);
        }
        if(planInspector)
        {
            auto pane=getLocalBounds().reduced(14,10);
            title.setBounds(pane.removeFromTop(25));
            hint.setBounds({});canvas.setBounds({});
            auto buttons=pane.removeFromBottom(40);
            add.setBounds(buttons.removeFromLeft(buttons.getWidth()/2).reduced(2,0));
            remove.setBounds(buttons.reduced(2,0));
            status.setBounds(pane.removeFromBottom(34));
            inspectorView.setBounds(pane);
        }
        if(inspectorOnly)
        {
            for(auto* c:std::initializer_list<juce::Component*>{&canvas,&title,&hint,&add,&remove,&status})c->setBounds({});
            inspectorView.setBounds(getLocalBounds().reduced(10,8));
            if(!editable){hint.setBounds(getLocalBounds().reduced(15));}
        }

        // Size to the active purpose, so the default position editor has no
        // unused scroll range. Secondary sections retain vertical scrolling.
        for(auto& b:nudge)b.setVisible(inspectorOnly);
        for(auto& b:sections)b.setVisible(!inspectorOnly);
        identity.setVisible(!inspectorOnly);
        if(inspectorOnly)
        {
            inspector.setSize(std::max(1,inspectorView.getWidth()),198);
            auto col=inspector.getLocalBounds().reduced(5,2);
            auto head=col.removeFromTop(40);sourceLabel.setBounds(head.removeFromLeft(84));source.setBounds(head);
            for(size_t i=0;i<2;++i)
            {
                col.removeFromTop(6);
                auto line=col.removeFromTop(40);
                nudge[i*2+1].setBounds(line.removeFromRight(40));
                auto number=line.removeFromRight(80);
                nudge[i*2].setBounds(line.removeFromRight(40));labels[i].setBounds(line);
                auto slider=col.removeFromTop(30);
                values[i].setBounds(slider);
                numbers[i].setBounds(number);
                numbers[i].setVisible(true);
            }
            return;
        }
        for(auto& n:numbers)n.setVisible(false);
        const int contentHeight=inspectorSection==0?220:inspectorSection==1?312:322;
        inspector.setSize(std::max(1,inspectorView.getMaximumVisibleWidth()),contentHeight);
        // A newly needed scrollbar can reduce the usable width after setSize.
        inspector.setSize(std::max(1,inspectorView.getMaximumVisibleWidth()),contentHeight);
        auto r=inspector.getLocalBounds().reduced(4);auto selection=r.removeFromTop(40);
        sourceLabel.setBounds(selection.removeFromLeft(82));
        source.setBounds(selection);r.removeFromTop(8);
        auto row=r.removeFromTop(40);
        for(size_t i=0;i<sections.size();++i){const int w=row.getWidth()/(int)(sections.size()-i);sections[i].setBounds(row.removeFromLeft(w).reduced(1,0));}
        r.removeFromTop(4);identity.setBounds(r.removeFromTop(48));
        const auto placeValue=[&](size_t i){auto line=r.removeFromTop(36);labels[i].setBounds(line.removeFromLeft(i<2?74:112));values[i].setBounds(line);};
        if(inspectorSection==0){placeValue(0);placeValue(1);}
        else if(inspectorSection==1)
        {
            row=r.removeFromTop(44);input.setBounds(row.removeFromLeft(row.getWidth()/2).reduced(2));kind.setBounds(row.reduced(2));r.removeFromTop(8);
            for(size_t i=2;i<values.size();++i)placeValue(i);
        }
        else
        {
            redirect.setBounds(r.removeFromTop(52));
            for(size_t i=0;i<bass.size();++i){row=r.removeFromTop(40);bassLabels[i].setBounds(row.removeFromLeft(112));bass[i].setBounds(row);}
        }
    }
private:
    friend struct UnifiedSceneTestAccess;
    void selectInspectorSection(int next)
    {
        inspectorSection=std::clamp(next,0,2);
        for(size_t i=0;i<sections.size();++i)sections[i].setToggleState((int)i==inspectorSection,juce::dontSendNotification);
        input.setVisible(inspectorSection==1);kind.setVisible(inspectorSection==1);
        for(size_t i=0;i<values.size();++i){const bool visible=i<2?inspectorSection==0:inspectorSection==1;values[i].setVisible(visible);labels[i].setVisible(visible);}
        redirect.setVisible(inspectorSection==2);
        for(size_t i=0;i<bass.size();++i){bass[i].setVisible(inspectorSection==2);bassLabels[i].setVisible(inspectorSection==2);}
        const char* descriptions[]{"방위각 +는 왼쪽, 고도 +는 위쪽", "거리는 설명용, 퍼짐은 방향 분산", "장면 전체 · 모든 소스에 적용\n저역 출력과 헤드폰 혼합"};
        identity.setText(juce::String::fromUTF8(descriptions[inspectorSection]),juce::dontSendNotification);
        inspectorView.setViewPosition(0,0);resized();
        if(auto* focused=juce::Component::getCurrentlyFocusedComponent();focused&&inspector.isParentOf(focused)&&!focused->isShowing()&&isShowing())
            sections[(size_t)inspectorSection].grabKeyboardFocus();
    }
    void revealControl(juce::Component& target)
    {
        const auto contains=[&](juce::Component& c){return &c==&target||c.isParentOf(&target);};
        for(size_t i=0;i<values.size();++i)if(contains(values[i])&&inspectorSection!=(i<2?0:1))selectInspectorSection(i<2?0:1);
        if((contains(input)||contains(kind))&&inspectorSection!=1)selectInspectorSection(1);
        for(auto& control:bass)if(contains(control)&&inspectorSection!=2)selectInspectorSection(2);
        if(contains(redirect)&&inspectorSection!=2)selectInspectorSection(2);
        for(auto* parent=target.getParentComponent();parent;parent=parent->getParentComponent())if(auto* view=dynamic_cast<juce::Viewport*>(parent))
        {
            auto* content=view->getViewedComponent();if(!content)continue;
            const auto bounds=content->getLocalArea(&target,target.getLocalBounds());const auto visible=view->getViewArea();
            if(!visible.contains(bounds))view->setViewPosition(view->getViewPositionX(),bounds.getBottom()>visible.getBottom()?bounds.getBottom()-visible.getHeight():bounds.getY());
        }
    }
    bool hasSelection() const{return selected>=0&&selected<(int)settings.sources.size();}
    void refreshSources()
    {
        syncing=true;source.clear(juce::dontSendNotification);
        for(size_t i=0;i<settings.sources.size();++i)source.addItem(settings.sources[i].id,(int)i+1);
        source.setSelectedId(hasSelection()?selected+1:0,juce::dontSendNotification);syncing=false;
        syncInspector();canvas.refreshGeometry();canvas.repaint();
    }
    void syncInspector()
    {
        syncing=true;
        if(hasSelection())
        {
            const auto& s=settings.sources[(size_t)selected];input.setSelectedId(s.input+1,juce::dontSendNotification);kind.setSelectedId((int)s.kind+1,juce::dontSendNotification);
            const double v[]{s.pose.azimuth,s.pose.elevation,s.pose.distance,s.gain,s.spread};for(size_t i=0;i<values.size();++i)values[i].setValue(v[i],juce::dontSendNotification);
        }
        redirect.setToggleState(settings.redirectBass,juce::dontSendNotification);bass[0].setValue(settings.crossoverHz,juce::dontSendNotification);bass[1].setValue(settings.lfeLowpassHz,juce::dontSendNotification);bass[2].setValue(settings.headphoneBassMix,juce::dontSendNotification);
        source.setEnabled(editable);input.setEnabled(editable&&hasSelection());kind.setEnabled(editable&&hasSelection());
        for(auto& value:values)value.setEnabled(editable&&hasSelection());for(auto& value:bass)value.setEnabled(editable);
        redirect.setEnabled(editable);add.setEnabled(editable&&settings.sources.size()<32);remove.setEnabled(editable&&settings.sources.size()>1);save.setEnabled(editable);syncing=false;publishSelection();
    }
    void editSelected()
    {
        if(syncing||!editable||!hasSelection())return;cancelDrag();auto& s=settings.sources[(size_t)selected];
        s.input=input.getSelectedId()-1;s.kind=(SceneSourceKind)(kind.getSelectedId()-1);
        s.pose={values[0].getValue(),values[1].getValue(),values[2].getValue()};s.gain=(float)values[3].getValue();s.spread=(float)values[4].getValue();
        // A manually authored role cannot retain an AVR BED-only direct binding.
        if(s.kind!=SceneSourceKind::bed)s.directPort=-1;
        canvas.refreshGeometry();canvas.repaint();publishSelection();edited();
    }
    void edited(){if(immediate)submit();else status.setText(juce::String::fromUTF8("아직 적용하지 않은 입력 장면입니다. 장면 적용으로 준비를 요청하세요."),juce::dontSendNotification);}
    bool submit()
    {
        if(!editable||!isEnabled())return false;juce::String why;
        if(!validateScene(settings,inputs,why)){status.setText(why,juce::dontSendNotification);return false;}
        const juce::Component::SafePointer<SceneInputEditor> safe(this);
        if(apply)apply(settings);
        if(!safe)return true;
        status.setText(juce::String::fromUTF8("장면 변경을 자동 준비 대기열에 넣었습니다. 기존 재생은 준비가 끝날 때까지 유지됩니다. 렌더러 상태를 확인하세요."),juce::dontSendNotification);return true;
    }
    void cancelDrag()
    {
        if(!dragging)return;dragging=false;if(hasSelection())settings.sources[(size_t)selected].pose=dragStart;
        syncInspector();canvas.refreshGeometry();canvas.repaint();
    }
    class Canvas final : public juce::Component
    {
    public:
        explicit Canvas(SceneInputEditor& e):owner(e){setComponentID("scene.canvas");setWantsKeyboardFocus(true);setTitle(juce::String::fromUTF8("입력 장면 방향 캔버스"));}
        void resized() override{refreshGeometry();}
        void refreshGeometry()
        {
            const auto a=getLocalBounds().toFloat().reduced(28);centre=a.getCentre();radius=std::max(1.f,std::min(a.getWidth(),a.getHeight())*.46f);nodes.clear();
            for(const auto& s:owner.settings.sources){const double az=s.pose.azimuth*juce::MathConstants<double>::pi/180.;nodes.push_back(s.kind==SceneSourceKind::lfe?juce::Point<float>(32.f,(float)getHeight()-60.f):centre+juce::Point<float>((float)-std::sin(az)*radius,(float)-std::cos(az)*radius));}
        }
        void mouseDown(const juce::MouseEvent& event) override
        {
            if(!owner.editable||!isEnabled())return;if(isShowing())grabKeyboardFocus();int hit=-1;float best=22;
            for(size_t i=0;i<nodes.size();++i){const auto d=nodes[i].getDistanceFrom(event.position);if(d<best){best=d;hit=(int)i;}}
            if(hit<0)return;owner.cancelDrag();owner.selected=hit;owner.source.setSelectedId(hit+1,juce::dontSendNotification);owner.syncInspector();repaint();
            // LFE is non-directional. Selecting it exposes its real numeric
            // metadata, but dragging never pretends to spatialize its bass.
            if(owner.settings.sources[(size_t)hit].kind==SceneSourceKind::lfe)return;
            owner.dragStart=owner.settings.sources[(size_t)hit].pose;owner.dragging=true;owner.dragMoved=false;
        }
        void mouseDrag(const juce::MouseEvent& event) override
        {if(!owner.dragging||!owner.editable||!isEnabled())return;dragTo(event.position);}
        void dragTo(juce::Point<float> point)
        {
            dragDelta(point-centre);
        }
        void dragDelta(juce::Point<float> d)
        {
            if(!owner.dragging||!owner.hasSelection()||d.getDistanceFromOrigin()<8)return;
            owner.dragMoved=true;owner.settings.sources[(size_t)owner.selected].pose.azimuth=std::atan2(-d.x,-d.y)*180./juce::MathConstants<double>::pi;
            owner.syncInspector();refreshGeometry();repaint();
        }
        void mouseUp(const juce::MouseEvent&) override{owner.finishPlanDrag();}
        bool keyPressed(const juce::KeyPress& key) override{return owner.keyPressed(key);}
        void paint(juce::Graphics& g) override
        {
            g.setColour(ui::bodyColour());g.fillRoundedRectangle(getLocalBounds().toFloat(),10);g.setColour(ui::borderColour());
            g.drawEllipse(centre.x-radius,centre.y-radius,2*radius,2*radius,1);g.drawLine(centre.x-radius-15,centre.y,centre.x+radius+15,centre.y);g.drawLine(centre.x,centre.y-radius-15,centre.x,centre.y+radius+15);
            g.setColour(ui::textColour());g.setFont(15.f);g.drawText(juce::String::fromUTF8("앞"),getWidth()/2-30,8,60,24,juce::Justification::centred);
            g.drawEllipse(centre.x-10,centre.y-13,20,26,2);g.drawLine(centre.x,centre.y-13,centre.x,centre.y-23,2);
            if(!owner.editable){g.drawFittedText(juce::String::fromUTF8("수신 장면 · 메타데이터 읽기 전용\n입력 신호는 모니터에서 확인하세요"),getLocalBounds().reduced(24),juce::Justification::centred,3);return;}
            for(size_t i=0;i<nodes.size();++i)
            {
                const auto p=nodes[i];const bool isSelected=(int)i==owner.selected;g.setColour(isSelected?ui::signalColour():ui::accentColour());
                g.fillEllipse(p.x-8,p.y-8,16,16);if(isSelected){g.setColour(ui::signalColour());g.drawEllipse(p.x-13,p.y-13,26,26,2);}
                g.setColour(ui::textColour());const auto& s=owner.settings.sources[i];g.drawText(s.id+(s.kind==SceneSourceKind::lfe?" · LFE":s.kind==SceneSourceKind::object?" · Object":" · BED"),(int)p.x-52,(int)p.y+14,104,23,juce::Justification::centred);
            }
            g.setColour(ui::textColour());g.setFont(15.f);g.drawText(juce::String::fromUTF8("PCM 초기 방향 · LFE는 비방향 · 실시간 객체 수 아님"),8,getHeight()-29,getWidth()-16,24,juce::Justification::centred);
        }
        SceneInputEditor& owner;juce::Point<float> centre;float radius=1;std::vector<juce::Point<float>> nodes;
    };
    SceneSettings settings;int inputs;std::function<void(const SceneSettings&)> apply;Canvas canvas;
    std::array<studio::Button,4> nudge;
    std::array<juce::Label,2> numbers;
    bool planInspector=false;
    bool inspectorOnly=false,compact=false,immediate=false,editable=true,syncing=false,dragging=false,dragMoved=false;int selected=0,inspectorSection=0;ScenePose dragStart;
    juce::Component inspector;juce::Viewport inspectorView;juce::ComboBox source,input,kind;std::array<juce::TextButton,3> sections;
    juce::Label title,hint,sourceLabel,identity,status;std::array<juce::Label,5> labels;std::array<juce::Slider,5> values;
    std::array<juce::Label,3> bassLabels;std::array<juce::Slider,3> bass;juce::ToggleButton redirect;
    juce::TextButton save{juce::String::fromUTF8("장면 적용")},add{juce::String::fromUTF8("소스 추가")},remove{juce::String::fromUTF8("선택 소스 삭제")};
};
}
