#include "SpatialRendererComponent.h"

#include "Audio/Spatial/PreparedBrirSourceCache.h"
#include "Spatialization/SphericalHrtfBank.h"
#include "SceneInputEditor.h"
#include "ListeningRoomProjection.h"
#include "Ui/Xtc/GeneratorSettingsComponent.h"
#include "SpatialImpulseImportComponent.h"
#include "InlineFeatureHost.h"
#include "UiTheme.h"
#include <cmath>
#include <utility>
#include <vector>

namespace xtc::spatial
{
namespace
{
// The native renderer validates routing-only input. Keep the editable upmix
// selection and the per-cell FIR assignments in the configuration we submit.
SpatialConfiguration nativeValidationInput(SpatialConfiguration value)
{
    value.upmixMode=UpmixMode::routingOnly;
    value.upmixBypassed=false;
    return value;
}

// A source-editor refresh must not erase pending field controls. Only replace a
// control when its corresponding source value changes, or the Project is locked.
template <typename Control,typename Value,typename Setter>
void syncControl(Control& control,Value value,bool force,Setter setter)
{
    const juce::Identifier key("renderer.sourceValue");
    const juce::var latest(value);auto& properties=control.getProperties();
    if(force||!properties.contains(key)||properties[key]!=latest)
    {setter();properties.set(key,latest);}
}
}
class StudioPlaybackPanel final : public juce::Component
{
    juce::ComboBox& processing;
    SpatialRendererComponent& renderer;
public:
    studio::Button restore{"소스 위치 초기화"};
    juce::ComboBox downmix;
    static constexpr int preferredHeight=236;
    StudioPlaybackPanel(juce::ComboBox& mode,SpatialRendererComponent& r):processing(mode),renderer(r)
    {
        addAndMakeVisible(processing);addAndMakeVisible(restore);addAndMakeVisible(downmix);
        ui::styleComboBox(downmix);
        downmix.addItem(studio::tr("스테레오"),1);
        downmix.addItem(studio::tr("멀티채널 다운믹스"),2);
        downmix.onChange=[this]{renderer.editDownmix(downmix.getSelectedId()==2);};
    }
    void paint(juce::Graphics& g) override
    {
        auto area=getLocalBounds();
        studio::card(g,area.removeFromTop(178),studio::tr("재생 방식 및 다운믹스"));
        studio::text(g,studio::tr("재생 방식"),{18,42,160,22});
        studio::text(g,studio::tr("다운믹스"),{18,102,160,22});

    }
    void resized() override
    {
        const auto state=renderer.listeningSelection();
        downmix.setSelectedId(state.stereo?1:2,juce::dontSendNotification);
        downmix.setEnabled(state.editable&&!state.bedDirect&&!state.spatialBypassed&&(state.headphones||state.xtc||state.stereoXtc));
        auto area=getLocalBounds().reduced(18,0);
        processing.setBounds(area.withY(65).withHeight(40));downmix.setBounds(area.withY(126).withHeight(40));
        restore.setBounds(0,preferredHeight-41,getWidth(),40);
    }
};
void SpatialRendererComponent::setupStudioControls()
{
    auto controls=std::make_unique<StudioPlaybackPanel>(processing,*this);
    controls->restore.onClick=[this]{if(sceneEditor)sceneEditor->resetPositions(configuration.directPcmSideSurround);};
    studioPlayback=std::move(controls);
    panel.addChildComponent(*studioPlayback);
}
class SpatialRendererComponent::SceneView final : private juce::Timer, public juce::Component, public juce::SettableTooltipClient
{
public:
    LiveSourcePort* livePort=nullptr;
    std::array<ListeningRoomProjection::Trail,32> trails{};
    std::uint64_t epoch=0;
    ~SceneView() override {stopTimer();}
    void visibilityChanged() override {updateTimer();}
    void parentHierarchyChanged() override {updateTimer();}
    void updateTimer()
    {
        if(isShowing()&&livePort)
        {
            if(!isTimerRunning())
            {
                LiveSources stale;
                livePort->take(stale);
                startTimerHz(30);
            }
        }
        else {stopTimer();trails={};}
    }
    void timerCallback() override
    {
        LiveSources frame;
        const bool received=livePort->take(frame);
        bool dirty=false;
        if(received&&epoch!=frame.epoch){epoch=frame.epoch;trails={};dirty=true;}
        for(size_t i=0;i<trails.size();++i)
        {
            auto& trail=trails[i];
            dirty|=trail.count>0;
            trail.advance(frame.slots[i]);
            dirty|=trail.count>0;
        }
        if(dirty)repaint();
    }
    int activeAngle=0;
    std::function<void(bool)> topChanged;
    void highlight(int index)
    {
        activeAngle=index;
        if(topChanged)topChanged(index==1);
    }
    void selectAngle(int i)
    {
        if(i==0)room.reset();
        else
        {
            room.yaw=i==3?juce::MathConstants<double>::halfPi:0;
            room.pitch=i==1?juce::MathConstants<double>::halfPi:0;
        }
        highlight(i);updateLayout();
    }
    struct Gizmo final : juce::Component
    {
        SceneView& owner;
        explicit Gizmo(SceneView& v):owner(v){setMouseCursor(juce::MouseCursor::PointingHandCursor);}
        juce::Point<float> tip(int i) const
        {
            const auto& camera=owner.room;
            const double e=camera.extent;
            // Room coordinates use Y for height. Display Z up, Y forward.
            const auto p=camera.project({i==3?e:0,i==1?e:0,i==2?e:0})-camera.bounds.getCentre();
            const auto length=p.getDistanceFromOrigin();
            if(length<.01f)return {54,54};
            const auto radius=juce::jlimit(0.f,38.f,float(54*length/camera.sceneScale()));
            return {54.f+radius*p.x/length,54.f+radius*p.y/length};
        }
        void paint(juce::Graphics& g) override
        {
            if(owner.room.sceneScale()<=0)return;
            g.setColour(ui::cardColour().withAlpha(.88f));g.fillEllipse(1,1,106,106);
            const juce::uint32 colours[]={0xff2366ba,0xff128055,0xffbf3c45};
            for(int i=1;i<=3;++i)
            {
                g.setColour(juce::Colour(colours[i-1]));
                g.drawLine({{54,54},tip(i)},2.f);
            }
            for(int i=1;i<=3;++i)
            {
                auto b=juce::Rectangle<float>(26,26).withCentre(tip(i));
                g.setColour(juce::Colour(colours[i-1]));g.fillEllipse(b);
                g.setColour(juce::Colours::white);g.setFont(juce::FontOptions(15.f,juce::Font::bold));
                g.drawText(juce::String::charToString(" ZYX"[i]),b,juce::Justification::centred);
            }
        }
        void mouseDown(const juce::MouseEvent& e) override
        {
            int selected=0;
            float distance=17.f;
            for(int i=1;i<=3;++i)
                if(auto d=e.position.getDistanceFrom(tip(i));d<distance){selected=i;distance=d;}
            if(selected)owner.selectAngle(selected);
        }
        void mouseDoubleClick(const juce::MouseEvent&) override {owner.selectAngle(0);}
    } gizmo{*this};
    SceneView()
    {
        setComponentID("renderer.responseDirections.readOnly");
        addAndMakeVisible(gizmo);
        setTitle(juce::String::fromUTF8("청취실 배치"));
        setDescription(juce::String::fromUTF8("방향키 또는 드래그로 회전, Home 또는 더블클릭으로 초기화"));
        setWantsKeyboardFocus(true);
        setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    }
    struct Point
    {
        juce::String id;
        double azimuth,elevation,distance;
        ListeningRoomProjection::Position position;
        juce::Point<float> pixel;
        juce::Rectangle<int> label;
    };
    bool compact=false;
    void selectSource(const SceneSource* source)
    {
        direction.reset();selectedId=source?juce::String(source->id):juce::String();
        if(source&&source->kind!=SceneSourceKind::lfe)
            direction=ListeningRoomProjection::fromPose(source->pose.azimuth,source->pose.elevation,1.);
        repaint();
    }
    void refresh(const SpatialConfiguration& c)
    {
        points.clear();measured=!c.virtualBrirs.empty();room.extent=1.;
        auto add=[this](const SpeakerDirection& d)
        {
            if(d.isLfe)return;
            room.extent=std::max(room.extent,d.distanceMetres);
            points.push_back({juce::String(d.id),d.azimuthDegrees,d.elevationDegrees,d.distanceMetres,
                ListeningRoomProjection::fromPose(d.azimuthDegrees,d.elevationDegrees,d.distanceMetres),{},{}});
        };
        if(measured)
        {
            const auto catalogue=channelCatalogue();
            for(const auto& b:c.virtualBrirs)
            {
                const auto index=findChannel(catalogue,b.channelId);
                if(index<0)continue;
                auto speaker=catalogue.channels[(size_t)index];
                if(b.hasMeasuredDirection){speaker.azimuthDegrees=b.azimuthDegrees;speaker.elevationDegrees=b.elevationDegrees;}
                speaker.distanceMetres=b.distanceMetres;
                add(speaker);
            }
        }
        else for(const auto& d:listeningLayoutFor(c).channels)add(d);
        room.halfRoomHeight=.68;
        for(const auto& p:points)
            room.halfRoomHeight=std::max(room.halfRoomHeight,std::abs(p.position.y)/room.extent+.18);
        updateLayout();
    }
    void resized() override
    {
        gizmo.setBounds(getWidth()-122,14,108,108);
        updateLayout();
    }
    void mouseWheelMove(const juce::MouseEvent&,const juce::MouseWheelDetails& wheel) override
    {
        room.zoom=std::clamp(room.zoom*std::exp(double(wheel.deltaY)*.65),.55,3.);
        updateLayout();
    }
    bool reviewAngle(int index)
    {
        selectAngle(0);
        const double scale=room.sceneScale();
        if(scale<=0)return false;
        auto probe=room;
        for(int az=0;az<360;az+=5)for(int el=-90;el<=90;el+=5)
        {
            probe.yaw=juce::degreesToRadians(double(az));probe.pitch=juce::degreesToRadians(double(el));
            if(probe.sceneScale()!=scale)return false;
            const auto axis=probe.project({probe.extent*std::cos(probe.yaw),0,probe.extent*std::sin(probe.yaw)});
            if(std::abs(axis.getDistanceFrom(probe.bounds.getCentre())-scale)>.001)return false;
        }
        selectAngle(index);
        for(const auto& point:points)
        {
            if(point.label.isEmpty()||!room.bounds.contains(point.label.toFloat()))return false;
            for(const auto& other:points)
                if(&point!=&other&&point.label.intersects(other.label))return false;
        }
        // Check the default room footprint where neither axis is letterboxed.
        const auto aspect=room.bounds.getWidth()/room.bounds.getHeight();
        if(index==0&&!measured&&points.size()==7&&std::abs(aspect-1.f)<.08f)
        {
            const auto side=room.project({1.10*room.extent,0,1.12*room.extent});
            const auto top=room.project({-1.10*room.extent,room.halfRoomHeight*room.extent,1.12*room.extent});
            if(2*std::abs(side.x-room.bounds.getCentreX())<.80f*room.bounds.getWidth()
                ||2*std::abs(top.y-room.bounds.getCentreY())<.80f*room.bounds.getHeight())return false;
        }
        if(index==1&&planEditor&&direction)
        {
            const auto before=sourcePoint();
            if(!planEditor->beginPlanDrag(selectedId))return false;
            planEditor->movePlanSource({90.f,-50.f});
            const bool changed=direction&&sourcePoint().getDistanceFrom(before)>1.f;
            const bool cancelled=planEditor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            if(!changed||!cancelled||!direction||sourcePoint().getDistanceFrom(before)>.01f)return false;
        }
        return room.sceneScale()==scale;
    }
    juce::Component::SafePointer<SceneInputEditor> planEditor;
    bool movingSource=false;
    juce::Point<float> sourcePoint() const
    {
        return room.project({direction->x*room.extent,direction->y*room.extent,direction->z*room.extent});
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        startYaw=room.yaw;startPitch=room.pitch;movingSource=false;
        if(activeAngle!=1||!planEditor)return;
        if(direction&&sourcePoint().getDistanceFrom(e.position)<18)
            movingSource=planEditor->beginPlanDrag(selectedId);
        if(!movingSource)
            for(const auto& node:points)
                if(node.pixel.getDistanceFrom(e.position)<18||node.label.contains(e.position.roundToInt()))
                {movingSource=planEditor->beginPlanDrag(node.id);break;}
    }
    void mouseUp(const juce::MouseEvent&) override
    {
        if(movingSource&&planEditor)planEditor->finishPlanDrag();
        movingSource=false;
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if(movingSource&&planEditor){planEditor->movePlanSource(e.position-room.bounds.getCentre());return;}
        highlight(0);
        room.yaw=startYaw+.008*e.getDistanceFromDragStartX();
        room.pitch=startPitch+.007*e.getDistanceFromDragStartY();
        updateLayout();
    }
    void mouseDoubleClick(const juce::MouseEvent&) override {room.reset();highlight(0);updateLayout();}
    bool keyPressed(const juce::KeyPress& key) override
    {
        if(key.getModifiers().isAnyModifierKeyDown())return false;
        if(key==juce::KeyPress::escapeKey&&movingSource&&planEditor)
        {movingSource=false;return planEditor->keyPressed(key);}
        if(key==juce::KeyPress::homeKey)room.reset();
        else if(key==juce::KeyPress::leftKey)room.yaw-=.12;
        else if(key==juce::KeyPress::rightKey)room.yaw+=.12;
        else if(key==juce::KeyPress::upKey)room.pitch-=.12;
        else if(key==juce::KeyPress::downKey)room.pitch+=.12;
        else return false;
        highlight(0);
        updateLayout();return true;
    }
    void mouseMove(const juce::MouseEvent& e) override
    {
        for(const auto& p:points)if(e.position.getDistanceFrom(p.pixel)<11.f||p.label.contains(e.position.roundToInt()))
        {setTooltip(p.id+"   "+juce::String(p.azimuth,1)+juce::String::fromUTF8("° / ")+juce::String(p.elevation,1)+juce::String::fromUTF8("°   ")+juce::String(p.distance,2)+" m");return;}
        setTooltip(juce::String::fromUTF8("빈 곳을 드래그하면 청취실을 돌려 봅니다. 두 번 누르면 정면 보기로 돌아갑니다."));
    }
    void paint(juce::Graphics& g) override
    {
        ui::StudioTheme::card(g,getLocalBounds(),juce::String::fromUTF8("청취 공간"));
        g.setColour(ui::textColour());
        if(room.bounds.isEmpty())return;
        g.setFont(15.f);
        g.setColour(ui::mutedTextColour());
        const auto hint=activeAngle==1&&planEditor?"소스 드래그로 방위각 변경   ·   빈 곳 드래그로 회전":"드래그로 회전   ·   휠로 확대/축소   ·   더블클릭으로 초기화";
        g.drawFittedText(studio::tr(hint),getLocalBounds().removeFromBottom(40),juce::Justification::centred,1);
        if(hasKeyboardFocus(false)){g.setColour(ui::focusColour().withAlpha(.45f));g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1),9,1);}
        g.reduceClipRegion(room.bounds.toNearestInt());
        g.setColour(ui::studioColour(0xfffafafb,0xff0e131b));
        g.fillRoundedRectangle(room.bounds,7);
        g.setColour(ui::studioDark?ui::textColour():ui::accentColour());
        room.draw(g);
        for(const auto& p:points)
        {
            room.drawDrop(g,p.position,p.id==selectedId);
            if(p.id==selectedId)
            {
                const auto axis=room.project(room.listenerCentre)-p.pixel;
                const juce::Point<float> spread(-axis.y*.28f,axis.x*.28f);
                const auto end=p.pixel+axis*.82f;
                juce::Path cone;
                cone.startNewSubPath(p.pixel);
                cone.lineTo(end-spread);cone.quadraticTo(end+axis*.14f,end+spread);cone.closeSubPath();
                g.setGradientFill(juce::ColourGradient(ui::signalColour().withAlpha(.46f),p.pixel,
                                                       ui::signalColour().withAlpha(.06f),end,false));
                g.fillPath(cone);
            }
        }
        bool listenerDrawn=false;
        for(const auto& p:points)
        {
            if(!listenerDrawn&&room.depthOf(p.position)>=room.depthOf(room.listenerCentre)){room.drawListener(g);listenerDrawn=true;}
            room.drawSpeaker(g,p.position,p.azimuth,p.elevation,p.id==selectedId);
        }
        if(!listenerDrawn)room.drawListener(g);
        if(direction&&std::none_of(points.begin(),points.end(),[&](const Point& point)
            {return point.id==selectedId&&std::abs(point.position.x/point.distance-direction->x)<.001
                &&std::abs(point.position.y/point.distance-direction->y)<.001&&std::abs(point.position.z/point.distance-direction->z)<.001;}))
        {
            // Indicate direction independently of the calibrated speaker geometry.
            const auto p=sourcePoint();
            g.setColour(ui::signalColour());
            g.drawLine(juce::Line<float>(room.project(room.listenerCentre),p),1.6f);
            g.drawEllipse(p.x-10,p.y-10,20.f,20.f,2.f);
            g.fillEllipse(p.x-3,p.y-3,6.f,6.f);
        }
        for(const auto& p:points)
        {
            if(!p.label.isEmpty()&&p.label.getCentre().toFloat().getDistanceFrom(p.pixel)>50.f)
            {
                g.setColour(ui::metaColour().withAlpha(.63f));
                g.drawLine(juce::Line<float>(p.pixel,p.label.getCentre().toFloat()).withShortenedStart(13),1.f);
            }
        }
        for(const auto& p:points)
        {
            if(!p.label.isEmpty())
            {
                const bool selected=p.id==selectedId;
                g.setColour(selected?juce::Colour(0xff0e7490):ui::accentColour());
                g.fillRoundedRectangle(p.label.toFloat(),9);
                g.setColour(juce::Colours::white);g.setFont(juce::FontOptions(15.f,juce::Font::bold));
                g.drawText(p.id,p.label,juce::Justification::centred);

            }
        }
        for(const auto& trail:trails)room.drawTrail(g,trail);
    }
private:
    juce::String selectedId;
    std::optional<ListeningRoomProjection::Position> direction;
    ListeningRoomProjection room;
    std::vector<Point> points;
    bool measured=false;
    double startYaw=0,startPitch=0;
    void updateLayout()
    {
        room.bounds=getLocalBounds().withTrimmedTop(44).withTrimmedBottom(44).reduced(5).toFloat();
        std::stable_sort(points.begin(),points.end(),[this](const Point& a,const Point& b)
        {return room.depthOf(a.position)<room.depthOf(b.position);});
        for(auto& p:points)
        {p.pixel=room.project(p.position);p.label={};}
        const auto origin=room.project(room.listenerCentre);
        const auto tip=room.project(room.gazeTip());
        const auto listener=juce::Rectangle<float>(origin,tip).expanded(float(.19*room.sceneScale()));
        for(auto& p:points)
        {
            const auto pos=p.pixel.roundToInt();
            // A side view may project multiple channels onto one pixel.
            // Search outward in screen space without moving the actual source.
            for(int ring=0;ring<8&&p.label.isEmpty();++ring)
            for(int i=0;i<16;++i)
            {
                const double angle=juce::MathConstants<double>::twoPi*i/16.;
                const juce::Rectangle<int> label(pos.x-18+juce::roundToInt((43+ring*22)*std::cos(angle)),
                    pos.y-10+juce::roundToInt((36+ring*22)*std::sin(angle)),37,20);
                if(!room.bounds.contains(label.toFloat())||listener.intersects(label.toFloat())||gizmo.getBounds().intersects(label))continue;
                bool crossesWall=false;
                for(double x:{-1.10,1.10})for(double z:{-1.12,1.12})
                {
                    const auto top=room.project({x*room.extent,room.halfRoomHeight*room.extent,z*room.extent});
                    const auto base=room.project({x*room.extent,-room.halfRoomHeight*room.extent,z*room.extent});
                    if(juce::Rectangle<float>(top,base).expanded(2).intersects(label.toFloat()))crossesWall=true;
                }
                if(crossesWall || room.overlapsAngleGuide(label.toFloat()))continue;
                const auto overlaps=[&](const Point& q)
                {
                    if(!q.label.isEmpty()&&q.label.expanded(3).intersects(label))return true;
                    const auto nodePadding=juce::jlimit(12,23,int(.17*room.sceneScale()));
                    if(label.expanded(nodePadding).contains(q.pixel.roundToInt()))return true;
                    const auto foot=room.project({q.position.x,-room.halfRoomHeight*room.extent,q.position.z});
                    const auto drop=juce::Rectangle<float>(q.pixel,foot).expanded(3.f);
                    return drop.intersects(label.toFloat());
                };
                if(std::none_of(points.begin(),points.end(),overlaps)){p.label=label;break;}
            }
        }
        repaint();
    }
};

bool SpatialRendererComponent::reviewRoomAngle(int view)
{
    return scene&&scene->isVisible()&&view>=0&&view<4&&scene->reviewAngle(view);
}

class SpatialRendererComponent::ResponseListModel final : public juce::ListBoxModel
{
public:
    explicit ResponseListModel(SpatialRendererComponent& renderer):owner(renderer){}
    int getNumRows() override {return (int)owner.configuration.virtualBrirs.size();}
    void paintListBoxItem(int row,juce::Graphics& g,int width,int height,bool selected) override
    {
        if(!juce::isPositiveAndBelow(row,getNumRows()))return;
        const auto& response=owner.configuration.virtualBrirs[(size_t)row];
        g.fillAll(selected?ui::selectionColour():ui::cardColour());
        g.setColour(ui::textColour());g.setFont(juce::FontOptions(ui::secondaryFontSize,juce::Font::bold));
        g.drawText(juce::String(response.channelId),8,2,width-16,height/2,juce::Justification::centredLeft);
        g.setColour(ui::mutedTextColour());g.setFont(juce::FontOptions(ui::captionFontSize));
        const auto path=response.stereoFile.isNotEmpty()?response.stereoFile:response.omniFile;
        g.drawText(juce::File(path).getFileName(),8,height/2,width-16,height/2-2,juce::Justification::centredLeft);
    }
    void selectedRowsChanged(int) override {owner.refreshSelectedResponse();}
private:
    SpatialRendererComponent& owner;
};

struct SpatialRendererComponent::Load
{
    std::atomic<bool> cancelled{false},ready{false};
    RendererPackage result;bool apply=false;
    juce::String expectedHash,presetId,configurationSnapshot;
    RendererInput input=RendererInput::existing;std::string direction;bool retainEq=false, useXtc=true;
    RenderDestination destination=RenderDestination::headphones;
};
void SpatialRendererComponent::attachLiveSources(LiveSourcePort& port)
{
    scene->livePort=&port;
    scene->updateTimer();
}

SpatialRendererComponent::SpatialRendererComponent(SpatialConfiguration& c):configuration(c),scene(std::make_unique<SceneView>())
{
    setComponentID("spatial.renderer");

    panel.addChildComponent(viewSwitch);
    viewSwitch.setComponentID("renderer.switchRoom");
    ui::styleSecondaryButton(viewSwitch);
    viewSwitch.setClickingTogglesState(true);
    viewSwitch.onClick=[this]{resized();};
    scene->topChanged=[this](bool top)
    {
        if(workbenchMode&&viewSwitch.getToggleState()!=top)
            viewSwitch.setToggleState(top,juce::sendNotificationSync);
    };
    addAndMakeVisible(authoringSection);ui::styleComboBox(authoringSection);
    authoringSection.setComponentID("renderer.authoringSection");authoringSection.setTitle(juce::String::fromUTF8("편집 대상 이동"));
    authoringSection.addItem(juce::String::fromUTF8("입력·응답 파일"),1);authoringSection.addItem(juce::String::fromUTF8("헤드폰 BRIR 전처리"),2);
    authoringSection.addItem(juce::String::fromUTF8("공간 모델·반사·잔향"),3);authoringSection.addItem(juce::String::fromUTF8("물리 출력 · XTC 설계"),4);
    authoringSection.setTextWhenNothingSelected(juce::String::fromUTF8("편집할 영역으로 이동"));
    authoringSection.onChange=[this]
    {
        if(authoringSection.getSelectedId()==2&&configuration.destination!=RenderDestination::headphones)return;
        juce::Component* target=authoringSection.getSelectedId()==2?preparationEditor.get():
            authoringSection.getSelectedId()==3?static_cast<juce::Component*>(&fieldLabel):
            authoringSection.getSelectedId()==4?static_cast<juce::Component*>(outputTools.getComponent()):static_cast<juce::Component*>(&assetsTitle);
        if(target&&target->isVisible())viewport.setViewPosition(0,std::max(0,target->getY()-12));
        else authoringSection.setTooltip(juce::String::fromUTF8("이 영역은 현재 처리 방식에서 사용하지 않습니다. 입력·출력과 처리 방식을 먼저 확인하세요."));
    };
    title.setText(juce::String::fromUTF8("공간·XTC 작업면"),juce::dontSendNotification);title.setFont(juce::FontOptions(25,juce::Font::bold));
    panel.addAndMakeVisible(outputToolsTitle);outputToolsTitle.setText(juce::String::fromUTF8("물리 스피커 출력 · XTC 설계·보정"),juce::dontSendNotification);outputToolsTitle.setColour(juce::Label::textColourId,ui::textColour());outputToolsTitle.setFont(juce::FontOptions(20,juce::Font::bold));
    subtitle.setText("Input  >  Renderer  >  Virtual outputs  >  Room processing  >  Hardware outputs",juce::dontSendNotification);
    for(auto* component:std::initializer_list<juce::Component*>{&title,&processing,&viewport,&status,&playback,&applyButton,&bypassButton,&reportButton})addAndMakeVisible(component);
    viewport.setViewedComponent(&panel,false);viewport.setScrollBarsShown(true,false);
    panel.addAndMakeVisible(sceneButton);
    panel.addAndMakeVisible(exportInstalledButton);
    exportInstalledButton.setComponentID("renderer.exportInstalled");
    ui::styleSecondaryButton(exportInstalledButton);
    exportInstalledButton.setTooltip("Export installed static direction-to-ear filters including source MIMO, virtual reflections and Headphone EQ. Draft edits and hardware correction excluded. Disable tracking and apply first.");
    exportInstalledButton.onClick=[this]{if(!workbenchMode&&!ui::usesCanonicalNavigation(*this)&&onExportInstalledHeadphone)onExportInstalledHeadphone();};
    sceneButton.onClick=[this]{openHardwareInputMapping();};
    processing.addItem(juce::String::fromUTF8("공간 처리"),2);processing.addItem(juce::String::fromUTF8("일반 스피커 · BED·객체 / 룸 보정"),4);
    processing.setTextWhenNothingSelected(juce::String::fromUTF8("유효한 공간 처리 방식을 선택하세요"));
    for(auto* label:{&workspaceHeading,&workspaceContext})
    {panel.addChildComponent(label);label->setColour(juce::Label::textColourId,ui::textColour());label->setMinimumHorizontalScale(1.f);}
    workspaceHeading.setFont(juce::FontOptions(20.f,juce::Font::bold));
    workspaceContext.setJustificationType(juce::Justification::topLeft);
    workspaceHeading.setComponentID("renderer.workspaceHeading");workspaceContext.setComponentID("renderer.workspaceContext");
    panel.addAndMakeVisible(listeningControls);
    panel.addChildComponent(fieldImpulseButton);fieldImpulseButton.setComponentID("renderer.fieldImpulse.open");
    ui::styleSecondaryButton(fieldImpulseButton);
    fieldImpulseButton.onClick=[this]
    {
        if(!isEnabled())return;
        fieldImpulseOpen=!fieldImpulseOpen;
        if(fieldImpulseOpen)
        {
            if(!fieldImpulsePlot)
            {
                fieldImpulsePlot=std::make_unique<xtc::SpatialImpulsePreviewComponent>();panel.addChildComponent(*fieldImpulsePlot);
                fieldImpulsePlot->onStageChanged=[this](bool endpoint)
                {fieldImpulseEndpoint=endpoint;if(requestFieldImpulsePreview)requestFieldImpulsePreview(endpoint);resized();};
            }
            if(requestFieldImpulsePreview)requestFieldImpulsePreview(fieldImpulseEndpoint);
            startTimerHz(10);
        }
        resized();
    };

    listeningPlan=configuration.listening;
    listeningControls.editPlan=[this](ListeningPlan plan)
    {
        if(!isEnabled()||pending)return;
        // Editing a room within XTC must keep the current FL/FR-only draft.
        const bool keepXtc=listeningPlan.output==ListeningPlan::xtcPair
            || (listeningPlan.output==ListeningPlan::inherited&&speakerXtc.getToggleState());
        listeningPlan=plan;
        const bool phones=destination.getSelectedId()==1;
        if(plan.physicalDirect(phones))editConventionalPlayback();
        else
        {
            const bool xtc=plan.output==ListeningPlan::xtcPair;
            editListeningSelection(xtc&&(keepXtc?listeningStereo:configuration.inputCount==2),xtc);
        }
    };
    listeningControls.read=[this]{return listeningSelection();};
    listeningControls.onPreferredHeightChanged=[this]{resized();};
    listeningControls.editWindowsFormat=[this](avr::WindowsInputFormat f){if(editWindowsInput)editWindowsInput(f);};
    listeningControls.refreshWindowsFormat=[this]{if(refreshWindowsInput)refreshWindowsInput();};
    listeningControls.editPresentation=[this](bool stereo,bool xtc){editListeningSelection(stereo,xtc);};
    listeningControls.editSpatialBypass=[this](bool bypass){editSpatialBypass(bypass);};
    listeningControls.editStereoXtc=[this](bool stereo){editStereoXtc(stereo);};
    listeningControls.editDownmix=[this](bool enabled){editDownmix(enabled);};
    listeningControls.editConventionalPlayback=[this]{editConventionalPlayback();};
    listeningControls.editStereoTracking=[this](bool on){editStereoTracking(on);};
    listeningControls.editTrackingDistance=[this](double metres){editTrackingDistance(metres);};
    listeningControls.editAtmos=[this](double db,juce::String& error){return editAtmosGain&&editAtmosGain(db,error);};
    processing.setComponentID("renderer.processing");
    for(auto* component:std::initializer_list<juce::Component*>{&subtitle,&sourceLabel,&inputLabel,&directionLabel,&outputLabel,&fieldLabel,&eventLabel,
        &candidates,&inputs,&directions,&destination,&mode,&length,&timing,&details,&loadButton,&importButton,&eqButton,&sourceButton,&timingButton,&keepEq,&autoGain,&speakerXtc,&outputTrim,&pcmOrder,&directPolicy,&virtualXtcSettings,scene.get()})panel.addAndMakeVisible(component);
    panel.addChildComponent(prepareBrirButton);panel.addChildComponent(originalBrirButton);panel.addChildComponent(brirPreparationSummary);
    prepareBrirButton.setComponentID("renderer.brirPreparation.prepare");originalBrirButton.setComponentID("renderer.brirPreparation.original");
    brirPreparationSummary.setComponentID("renderer.brirPreparation.summary");brirPreparationSummary.setMinimumHorizontalScale(1.f);
    brirPreparationSummary.setFont(juce::FontOptions(ui::secondaryFontSize));
    brirPreparationSummary.setJustificationType(juce::Justification::topLeft);
    ui::stylePrimaryButton(prepareBrirButton);
    prepareBrirButton.onClick=[this]{if(isEnabled()&&onPrepareBrirSource)onPrepareBrirSource(originalBrirButton.getToggleState());};
    originalBrirButton.onClick=[this]{resized();};
    originalBrirButton.setTooltip(juce::String::fromUTF8("정렬·저역 교체·양귀 저역 MIMO·기록 앞부분 제거·소스 감쇠·소스 MIMO를 해제한 원본을 준비합니다. 프로젝트 파일 저장과 공간 구성의 실제 재생 적용은 별도입니다."));
    prepareBrirButton.setTooltip(juce::String::fromUTF8("반영된 처리 설정으로 현재 원본 응답을 처리합니다. 완료된 최신 응답만 Armed로 표시하며 실제 재생 필터는 바꾸지 않습니다."));
    responseListModel=std::make_unique<ResponseListModel>(*this);responseList.setModel(responseListModel.get());
    responseList.setRowHeight(48);responseList.setMultipleSelectionEnabled(false);
    responseList.setComponentID("renderer.brirPreparation.sources");responseList.setOutlineThickness(1);
    responseList.setColour(juce::ListBox::outlineColourId,ui::borderColour());
    responseListHeading.setText(juce::String::fromUTF8("원본 응답"),juce::dontSendNotification);
    responseResultHeading.setText(juce::String::fromUTF8("현재 응답"),juce::dontSendNotification);
    for(auto* heading:{&responseListHeading,&responseResultHeading})
    {heading->setColour(juce::Label::textColourId,ui::textColour());heading->setFont(juce::FontOptions(ui::bodyFontSize,juce::Font::bold));}
    responseInformation.setComponentID("renderer.brirPreparation.selection");
    responseInformation.setReadOnly(true);responseInformation.setMultiLine(true,true);responseInformation.setScrollbarsShown(false);
    responseInformation.setFont(juce::FontOptions(ui::secondaryFontSize));ui::styleTextEditor(responseInformation);
    responseInformation.setTooltip(juce::String::fromUTF8("선택한 원본 파일과 프로젝트에 연결한 채널입니다. 준비 설정은 원본 응답 전체에 공통으로 적용합니다. 파일을 다시 쓰지 않으며 준비 결과와 재생 적용은 별도입니다."));
    compareResponses.setComponentID("renderer.brirPreparation.compare");
    ui::styleSecondaryButton(compareResponses);
    closeComparison.setComponentID("renderer.brirPreparation.closeComparison");
    ui::styleSecondaryButton(closeComparison);
    closeComparison.onClick=[this]
    {
        comparisonOpen=false;
        resized();
        if(compareResponses.isShowing())compareResponses.grabKeyboardFocus();
    };
    compareResponses.onClick=[this]
    {
        if(!isEnabled()||!readBrirSourceArmed||!readBrirSourceArmed()||!requestResponseComparison)return;
        if(comparisonOpen){comparisonOpen=false;resized();return;}
        comparisonOpen=true;
        if(!comparison)
        {
            comparison=std::make_unique<xtc::SpatialPreparationAnalysisComponent>();
            panel.addChildComponent(*comparison);
            comparison->onContentHeightChanged=[this]{resized();};
        }
        requestResponseComparison();
        resized();
    };
    for(auto* item:std::initializer_list<juce::Component*>{&responseListHeading,&responseResultHeading,&responseList,&responseInformation,&compareResponses,&closeComparison})panel.addChildComponent(*item);
    panel.addAndMakeVisible(modelledField);modelledField.setButtonText(juce::String::fromUTF8("모델 BRIR + 회전 머리 추적 (실험)"));
    panel.addAndMakeVisible(modelledHint);modelledHint.setText(juce::String::fromUTF8("직접 HRTF: 양 귀 연동 짧은 창"),juce::dontSendNotification);modelledHint.setColour(juce::Label::textColourId,ui::textColour());
    panel.addAndMakeVisible(trackingButton);trackingButton.setComponentID("renderer.headTracking");ui::styleSecondaryButton(trackingButton);
    trackingButton.onClick=[this]{if(onHeadTrackingRequested)onHeadTrackingRequested();};
    modelledField.setComponentID("renderer.modelledBrir");
    modelledField.setTooltip("Builds a full-sphere HRTF bank from conditioned measured direct responses or an explicitly imported personal model. Imported models retain full support, with a 5/10-degree grid and exact measured anchors. 24 emission ports approximate source direction. Recenter while facing forward. First entry from Measured full response selects Direct + early + shared FDN; explicitly selected room recipes are retained. This reconstructs the room: measured reverberation and bass response are not preserved exactly. Shared room paths remain separate; old projects retain their renderer until selected.");
    // Measured-full playback already contains ambience. Do not silently enter
    // a dry Direct-only model when the user enables rotational tracking.
    modelledField.onClick=[this]{if(modelledField.getToggleState()&&mode.getSelectedId()==1)mode.setSelectedId(4,juce::dontSendNotification);updateEnabled();updatePreview();resized();scheduleApply();};
    for(auto* item:std::initializer_list<juce::Component*>{&learnedHrtf,&learnedHrtfImport,&learnedHrtfClear,&learnedHrtfStatus})panel.addAndMakeVisible(*item);
    learnedHrtf.setButtonText(juce::String::fromUTF8("가져온 HRTF 모델 사용"));learnedHrtf.setComponentID("renderer.learnedHrtf");
    learnedHrtf.setColour(juce::ToggleButton::textColourId,ui::textColour());learnedHrtfStatus.setColour(juce::Label::textColourId,ui::textColour());
    learnedHrtfImport.setComponentID("renderer.learnedHrtfImport");ui::styleSecondaryButton(learnedHrtfImport);
    learnedHrtfClear.setComponentID("renderer.learnedHrtfRemove");ui::styleSecondaryButton(learnedHrtfClear);learnedHrtfClear.setTooltip("Remove this model from the project and return to the measured-response field. The original file is retained.");
    learnedHrtfClear.onClick=[this]{removeHrtfModel();};
    learnedHrtf.setTooltip("Explicit prepared personal model. Direct-sound conditioning is saved in the model; BRIR preprocessing cannot refit it. Full support is retained and baked once; room reflections and late reverberation use the selected field recipe.");
    learnedHrtf.onClick=[this]{configuration.learnedHrtfEnabled=learnedHrtf.getToggleState();if(onDraftEdited)onDraftEdited();scheduleApply();updateEnabled();resized();};
    learnedHrtfImport.onClick=[this]{importHrtfModel();};
    for(auto* item:std::initializer_list<juce::Component*>{&assetsTitle,&brirAssetLabel,&orirAssetLabel,&brirAssets,&orirAssets})panel.addAndMakeVisible(*item);
    assetsTitle.setText(juce::String::fromUTF8("연결된 응답 파일"),juce::dontSendNotification);
    for(auto* label:{&assetsTitle,&brirAssetLabel,&orirAssetLabel})label->setColour(juce::Label::textColourId,ui::textColour());
    for(auto* box:{&brirAssets,&orirAssets}){ui::styleTextEditor(*box);box->setReadOnly(true);box->setScrollbarsShown(true);box->setMultiLine(true);}
    headphonePresets=std::make_unique<xtc::HeadphonePresetControls>(xtc::headphone_presets::defaultDirectory(),true);
    headphonePresets->current=[this]{return configuration.postEq;};
    headphonePresets->context=[this]{return juce::JSON::toString(serialise(configuration));};
    headphonePresets->selected=[this](const auto& value){if(!isEnabled())return;configuration.postEq=value;configuration.rawHeadphoneEqEnabled=value.enabled;keepEq.setToggleState(value.enabled,juce::dontSendNotification);if(onDraftEdited)onDraftEdited();juce::String error;requestApply(error);};
    headphonePresets->manage=[this]{openHeadphoneCorrection();};panel.addAndMakeVisible(*headphonePresets);
    headphonePresets->onPreferredHeightChanged=[this]{resized();};
    for(auto* label:{&title,&subtitle,&sourceLabel,&inputLabel,&directionLabel,&outputLabel,&fieldLabel,&eventLabel,&status,&playback})label->setColour(juce::Label::textColourId,ui::textColour());
    sourceLabel.setText(juce::String::fromUTF8("응답 파일"),juce::dontSendNotification);inputLabel.setText(juce::String::fromUTF8("입력 배정"),juce::dontSendNotification);directionLabel.setText(juce::String::fromUTF8("모노 방향"),juce::dontSendNotification);
    outputLabel.setText(juce::String::fromUTF8("청취 출력"),juce::dontSendNotification);fieldLabel.setText(juce::String::fromUTF8("공간 모델"),juce::dontSendNotification);
    eventLabel.setText("Source-dependent first-order reflections; shared late reverberation.",juce::dontSendNotification);
    loadButton.setButtonText(juce::String::fromUTF8("렌더러 JSON 열기…"));importButton.setButtonText(juce::String::fromUTF8("BRIR / ORIR 연결..."));applyButton.setButtonText(juce::String::fromUTF8("필터 준비·적용"));bypassButton.setButtonText(juce::String::fromUTF8("스테레오 적용"));
    eqButton.setButtonText(juce::String::fromUTF8("헤드폰 보정..."));sourceButton.setButtonText(juce::String::fromUTF8("BRIR 전처리"));timingButton.setButtonText(juce::String::fromUTF8("응답 앞부분"));
    reportButton.setButtonText(juce::String::fromUTF8("공간 처리 내역"));
    autoGain.setButtonText(juce::String::fromUTF8("우회 경로와 레벨 맞춤"));autoGain.setColour(juce::ToggleButton::textColourId,ui::textColour());
    outputTrim.setRange(-24,24,.1);outputTrim.setSliderStyle(juce::Slider::LinearHorizontal);outputTrim.setTextBoxStyle(juce::Slider::TextBoxRight,false,78,24);outputTrim.setTextValueSuffix(" dB");outputTrim.setTooltip("Common field output trim. Does not change the physical XTC calibration.");
    keepEq.setButtonText(juce::String::fromUTF8("헤드폰 보정"));keepEq.setColour(juce::ToggleButton::textColourId,ui::textColour());
    for(auto* toggle:{&keepEq,&autoGain,&speakerXtc})
    {
        toggle->setColour(juce::ToggleButton::textColourId,ui::textColour());
        toggle->setColour(juce::ToggleButton::tickColourId,ui::darkTickColour());
        toggle->setColour(juce::ToggleButton::tickDisabledColourId,ui::borderColour());
    }
    ui::styleSliderTextBox(outputTrim);
    candidates.addItem(juce::String::fromUTF8("현재 프로젝트 · BRIR"),1);candidates.setSelectedId(1,juce::dontSendNotification);
    inputs.addItem(juce::String::fromUTF8("장면 소스 / PCM 배치 사용"),1);inputs.addItem(juce::String::fromUTF8("스테레오 입력 (L/R)"),2);inputs.addItem(juce::String::fromUTF8("고정 방향 모노 입력"),3);inputs.setSelectedId(1,juce::dontSendNotification);
    int id=1;for(const auto& d:channelCatalogue().channels)if(!d.isLfe)directions.addItem(juce::String(d.id),id++);directions.setText("FC",juce::dontSendNotification);
    destination.addItem(juce::String::fromUTF8("헤드폰 / 이어폰"),1);destination.addItem(juce::String::fromUTF8("스피커"),2);
    pcmOrder.addItem("PCM: FL FR FC LFE BL BR SL SR",1);pcmOrder.addItem("PCM: FL FR FC LFE SL SR BL BR",2);
    pcmOrder.setTooltip("Physical PCM order for bypass / BED direct. Choose side or rear 5.1 as supplied by the device. Virtual AVR uses its negotiated channel mask and canonical identities.");
    speakerXtc.setButtonText("Stereo XTC");speakerXtc.setColour(juce::ToggleButton::textColourId,ui::textColour());
    mode.addItem(juce::String::fromUTF8("측정 전체 응답"),1);mode.addItem(juce::String::fromUTF8("직접음 중심"),2);mode.addItem(juce::String::fromUTF8("직접음 + 초기 반사"),3);mode.addItem(juce::String::fromUTF8("직접음 + 초기 반사 + 공통 FDN"),4);mode.addItem(juce::String::fromUTF8("직접음 + 공통 FDN"),5);
    for(int n:{8192,16384,32768,65536,131072})length.addItem(juce::String(n)+" samples",n);
    timing.addItem(juce::String::fromUTF8("녹음 앞 여백 유지"),1);timing.addItem(juce::String::fromUTF8("공통 녹음 앞 여백 제거"),2);
    timing.setTooltip("Only removes the same recording lead-in from every ear and direction. Direct alignment and paired ITD adjustment are separate Source preparation options.");
    directPolicy.addItem(juce::String::fromUTF8("직접음 기준: 주파수별 억제"),2);directPolicy.addItem(juce::String::fromUTF8("직접음 기준: 양 귀 연동 짧은 창"),1);directPolicy.setComponentID("renderer.directPolicy");
    panel.addAndMakeVisible(decoderReference);panel.addAndMakeVisible(decoderReferenceStatus);
    decoderReference.setComponentID("renderer.decoderReference");decoderReferenceStatus.setComponentID("renderer.decoderReferenceStatus");
    decoderReference.addItem(juce::String::fromUTF8("방 기준: 직접음 따름 (기본)"),1);
    decoderReference.addItem(juce::String::fromUTF8("방 기준: 별도 짧은 창"),2);
    decoderReference.setTooltip("Choose the response used to synthesize Early and Late. Separate uses a short measured window before Direct decay processing; audible Direct keeps its own policy. Timbre and level may change. This is not a measured anechoic HRIR.");
    decoderReferenceStatus.setColour(juce::Label::textColourId,ui::textColour());
    virtualXtcSettings.setButtonText(juce::String::fromUTF8("가상 XTC 설정..."));virtualXtcSettings.onClick=[this]{openVirtualXtc();};
    const juce::String names[]={juce::String::fromUTF8("직접음 (dB)"),juce::String::fromUTF8("초기 반사 / 직접음 (dB)"),juce::String::fromUTF8("후기 잔향 / 직접음 (dB)"),juce::String::fromUTF8("짧은 창 (ms)"),juce::String::fromUTF8("초기 반사 저역통과 (Hz)"),juce::String::fromUTF8("초기 반사 전역통과"),juce::String::fromUTF8("잔향 사전 지연 (ms)"),juce::String::fromUTF8("저역 RT60 (s)"),juce::String::fromUTF8("고역 RT60 (s)"),juce::String::fromUTF8("감쇠 (Hz)"),juce::String::fromUTF8("후기 잔향 폭"),juce::String::fromUTF8("공간 시드")};
    constexpr double ranges[][3]={{-60,12,.1},{-60,6,.1},{-60,6,.1},{.5,10,0},{500,20000,10},{-.8,.8,.01},{0,200,.5},{.1,3,.01},{.05,3,.01},{200,12000,10},{.05,2,.01},{0,1000000,1}};
    for(int i=0;i<12;++i)
    {
        auto& label=parameterLabels[(size_t)i];label.setText(names[i],juce::dontSendNotification);label.setColour(juce::Label::textColourId,ui::textColour());panel.addAndMakeVisible(label);
        auto& slider=parameters[(size_t)i];slider.setRange(ranges[i][0],ranges[i][1],ranges[i][2]);slider.setSliderStyle(juce::Slider::LinearHorizontal);slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,75,24);ui::styleSliderTextBox(slider);panel.addAndMakeVisible(slider);
    }
    parameters[3].setNumDecimalPlacesToDisplay(6); // Keep untouched source bits; display precision is not a DSP grid.
    parameters[3].setTextBoxStyle(juce::Slider::TextBoxRight,false,96,24);
    panel.addAndMakeVisible(roomProfile);roomProfile.setComponentID("renderer.roomProfile");
    roomProfile.addItem(juce::String::fromUTF8("RFZ · 정면 정위 중심"),1);
    roomProfile.addItem(juce::String::fromUTF8("흡음된 유인 홀"),2);roomProfile.addItem(juce::String::fromUTF8("작은 확산 공간"),3);
    roomProfile.addSectionHeading(juce::String::fromUTF8("청취 설정 불러오기"));
    roomProfile.addItem(juce::String::fromUTF8("보컬 위치 확인 · RFZ"), 11);
    roomProfile.addItem(juce::String::fromUTF8("가까운 실내악 · 작은 확산 공간"), 12);
    roomProfile.addItem(juce::String::fromUTF8("관객석의 포위감 · 홀"), 13);
    roomProfile.setTextWhenNothingSelected(juce::String::fromUTF8("가상 공간 선택"));
    roomProfile.setTooltip(juce::String::fromUTF8("공간의 벽·천장·바닥 모양을 고릅니다. 청취 설정을 불러오면 반사·잔향 값도 함께 바뀝니다."));
    panel.addAndMakeVisible(lateModel);panel.addAndMakeVisible(lateDirection);
    lateModel.setComponentID("renderer.lateModel");lateDirection.setComponentID("renderer.lateDirection");
    lateModel.addItem(juce::String::fromUTF8("후기 잔향: 공통 공간 (현재)"),1);lateModel.addItem(juce::String::fromUTF8("후기 잔향: 방향별 감쇠 (실험)"),2);
    lateModel.setTooltip(juce::String::fromUTF8("공통 공간은 하나의 잔향 설정을 공유합니다. 방향별 감쇠를 고르면 여덟 방향의 잔향 길이를 따로 편집할 수 있습니다. 두 모델의 잔향 음량은 달라질 수 있습니다."));
    const char* arrivalNames[]{"오른쪽 뒤 · 아래","오른쪽 뒤 · 위","오른쪽 앞 · 아래","오른쪽 앞 · 위","왼쪽 앞 · 아래","왼쪽 앞 · 위","왼쪽 뒤 · 아래","왼쪽 뒤 · 위"};
    for(int q=0;q<8;++q)lateDirection.addItem(juce::String::fromUTF8(arrivalNames[q]),q+1);lateDirection.setSelectedId(1,juce::dontSendNotification);
    lateDirection.setTooltip(juce::String::fromUTF8("잔향이 들어오는 방향을 고른 뒤 아래에서 그 방향의 저·중·고역 감쇠 시간을 바꿀 수 있습니다."));
    for(auto* button:{&lateScattering,&lateMeanCompensation}){panel.addAndMakeVisible(*button);button->setColour(juce::ToggleButton::textColourId,ui::textColour());}
    lateScattering.setButtonText(juce::String::fromUTF8("밀집 잔향"));lateScattering.setComponentID("renderer.lateDense");
    lateMeanCompensation.setButtonText(juce::String::fromUTF8("밀도에 맞춰 감쇠 조정"));lateMeanCompensation.setComponentID("renderer.lateDensityCompensation");
    lateScattering.setTooltip(juce::String::fromUTF8("후기 잔향의 반사를 더 촘촘하게 섞습니다. 같은 감쇠 설정에서도 꼬리의 밀도와 길이가 달라질 수 있습니다."));
    lateMeanCompensation.setTooltip(juce::String::fromUTF8("밀집 잔향이 추가한 평균 지연을 반영해 감쇠량을 조정합니다. 결과는 FL 임펄스에서 확인하세요."));
    for(int b=0;b<3;++b){auto& label=directionalRtLabels[(size_t)b];panel.addAndMakeVisible(label);label.setColour(juce::Label::textColourId,ui::textColour());label.setText(b==0?juce::String::fromUTF8("저역 기준 감쇠 (s)"):b==1?juce::String::fromUTF8("중역 기준 감쇠 (s)"):juce::String::fromUTF8("고역 기준 감쇠 (s)"),juce::dontSendNotification);}
    for(size_t i=0;i<directionalRt.size();++i)
    {
        auto& slider=directionalRt[i];panel.addAndMakeVisible(slider);slider.setComponentID("renderer.directionalRt."+juce::String((int)i));
        slider.setRange(.05,3,0);slider.setNumDecimalPlacesToDisplay(6);slider.setSliderStyle(juce::Slider::LinearHorizontal);slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,90,24);ui::styleSliderTextBox(slider);
        slider.setTooltip(juce::String::fromUTF8("선택한 방향과 대역의 기준 감쇠 시간입니다. 벽·천장·바닥에서 흡수되는 양에 따라 실제 잔향 길이가 달라집니다."));
        slider.onValueChange=[this]{directionalRecipeAuthored=true;scheduleApply();};
    }
    lateModel.onChange=[this]{if(lateModel.getSelectedId()==2)directionalRecipeAuthored=true;updateEnabled();updatePreview();resized();scheduleApply();};
    lateDirection.onChange=[this]{updateEnabled();resized();};
    lateScattering.onClick=[this]{directionalRecipeAuthored=true;updateEnabled();scheduleApply();};
    lateMeanCompensation.onClick=[this]{directionalRecipeAuthored=true;scheduleApply();};
    ui::styleComboBox(lateModel);ui::styleComboBox(lateDirection);
    const juce::String roomNames[]{juce::String::fromUTF8("공간 크기 (%)"),juce::String::fromUTF8("확산 강도 (%)"),juce::String::fromUTF8("청중 점유율 (%)"),juce::String::fromUTF8("초기 반사 형성 (ms)"),juce::String::fromUTF8("RFZ 벽 벌림 (도)"),
        juce::String::fromUTF8("수평 지향각 (-6 dB 도)"),juce::String::fromUTF8("수직 지향각 (-6 dB 도)"),juce::String::fromUTF8("초기 반사군 상한 (dB)"),
        juce::String::fromUTF8("벽 흡음률 · 350 Hz 미만 (%)"),juce::String::fromUTF8("벽 흡음률 · 350–3500 Hz (%)"),juce::String::fromUTF8("벽 흡음률 · 3500 Hz 초과 (%)"),
        juce::String::fromUTF8("천장 흡음률 · 350 Hz 미만 (%)"),juce::String::fromUTF8("천장 흡음률 · 350–3500 Hz (%)"),juce::String::fromUTF8("천장 흡음률 · 3500 Hz 초과 (%)"),
        juce::String::fromUTF8("바닥 흡음률 · 350 Hz 미만 (%)"),juce::String::fromUTF8("바닥 흡음률 · 350–3500 Hz (%)"),juce::String::fromUTF8("바닥 흡음률 · 3500 Hz 초과 (%)")};
    for(size_t i=0;i<roomParameters.size();++i)
    {
        auto& label=roomLabels[i];label.setText(roomNames[i],juce::dontSendNotification);label.setColour(juce::Label::textColourId,ui::textColour());panel.addAndMakeVisible(label);
        auto& slider=roomParameters[i];
        if(i==0)slider.setRange(90,200,1);else if(i==3)slider.setRange(5,100,1);
        else if(i==4)slider.setRange(0,60,1);else if(i==5||i==6)slider.setRange(20,180,1);
        else if(i==7)slider.setRange(-36,0,.5);else slider.setRange(0,100,1);
        slider.setSliderStyle(juce::Slider::LinearHorizontal);slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,75,24);ui::styleSliderTextBox(slider);panel.addAndMakeVisible(slider);
        slider.setComponentID("renderer.roomParameter."+juce::String((int)i));
        slider.onValueChange=[this]{scheduleApply();};
        if(i>=8)slider.setTooltip(juce::String::fromUTF8("이 표면에 닿은 해당 대역의 에너지 중 흡수되는 비율입니다. 0%면 모두 반사하고 100%면 모두 흡수합니다. 대역 경계는 부드럽게 이어집니다."));
    }
    roomParameters[3].setTooltip(juce::String::fromUTF8("직접음 뒤에 초기 반사가 제 레벨까지 올라오는 시간입니다. 값을 늘리면 첫 반사가 부드러워집니다. 반사의 도착 시점은 방의 모양으로 정해집니다."));
    roomParameters[1].setTooltip(juce::String::fromUTF8("0%에서는 거울처럼 한 방향으로 반사합니다. 값을 올리면 반사음이 표면별로 여러 방향에 퍼집니다."));
    roomParameters[4].setTooltip(juce::String::fromUTF8("앞벽과 옆벽 반사판의 각도입니다. 각도가 바뀌면 반사가 청취점을 지나가는 경로도 달라집니다. 중앙 보컬을 들으며 조절하세요."));
    for(int i:{5,6})roomParameters[(size_t)i].setTooltip(juce::String::fromUTF8("정면 청취점을 향하는 가상 스피커의 −6 dB 전체 지향각입니다. 각도를 좁히면 옆으로 퍼져 벽에 닿는 소리가 줄어듭니다."));
    roomParameters[7].setTooltip(juce::String::fromUTF8("1 ms 안에 모이는 초기 반사의 합을 제한합니다. 값을 낮추면 강한 반사군만 더 줄어듭니다. 초기 반사 레벨은 그 뒤에 적용됩니다."));
    roomParameters[0].setTooltip(juce::String::fromUTF8("방의 반사면을 함께 확대하거나 축소합니다. 공간이 커지면 벽까지의 반사 경로와 도착 시간이 달라집니다."));
    roomParameters[2].setTooltip(juce::String::fromUTF8("홀의 관객석이 찬 비율입니다. 값을 올리면 객석 바닥에서 반사되는 중·고역 에너지가 더 줄어듭니다."));
    roomProfile.onChange=[this]
    {
        const int choice=roomProfile.getSelectedId();
        // A listening preset loads editable values. Persist the actual room and controls.
        struct ListeningPreset
        {
            int room, taps;
            double earlyDb, lateDb, predelayMs, lowRt, highRt;
        };
        static constexpr ListeningPreset presets[]{
            {1,32768,-10,-14,20,.45,.25},
            {3,65536,-5,-12,12,.65,.38},
            {2,131072,-7,-6,30,1.8,1.2}
        };
        const ListeningPreset* preset=choice>=11&&choice<=13?&presets[choice-11]:nullptr;
        const int p=preset?preset->room:choice;
        if(p<1||p>3)return;
        if(preset)
        {
            roomProfile.setSelectedId(p,juce::dontSendNotification);
            mode.setSelectedId(4,juce::dontSendNotification);
            lateModel.setSelectedId(1,juce::dontSendNotification);
            length.setSelectedId(preset->taps,juce::dontSendNotification);
            parameters[0].setValue(0,juce::dontSendNotification);
            parameters[1].setValue(preset->earlyDb,juce::dontSendNotification);
            parameters[2].setValue(preset->lateDb,juce::dontSendNotification);
            parameters[6].setValue(preset->predelayMs,juce::dontSendNotification);
            parameters[9].setValue(3500,juce::dontSendNotification);
            parameters[10].setValue(1,juce::dontSendNotification);
        }
        const auto room=spatial::perceptualRoomPreset(p);
        const double values[]{room.size*100,room.scattering*100,room.audience*100,room.earlyBuildMs,room.wallSplayDegrees,
            room.horizontalBeamDegrees,room.verticalBeamDegrees,room.earlyCeilingDb};
        for(size_t i=0;i<8;++i)roomParameters[i].setValue(values[i],juce::dontSendNotification);
        for(size_t group=0;group<3;++group)for(size_t band=0;band<3;++band)roomParameters[8+group*3+band].setValue(room.absorption[group][band]*100,juce::dontSendNotification);
        parameters[7].setValue(preset?preset->lowRt:(p==2?1.8:p==1?.45:.7),juce::dontSendNotification);
        parameters[8].setValue(preset?preset->highRt:(p==2?1.2:p==1?.25:.4),juce::dontSendNotification);
        const int minimum=p==2?65536:32768;if(length.getSelectedId()<minimum)length.setSelectedId(minimum,juce::dontSendNotification);
        updateEnabled();resized();scheduleApply();
    };
    candidates.setComponentID("renderer.candidate");inputs.setComponentID("renderer.input");directions.setComponentID("renderer.direction");applyButton.setComponentID("renderer.apply");keepEq.setComponentID("renderer.keepEq");
    mode.setComponentID("renderer.fieldMode");destination.setComponentID("renderer.destination");
    details.setMultiLine(true);details.setReadOnly(true);details.setScrollbarsShown(true);details.setColour(juce::TextEditor::backgroundColourId,ui::bodyColour());details.setColour(juce::TextEditor::textColourId,ui::textColour());
    candidates.onChange=[this]{updatePreview();updateEnabled();};inputs.onChange=[this]{updateEnabled();updatePreview();scheduleApply();};destination.onChange=[this]{updateEnabled();updatePreview();resized();scheduleApply();if(!workbenchMode&&destination.getSelectedId()==2&&onOutputToolsActivated)onOutputToolsActivated();};mode.onChange=[this]{listeningPlan.output=ListeningPlan::inherited;updateEnabled();updatePreview();resized();scheduleApply();};
    processing.onChange=[this]{if(!isEnabled()||pending)return;if(processing.getSelectedId()==4){editConventionalPlayback();return;}invalidHeadphoneBed=false;listeningBypass=false;updateEnabled();updatePreview();resized();scheduleApply();};
    directions.onChange=[this]{updatePreview();scheduleApply();};directPolicy.onChange=[this]{updateEnabled();resized();scheduleApply();};length.onChange=timing.onChange=pcmOrder.onChange=[this]{scheduleApply();};
    decoderReference.onChange=[this]{updateEnabled();resized();scheduleApply();};
    for(auto& slider:parameters)slider.onValueChange=[this]{scheduleApply();};
    keepEq.onClick=[this]{scheduleApply();};speakerXtc.onClick=[this]{editListeningSelection(listeningStereo,speakerXtc.getToggleState());};
    loadButton.onClick=[this]{browse();};importButton.onClick=[this]{importResponses();if(responseEditorOpen&&responseImporter)viewport.setViewPosition(0,responseImporter->getY());};applyButton.onClick=[this]{requestApply();};bypassButton.onClick=[this]{requestBypass();};
    eqButton.onClick=[this]{openHeadphoneCorrection();};
    sourceButton.onClick=[this]{openSourceTone();};
    timingButton.onClick=[this]{openFilterTiming();};
    reportButton.onClick=[this]{auto report=std::make_unique<juce::TextEditor>();report->setReadOnly(true);report->setMultiLine(true);report->setScrollbarsShown(true);report->setText((readPlaybackSummary?readPlaybackSummary()+"\n\n":juce::String())+lastPreparationReport+"\n\n"+details.getText(),false);report->setSize(1000,700);showEditor(std::move(report),"Field preparation report");};
    for(auto* box:{&processing,&candidates,&inputs,&directions,&destination,&mode,&length,&timing,&pcmOrder,&directPolicy,&decoderReference})ui::styleComboBox(*box);
    refreshFromConfiguration();setStatus(juce::String::fromUTF8("공간 편집은 자동 반영됩니다. BRIR 전처리는 명시적으로 적용하며 준비 중에는 기존 재생을 유지합니다."));
}
SpatialRendererComponent::~SpatialRendererComponent()
{
    inlineEditors.reset();
    listeningControls.onPreferredHeightChanged=nullptr;
    stopTimer();if(pending)pending->cancelled.store(true);chooser.reset();if(editorWindow)delete editorWindow.getComponent();
    if(outputTools)panel.removeChildComponent(outputTools.getComponent());viewport.setViewedComponent(nullptr,false);pool.removeAllJobs(true,-1);
}
void SpatialRendererComponent::setOutputTools(juce::Component* component,std::function<int(int)> height)
{if(outputTools)panel.removeChildComponent(outputTools.getComponent());outputTools=component;outputHeight=std::move(height);if(component)panel.addAndMakeVisible(component);resized();}
void SpatialRendererComponent::setPreparationEditor(std::unique_ptr<juce::Component> editor,std::function<int(int)> height,std::function<void(bool)> selectSection)
{preparationEditor=std::move(editor);preparationHeight=std::move(height);selectPreparationSection=std::move(selectSection);if(preparationEditor)panel.addAndMakeVisible(*preparationEditor);resized();}
void SpatialRendererComponent::setResponseComparison(std::shared_ptr<const SpatialPreparationAnalysis> data,const juce::String& comparisonStatus)
{
    if(comparison){comparison->setData(std::move(data));comparison->setStatus(comparisonStatus);resized();}
}
void SpatialRendererComponent::setWorkspaceSurface(WorkspaceSurface surface)
{
    // Selecting a page only changes presentation. It never chooses a listening
    // destination, enables XTC, prepares filters or normalizes stored state.
    const bool changed=workspaceSurface!=surface;
    if(changed&&inlineEditors&&inlineEditors->active())inlineEditors->invalidate();
    workspaceSurface=surface;
    if(surface==WorkspaceSurface::headphoneBrirPreparation&&!responseImporter)importResponses();
    if(surface==WorkspaceSurface::headphoneVirtualXtc&&(!virtualXtcEditor||virtualXtcEditorGeneration!=virtualXtcContextGeneration))
    {virtualXtcEditor=createVirtualXtcEditor();virtualXtcEditorGeneration=virtualXtcContextGeneration;panel.addChildComponent(*virtualXtcEditor);}
    resized();if(changed)viewport.setViewPosition(0,0);
}
void SpatialRendererComponent::setInputMonitor(std::unique_ptr<juce::Component> monitor)
{inputMonitor=std::move(monitor);if(inputMonitor)panel.addAndMakeVisible(*inputMonitor);resized();}
void SpatialRendererComponent::setWorkbenchMode(bool value)
{
    if(workbenchMode==value)return;
    invalidateFeatureEditors();
    workbenchMode=value;scene->compact=value;
    refreshSceneEditor();updateEnabled();resized();
}
void SpatialRendererComponent::refreshSceneEditor()
{
    if(!workbenchMode){if(sceneEditor)sceneEditor->setVisible(false);return;}
    const bool hardware=usesHardwareInput&&usesHardwareInput();
    const auto identity=juce::JSON::toString(serialiseScene(configuration.scene))+" / "+juce::String(configuration.inputCount)
        +" / "+juce::String((int)configuration.directPcmSideSurround)+" / "+juce::String((int)hardware);
    if(!sceneEditor)
    {
        const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
        sceneEditor=std::make_unique<SceneInputEditor>(configuration.scene,configuration.inputCount,configuration.directPcmSideSurround,
            [safe](const SceneSettings& value)
            {
                if(!safe||!safe->isEnabled()||!safe->usesHardwareInput||!safe->usesHardwareInput())return;
                juce::String error;if(!validateScene(value,safe->configuration.inputCount,error)){safe->setStatus(error);return;}
                safe->configuration.scene=value;safe->inputs.setSelectedId(1,juce::dontSendNotification);
                safe->candidates.setSelectedId(1,juce::dontSendNotification);
                safe->sceneEditorIdentity.clear();
                if(safe->onDraftEdited)safe->onDraftEdited();safe->scheduleApply();
            });
        sceneEditor->selectionChanged=[this](const SceneSource* selected){scene->selectSource(selected);};
        sceneEditor->setImmediateApply(true);sceneEditor->setCompactLayout(true);panel.addAndMakeVisible(*sceneEditor);
    }
    if(sceneEditorIdentity!=identity)
    {
        sceneEditor->setScene(configuration.scene,configuration.inputCount,configuration.directPcmSideSurround,hardware);
        sceneEditorIdentity=identity;
    }
    sceneEditor->setVisible(workspaceSurface==WorkspaceSurface::speakerVirtualization);
}
bool SpatialRendererComponent::openHeadphoneCorrection(const juce::File& measurement)
{
    if (!isEnabled() || !createHeadphoneEditor)return false;
    if(editorWindow||hasFeatureEditor())
    {
        if(measurement!=juce::File{})setStatus("Close the current Renderer editor, then use the saved headphone measurement again.");
        if(editorWindow)editorWindow->toFront(true);return false;
    }
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    const auto factory=createHeadphoneEditor;
    auto content=factory(measurement);
    if(!safe || !safe->isEnabled() || safe->editorWindow || safe->hasFeatureEditor())return false;
    if(!content){safe->setStatus("The correction draft could not be created. The saved measurement is retained.");return false;}
    safe->showEditor(std::move(content),juce::String::fromUTF8("헤드폰 보정"));
    const bool opened=safe && (safe->editorWindow!=nullptr||safe->hasFeatureEditor());
    if(safe && !opened)safe->setStatus("The correction draft window could not open. The saved measurement is retained.");
    return opened;
}
void SpatialRendererComponent::showPreparationSection(bool prefix)
{
    if(!isEnabled()||!preparationEditor)return;
    if(workbenchMode)workspaceSurface=WorkspaceSurface::headphoneBrirPreparation;
    if(selectPreparationSection)selectPreparationSection(prefix);
    resized();
    if(onPreparationEditorRequested)onPreparationEditorRequested();
}
void SpatialRendererComponent::openSourceTone()
{ if(!isEnabled())return;if(preparationEditor)showPreparationSection(false);else if(createSourceEditor)showEditor(createSourceEditor(),"BRIR preprocessing"); }
void SpatialRendererComponent::openFilterTiming()
{ if(!isEnabled())return;if(preparationEditor)showPreparationSection(true);else if(createTimingEditor)showEditor(createTimingEditor(),"BRIR Preparation / response prefix"); }

void SpatialRendererComponent::showEditor(std::unique_ptr<juce::Component> content,const juce::String& name)
{
    if(!content)return;if(workbenchMode){showFeatureEditor(std::move(content),name);return;}if(editorWindow){editorWindow->toFront(true);return;}
    editorWindow=ui::StudioModal::show(*this,name,std::move(content));
}

juce::String SpatialRendererComponent::featureEditorContext() const
{
    return juce::String((int)configuration.destination)+"/"+juce::String((int)configuration.rendererMode)
        +"/"+juce::String((int)configuration.spatialBypassed)+"/"+juce::String((int)configuration.stereoXtc)
        +"/"+juce::String(configuration.inputCount)+"/"+juce::String((int)configuration.rawBrirPlayback)
        +"/"+juce::String((int)configuration.sharedModel);
}
bool SpatialRendererComponent::hasFeatureEditor() const {return inlineEditors&&inlineEditors->active();}
bool SpatialRendererComponent::showFeatureEditor(std::unique_ptr<juce::Component> content,const juce::String& name)
{
    if(!workbenchMode||!isEnabled()||!content)return false;
    if(!inlineEditors)
    {
        const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
        inlineEditors=std::make_unique<ui::InlineFeatureHost>(*this,[safe](juce::Component& content)
        {
            if(auto* editor=dynamic_cast<ui::InlineFeatureEditor*>(&content))editor->requestInlineClose();
            else if(safe)safe->dismissFeatureEditor(content);
        });
        addChildComponent(*inlineEditors);
    }
    if(!inlineEditors->isEnabled())return false;
    if(!inlineEditors->active())inlineEditorContext=featureEditorContext();
    if(auto* lifecycle=dynamic_cast<ui::InlineFeatureEditor*>(content.get()))
    {
        const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
        const juce::Component::SafePointer<juce::Component> editor(content.get());
        lifecycle->setInlineDismissCallback([safe,editor]{if(safe&&editor)safe->dismissFeatureEditor(*editor);});
    }
    return inlineEditors->push(std::move(content),name);
}
bool SpatialRendererComponent::dismissFeatureEditor(juce::Component& source)
{return inlineEditors&&inlineEditors->dismiss(source);}
void SpatialRendererComponent::invalidateFeatureEditors()
{if(inlineEditors)inlineEditors->invalidate();inlineEditorContext.clear();
 ++virtualXtcContextGeneration;if(virtualXtcEditor)virtualXtcEditor->setEnabled(false);}

void SpatialRendererComponent::revealResponseImporter()
{
    if(!isEnabled()||pending)return;
    if(!responseEditorOpen)importResponses();
    if(responseImporter&&responseImporter->isVisible())
        viewport.setViewPosition(0,responseImporter->getY());
}
void SpatialRendererComponent::importResponses()
{
    if(responseImporter){responseEditorOpen=!responseEditorOpen;responseImporter->setVisible(responseEditorOpen);resized();return;}
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    auto editor=std::make_unique<xtc::SpatialImpulseImportComponent>(configuration.listeningLayout,configuration.speakerDistanceMetres,[safe](const auto& batch)
    {
        if(!safe)return;juce::String error;if(!safe->attachResponses(batch,error)){if(safe->responseImporter)safe->responseImporter->showAttachError(error);safe->setStatus(error);}
        else if(safe->workbenchMode&&safe->workspaceSurface==WorkspaceSurface::headphoneBrirPreparation){if(safe->responseImporter)safe->responseImporter->showAttachSuccess((int)batch.assignments.size());safe->resized();}
        else {safe->responseEditorOpen=false;if(safe->responseImporter)safe->responseImporter->setVisible(false);safe->resized();}
    },true);
    if(!configuration.virtualBrirs.empty())editor->setSourceFiles(configuration.virtualBrirs.front().stereoFile,configuration.virtualBrirs.front().omniFile);
    editor->setCompactPresentation(workbenchMode);
    editor->onPreferredHeightChanged=[safe]{if(safe)safe->resized();};
    responseEditorOpen=true;responseImporter=std::move(editor);panel.addAndMakeVisible(*responseImporter);resized();
}
void SpatialRendererComponent::importHrtfModel()
{
    if(!isEnabled()||chooser)return;
    chooser=std::make_unique<juce::FileChooser>("Import prepared personal HRTF model",juce::File(),"*.sparchrtf");
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe](const auto& dialog)
    {
        if(!safe)return;const auto file=dialog.getResult();
        if(file!=juce::File())
        {
            const auto context=juce::JSON::toString(serialise(safe->configuration));const auto generation=++safe->modelImportGeneration;safe->setStatus("Loading and checking the personal HRTF model...");
            safe->pool.addJob([safe,file,context,generation]
            {
                auto loaded=LearnedHrtfModel::load(file.getFullPathName().toStdString());juce::String error,hash;
                if(!loaded)error=loaded.error;
                else
                {
                    if(loaded.model->sampleRate()!=48000||loaded.model->metadata().referenceSample!=512||loaded.model->support()>16384)
                        error="The full model exceeds prepared grid capacity; no response is shortened.";
                    else hash=loaded.model->metadata().artifactSha256;
                }
                juce::MessageManager::callAsync([safe,file,context,generation,error,hash]
                {
                    if(!safe||safe->modelImportGeneration!=generation)return;
                    if(error.isNotEmpty()){safe->setStatus("HRTF import failed: "+error);return;}
                    if(!safe->isEnabled()||context!=juce::JSON::toString(serialise(safe->configuration)))
                    {safe->setStatus("HRTF import cancelled: the project settings changed.");return;}
                    safe->configuration.learnedHrtfFile=file.getFullPathName();safe->configuration.learnedHrtfSha256=hash;safe->configuration.learnedHrtfEnabled=true;
                    safe->configuration.continuousBrir=true;safe->modelledField.setToggleState(true,juce::dontSendNotification);
                    // refreshFromConfiguration reads the recipe, not the old
                    // widget selection. Keep import activation consistent with
                    // the Modelled checkbox without replacing an explicit recipe.
                    if(safe->configuration.field.mode==0)safe->configuration.field.mode=3;
                    if(safe->onDraftEdited)safe->onDraftEdited();safe->refreshFromConfiguration();safe->scheduleApply();
                });
            });
        }
        juce::MessageManager::callAsync([safe]{if(safe)safe->chooser.reset();});
    });
}
void SpatialRendererComponent::removeHrtfModel()
{
    if(!isEnabled())return;++modelImportGeneration;configuration.learnedHrtfEnabled=false;
    configuration.learnedHrtfFile.clear();configuration.learnedHrtfSha256.clear();
    if(onDraftEdited)onDraftEdited();refreshFromConfiguration();scheduleApply();
}
bool SpatialRendererComponent::attachResponses(const ImpulseBatchResult& batch,juce::String& error,bool draftOnly)
{
    if(!isEnabled()){error="Project editing is locked.";return false;}
    if(!applyImpulseBatch(configuration,batch,error))return false;
    if(onDraftEdited)onDraftEdited();
    candidates.setSelectedId(1,juce::dontSendNotification);scene->refresh(configuration);updatePreview();
    if(draftOnly||(workbenchMode&&workspaceSurface==WorkspaceSurface::headphoneBrirPreparation))
    {setStatus(juce::String::fromUTF8("원본 연결이 변경되었습니다. 준비 결과를 확인한 뒤 공간 구성에서 명시적으로 적용하세요."));updateEnabled();resized();return true;}
    setStatus("Responses attached. Preparing the selected Renderer; source files are unchanged.");requestApply();return true;
}
void SpatialRendererComponent::browse()
{
    if(chooser)return;chooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("렌더러 JSON 열기"),package.manifest,"*.json");
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe](const auto& dialog)
    {if(!safe)return;const auto file=dialog.getResult();if(file!=juce::File())safe->loadPackage(file);juce::MessageManager::callAsync([safe]{if(safe)safe->chooser.reset();});});
}
void SpatialRendererComponent::loadPackage(const juce::File& file){beginLoad(file,false);}
void SpatialRendererComponent::beginLoad(const juce::File& file,bool apply)
{
    if(pending)pending->cancelled.store(true);auto job=std::make_shared<Load>();job->apply=apply;
    if(apply)
    {
        job->expectedHash=package.hash;job->presetId=package.presets[(size_t)(candidates.getSelectedId()-2)].id;
        job->configurationSnapshot=juce::JSON::toString(serialise(configuration));job->input=(!usesHardwareInput||usesHardwareInput())?static_cast<RendererInput>(inputs.getSelectedId()):RendererInput::existing;
        job->direction=directions.getText().toStdString();job->retainEq=keepEq.getToggleState();job->destination=destination.getSelectedId()==1?RenderDestination::headphones:RenderDestination::speakers;
        job->useXtc=speakerXtc.getToggleState();
    }
    pending=job;pool.addJob([job,file]{job->result=loadRendererPackage(file,[job]{return job->cancelled.load();});job->ready.store(true);});
    setStatus(apply?"Validating package before preparing the common field...":"Reading optional lab package...");updateEnabled();startTimer(40);
}
void SpatialRendererComponent::timerCallback()
{
    if(isShowing()&&fieldImpulseOpen&&fieldImpulsePlot)
    {
        fieldImpulsePlot->setData(readFieldImpulsePreview?readFieldImpulsePreview(fieldImpulseEndpoint):nullptr);
        fieldImpulsePlot->setStatus(readFieldImpulsePreviewStatus?readFieldImpulsePreviewStatus(fieldImpulseEndpoint):juce::String::fromUTF8("적용된 공간 응답 연결을 기다리고 있습니다."));
    }
    if(isShowing()&&readPlaybackSummary)playback.setText(readPlaybackSummary(),juce::dontSendNotification);
    if(isShowing()){updateStatusDisplay();listeningControls.refresh();}
    if(isShowing())
    {
        const bool hardware=!usesHardwareInput||usesHardwareInput();
        if(workbenchMode)
        {if(sceneEditor&&sceneEditor->isSceneEditable()!=(usesHardwareInput&&usesHardwareInput())){refreshSceneEditor();resized();}}
        else if(sceneButton.isVisible()!=hardware){updateEnabled();resized();}
    }
    if(applyDue>0&&juce::Time::getMillisecondCounterHiRes()>=applyDue){applyDue=0;juce::String error;requestApply(error);}
    if(pending&&!pending->ready.load())return;
    if(applyDue==0)
    {
        if(!isShowing())stopTimer();
        else if(getTimerInterval()!=100)startTimerHz(10);
    }
    if(!pending)return;
    auto job=std::move(pending);
    if(!job->result){setStatus(juce::String::fromUTF8("렌더러 패키지 읽기 실패 · ")+job->result.error);updateEnabled();return;}
    if(job->apply)
    {
        if(job->expectedHash!=job->result.hash||job->configurationSnapshot!=juce::JSON::toString(serialise(configuration)))setStatus("Package or draft changed during preparation. Review and apply again.");
        else if(!isEnabled())setStatus("Project lock cancelled the pending apply.");
        else
        {
            const auto found=std::find_if(job->result.presets.begin(),job->result.presets.end(),[&](const auto& p){return p.id==job->presetId;});
            SpatialConfiguration next;juce::String error;
            if(found==job->result.presets.end())setStatus("Candidate identity changed.");
            else if(!configureRendererPreset(nativeValidationInput(configuration),*found,job->input,job->direction,job->retainEq,next,error))setStatus(error);
            else if(onApplyPreset)
            {
                // A package supplies the field. Keep the user's gain and input authoring.
                next.spatialAutoGain=configuration.spatialAutoGain;
                next.spatialGainTrimDb=configuration.spatialGainTrimDb;
                next.upmixMode=configuration.upmixMode;
                next.upmixBypassed=configuration.upmixBypassed;
                next.matrix=configuration.matrix;
                next.destination=job->destination;
                next.speakerXtcEnabled=job->useXtc;
                next.rendererMode=RendererMode::spatial;
                next.roleManagedOutputs=true;
                next.fixedRmsGain=true;
                setStatus("Preparing package field for the selected output adapter...");
                submitPlaybackConfiguration(next);
            }
        }
    }
    else
    {
        package=std::move(job->result);candidates.clear(juce::dontSendNotification);candidates.addItem(juce::String::fromUTF8("현재 프로젝트 · BRIR"),1);
        for(size_t i=0;i<package.presets.size();++i)candidates.addItem(package.presets[i].label,(int)i+2);
        candidates.setSelectedId(2,juce::dontSendNotification);updatePreview();setStatus(juce::String::fromUTF8("JSON 확인 완료 · 필터 미적용"));
    }
    updateEnabled();
}
void SpatialRendererComponent::openHardwareInputMapping()
{
    if(!isEnabled())return;
    if(workbenchMode)
    {
        refreshSceneEditor();return;
    }
    if(usesHardwareInput&&!usesHardwareInput())return;
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    showEditor(std::make_unique<SceneInputEditor>(configuration.scene,configuration.inputCount,configuration.directPcmSideSurround,
        [safe](const auto& value){if(!safe)return;safe->configuration.scene=value;safe->inputs.setSelectedId(1,juce::dontSendNotification);
            safe->scene->refresh(safe->configuration);if(safe->onDraftEdited)safe->onDraftEdited();safe->scheduleApply();}),"Hardware input / Scene sources & bass policy");
}
void SpatialRendererComponent::selectCandidate(int index){candidates.setSelectedId(index+2,juce::sendNotificationSync);}
PerceptualFieldSettings SpatialRendererComponent::readFieldControls() const
{
    auto f=configuration.field;f.directPolicy=directPolicy.getSelectedId()-1;f.decoderReference=decoderReference.getSelectedId()==2?1:0;f.enabled=true;f.mode=mode.getSelectedId()-1;f.taps=length.getSelectedId();
    f.directDb=parameters[0].getValue();f.earlyDb=parameters[1].getValue();f.lateDb=parameters[2].getValue();f.directWindowMs=parameters[3].getValue();f.earlyLowpassHz=20000;f.earlyAllpass=0;
    f.latePredelayMs=parameters[6].getValue();f.rtLowSeconds=parameters[7].getValue();f.rtHighSeconds=parameters[8].getValue();f.dampingHz=parameters[9].getValue();f.lateWidth=parameters[10].getValue();f.seed=(int)parameters[11].getValue();
    f.lateModel=lateModel.getSelectedId()==2?1:0;f.hasDirectionalLateRecipe=f.hasDirectionalLateRecipe||directionalRecipeAuthored||f.lateModel==1;
    f.directionalScattering=lateScattering.getToggleState();f.directionalMeanCompensation=lateMeanCompensation.getToggleState();
    for(size_t i=0;i<directionalRt.size();++i)f.directionalRtSeconds[i/3][i%3]=directionalRt[i].getValue();
    f.room.profile=roomProfile.getSelectedId();f.room.algorithm=3;
    if(f.room.profile>0||f.mode<=1){f.archivedRecipe=juce::var{};if(f.room.profile==0)f.room=perceptualRoomPreset(1);}
    f.room.size=roomParameters[0].getValue()/100;f.room.scattering=roomParameters[1].getValue()/100;
    f.room.audience=roomParameters[2].getValue()/100;f.room.earlyBuildMs=roomParameters[3].getValue();
    f.room.wallSplayDegrees=roomParameters[4].getValue();f.room.horizontalBeamDegrees=roomParameters[5].getValue();
    f.room.verticalBeamDegrees=roomParameters[6].getValue();f.room.earlyCeilingDb=roomParameters[7].getValue();
    for(size_t group=0;group<3;++group)for(size_t band=0;band<3;++band)f.room.absorption[group][band]=roomParameters[8+group*3+band].getValue()/100;
    return f;
}
SpatialConfiguration SpatialRendererComponent::decoderReferenceDraft() const
{
    // Public pending authoring flags, before any internal Scene adapter. Keep
    // their ordering consistent with requestApply; eligibility stays central.
    auto next=configuration;next.field=readFieldControls();
    next.spatialBypassed=listeningBypass;next.stereoListening=listeningStereo;next.stereoXtc=listeningStereoXtc;
    next.rendererMode=processing.getSelectedId()==2?RendererMode::spatial:RendererMode::direct;
    next.destination=destination.getSelectedId()==1?RenderDestination::headphones:RenderDestination::speakers;
    next.stereoXtcTracking=listeningTracking&&listeningStereoXtc&&next.destination==RenderDestination::headphones;
    if(listeningStereo)next.rendererMode=next.destination==RenderDestination::speakers&&speakerXtc.getToggleState()?RendererMode::xtcOnly:RendererMode::direct;
    next.field.enabled=next.rendererMode==RendererMode::spatial&&!listeningStereo&&candidates.getSelectedId()==1;
    next.headphoneRoom.mode=next.destination==RenderDestination::headphones&&speakerXtc.getToggleState()?1:0;
    if(next.headphoneRoom.mode==1){next.rendererMode=RendererMode::spatial;next.headphoneRoom.useSpeakerGenerator=true;}
    next.speakerXtcEnabled=processing.getSelectedId()==2&&speakerXtc.getToggleState();
    next.continuousBrir=modelledField.getToggleState();
    if(processing.getSelectedId()==4)
    {next.stereoListening=next.stereoXtc=next.stereoXtcTracking=false;next.destination=RenderDestination::speakers;next.field.enabled=false;next.headphoneRoom.mode=0;next.speakerXtcEnabled=false;}
    return next;
}
void SpatialRendererComponent::syncFieldControls(bool force)
{
    force=force||!isEnabled();
    const auto combo=[force](juce::ComboBox& c,int v){syncControl(c,v,force,[&]{c.setSelectedId(v,juce::dontSendNotification);});};
    const auto slider=[force](juce::Slider& c,double v){syncControl(c,v,force,[&]{c.setValue(v,juce::dontSendNotification);});};
    // The configured JUCE Button ignores setToggleState while disabled. Keep
    // the model value current, then force a quiet widget sync after unlocking.
    const auto toggle=[force](juce::ToggleButton& c,bool v){syncControl(c,v,force,[&]{if(c.isEnabled())c.setToggleState(v,juce::dontSendNotification);else c.getToggleStateValue()=v;});};
    if(force||!controlEditsPending)listeningPlan=configuration.listening;
    const int processingSource=configuration.stereoListening?2:configuration.rendererMode==RendererMode::spatial||configuration.rendererMode==RendererMode::legacy?2:4;
    syncControl(processing,processingSource,force,[&]
    {invalidHeadphoneBed=processingSource==4&&configuration.destination==RenderDestination::headphones;processing.setSelectedId(processingSource,juce::dontSendNotification);});
    // Preserve a pending presentation edit across unrelated source refreshes.
    const juce::Identifier stereoKey("renderer.stereoValue");
    if(force||!listeningControls.getProperties().contains(stereoKey)
        ||(bool)listeningControls.getProperties()[stereoKey]!=configuration.stereoListening)
    {listeningStereo=configuration.stereoListening;listeningControls.getProperties().set(stereoKey,listeningStereo);}
    const auto syncSelection=[&](const char* key,bool source,bool& selected)
    {if(force||!listeningControls.getProperties().contains(key)||(bool)listeningControls.getProperties()[key]!=source)
        {selected=source;listeningControls.getProperties().set(key,source);}};
    syncSelection("renderer.bypassSource",configuration.spatialBypassed,listeningBypass);
    syncSelection("renderer.stereoXtcSource",configuration.stereoXtc,listeningStereoXtc);
    syncSelection("renderer.stereoTrackingSource",configuration.stereoXtcTracking,listeningTracking);
    const auto distanceKey="renderer.trackingDistanceSource";
    if(force||!listeningControls.getProperties().contains(distanceKey)||(double)listeningControls.getProperties()[distanceKey]!=configuration.trackingDistanceMetres)
    {listeningDistance=configuration.trackingDistanceMetres;listeningControls.getProperties().set(distanceKey,listeningDistance);}
    combo(pcmOrder,configuration.directPcmSideSurround?2:1);
    toggle(speakerXtc,configuration.destination==RenderDestination::headphones
        ?configuration.headphoneRoom.mode==1&&configuration.headphoneRoom.useSpeakerGenerator
        :configuration.rendererMode==RendererMode::xtcOnly||(configuration.rendererMode==RendererMode::spatial&&configuration.speakerXtcEnabled));

    const auto& f=configuration.field;combo(directPolicy,f.directPolicy+1);combo(decoderReference,f.decoderReference+1);combo(mode,f.mode+1);combo(length,f.taps);
    combo(lateModel,f.lateModel+1);toggle(lateScattering,f.directionalScattering);toggle(lateMeanCompensation,f.directionalMeanCompensation);
    const juce::Identifier authoredKey("renderer.directionalAuthoredSource");
    if(force||!lateModel.getProperties().contains(authoredKey)||(bool)lateModel.getProperties()[authoredKey]!=f.hasDirectionalLateRecipe)
    {directionalRecipeAuthored=f.hasDirectionalLateRecipe;lateModel.getProperties().set(authoredKey,f.hasDirectionalLateRecipe);}
    for(size_t i=0;i<directionalRt.size();++i)slider(directionalRt[i],f.directionalRtSeconds[i/3][i%3]);
    toggle(modelledField,configuration.continuousBrir);
    toggle(learnedHrtf,configuration.learnedHrtfEnabled);
    learnedHrtfStatus.setText(configuration.learnedHrtfFile.isNotEmpty()?juce::File(configuration.learnedHrtfFile).getFileName():"No imported model; measured-response field is retained.",juce::dontSendNotification);
    const double values[]={f.directDb,f.earlyDb,f.lateDb,f.directWindowMs,f.earlyLowpassHz,f.earlyAllpass,f.latePredelayMs,f.rtLowSeconds,f.rtHighSeconds,f.dampingHz,f.lateWidth,(double)f.seed};
    for(int i=0;i<12;++i)slider(parameters[(size_t)i],values[i]);
    const bool retired=f.archivedRecipe.isObject()&&(fieldHasEarly(f.mode)||fieldHasLate(f.mode));
    combo(roomProfile,retired?0:f.room.profile);
    switch(roomProfile.getSelectedId())
    {
        case 1: roomProfile.setTooltip(juce::String::fromUTF8("RFZ · 앞벽과 옆벽을 벌려 청취점으로 돌아오는 첫 반사를 줄입니다. 중앙 보컬이나 타악기의 위치를 확인할 때 적합합니다.")); break;
        case 2: roomProfile.setTooltip(juce::String::fromUTF8("홀 · 먼 측벽과 높은 천장에서 돌아오는 소리와 긴 잔향으로 객석의 깊이를 만듭니다. 청중 점유율을 높이면 바닥 쪽 반사 에너지가 줄어듭니다.")); break;
        case 3: roomProfile.setTooltip(juce::String::fromUTF8("작은 확산 공간 · 가까운 측벽과 뒷벽에서 퍼지는 초기 반사로 작은 방의 거리감을 만듭니다. 천장과 바닥은 중·고역을 더 흡수합니다.")); break;
        default: break;
    }
    const double roomValues[]{f.room.size*100,f.room.scattering*100,f.room.audience*100,f.room.earlyBuildMs,f.room.wallSplayDegrees,
        f.room.horizontalBeamDegrees,f.room.verticalBeamDegrees,f.room.earlyCeilingDb};
    for(size_t i=0;i<8;++i)slider(roomParameters[i],roomValues[i]);
    for(size_t group=0;group<3;++group)for(size_t band=0;band<3;++band)slider(roomParameters[8+group*3+band],f.room.absorption[group][band]*100);
    combo(destination,configuration.destination==RenderDestination::headphones?1:2);
    toggle(autoGain,configuration.spatialAutoGain);slider(outputTrim,configuration.spatialGainTrimDb);
    toggle(keepEq,configuration.rawHeadphoneEqEnabled);combo(timing,configuration.filterLatency.mode==2?2:1);
    listeningControls.refresh();
}
ListeningSelection SpatialRendererComponent::listeningSelection() const
{ListeningSelection s{listeningStereo,speakerXtc.getToggleState(),destination.getSelectedId()==1,isEnabled()&&!pending,readAtmosGain?readAtmosGain():0.0};s.plan=listeningPlan;s.spatialBypassed=listeningBypass;s.stereoXtc=listeningStereoXtc;s.stereoXtcTracking=listeningTracking;s.trackingDistanceMetres=listeningDistance;s.bedDirect=processing.getSelectedId()==4||invalidHeadphoneBed;s.measuredYawCount=(int)configuration.measuredYawPoses.size();if(readWindowsInput)readWindowsInput(s);return s;}
bool SpatialRendererComponent::stagePlaybackDestination(bool headphones,bool speakerXtcChoice)
{
    const auto target=headphones?RenderDestination::headphones:RenderDestination::speakers;
    if(configuration.destination==target)
    {
        // Repair a stale selector without deriving a new listening mode from the widgets.
        if(destination.getSelectedId()!=(headphones?1:2))
        {
            destination.setSelectedId(headphones?1:2,juce::dontSendNotification);
            updateEnabled();updatePreview();resized();
        }
        return true;
    }
    auto next=decoderReferenceDraft();
    // Keep invalid, uncommitted field controls in the UI for explicit repair;
    // only a valid field snapshot may enter the selected-output draft.
    if(!validPerceptualField(next.field))next.field=configuration.field;
    next.trackingDistanceMetres=listeningDistance;
    next.directPcmSideSurround=pcmOrder.getSelectedId()==2;
    next.rawHeadphoneEqEnabled=keepEq.getToggleState();
    next.destination=target;
    if(headphones&&processing.getSelectedId()==4)
    {
        // A normal speaker BED has no ear target. Destination selection stages
        // headphone spatial rendering; it does not install or enable it.
        next.rendererMode=RendererMode::spatial;
        next.stereoListening=next.stereoXtc=next.stereoXtcTracking=false;
    }
    const bool xtc=headphones?next.stereoXtc:(next.stereoXtc||speakerXtcChoice);
    next.headphoneRoom.mode=headphones&&xtc?1:0;
    if(next.headphoneRoom.mode==1){next.headphoneRoom.useSpeakerGenerator=true;next.rendererMode=RendererMode::spatial;}
    else if(!headphones&&next.stereoListening)next.rendererMode=xtc?RendererMode::xtcOnly:RendererMode::direct;
    if(!headphones&&!xtc&&next.stereoListening){next.stereoListening=false;next.rendererMode=RendererMode::direct;}
    next.speakerXtcEnabled=xtc;next.stereoXtc=next.stereoListening&&xtc;
    next.stereoXtcTracking=headphones&&next.stereoXtc&&next.stereoXtcTracking;
    next.field.enabled=next.rendererMode==RendererMode::spatial&&!next.stereoListening;
    applyDue=0;
    if(pending){pending->cancelled.store(true);pending.reset();}
    // The session owns the same configuration by reference. Let it compare
    // against the previous value before the editor refreshes its controls.
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    if(onBrirPreparationDraft)onBrirPreparationDraft(next);
    else configuration=next;
    if(!safe||configuration.destination!=target)return false;
    // Explicit output selection owns this control even if the source-value
    // cache already matches the target while a pending combo edit differs.
    destination.setSelectedId(headphones?1:2,juce::dontSendNotification);
    syncFieldControls();
    // This control belongs to a different destination context even when its
    // underlying source boolean happens to equal the previous bank's value.
    if(speakerXtc.isEnabled())speakerXtc.setToggleState(xtc,juce::dontSendNotification);
    else speakerXtc.getToggleStateValue()=xtc;
    updateEnabled();updatePreview();resized();return true;
}
bool SpatialRendererComponent::selectPlaybackDestination(bool headphones,juce::String& error,bool speakerXtcChoice)
{
    error.clear();
    if(!isEnabled()||pending){error="Finish the current Renderer operation.";return false;}
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    if(!stagePlaybackDestination(headphones,speakerXtcChoice)||!safe)
    {error="The Renderer closed while staging the selected output.";return false;}
    return requestApply(error);
}
void SpatialRendererComponent::editListeningSelection(bool stereo,bool xtc)
{
    if(!isEnabled()||pending)return;
    if(xtc)listeningPlan.output=ListeningPlan::xtcPair;
    else if(listeningPlan.output==ListeningPlan::xtcPair)listeningPlan.output=ListeningPlan::direct;
    if(xtc&&destination.getSelectedId()==1)
    {
        // Keep the draft valid even if XTC is turned off, the destination is
        // changed, or a Project is saved before the coalesced apply completes.
        configuration.headphoneRoom.useSpeakerGenerator=true;
        configuration.headphoneRoom.physicalReferencePlayback=true;
    }
    invalidHeadphoneBed=false;
    if(destination.getSelectedId()==2&&!xtc)stereo=false;
    listeningBypass=false;listeningStereoXtc=stereo&&xtc;
    if(!listeningStereoXtc)listeningTracking=false;
    listeningStereo=stereo;
    candidates.setSelectedId(1,juce::dontSendNotification);
    // Stereo is a listening presentation within this workspace, not a third mode.
    processing.setSelectedId(2,juce::dontSendNotification);
    // Restore the editable button path before changing XTC after bypass.
    // A Value written while disabled may differ from JUCE's toggle cache.
    updateEnabled();speakerXtc.setToggleState(xtc,juce::dontSendNotification);speakerXtc.getToggleStateValue()=xtc;
    updateEnabled();updatePreview();resized();scheduleApply();
    // Discrete choices use the next timer tick instead of the slider debounce.
    applyDue=juce::Time::getMillisecondCounterHiRes();listeningControls.refresh();
}
void SpatialRendererComponent::editConventionalPlayback()
{
    if(!isEnabled()||pending||destination.getSelectedId()==1)return;
    listeningPlan.output=ListeningPlan::direct;
    invalidHeadphoneBed=false;listeningBypass=listeningStereo=listeningStereoXtc=listeningTracking=false;
    if(speakerXtc.isEnabled())speakerXtc.setToggleState(false,juce::dontSendNotification);else speakerXtc.getToggleStateValue()=false;
    processing.setSelectedId(4,juce::dontSendNotification);candidates.setSelectedId(1,juce::dontSendNotification);
    updateEnabled();updatePreview();resized();scheduleApply();
    // Discrete choices use the next timer tick instead of the slider debounce.
    applyDue=juce::Time::getMillisecondCounterHiRes();listeningControls.refresh();
}
void SpatialRendererComponent::editDownmix(bool enabled)
{
    if(!isEnabled()||pending||listeningBypass||processing.getSelectedId()==4
        ||(destination.getSelectedId()!=1&&!speakerXtc.getToggleState()))return;
    editListeningSelection(!enabled,speakerXtc.getToggleState());
}
void SpatialRendererComponent::editSpatialBypass(bool bypass)
{
    if(!isEnabled()||pending)return;
    listeningBypass=bypass;candidates.setSelectedId(1,juce::dontSendNotification);
    updateEnabled();updatePreview();resized();scheduleApply();listeningControls.refresh();
}
void SpatialRendererComponent::editStereoXtc(bool stereo)
{
    if(!isEnabled()||pending)return;
    if(stereo&&destination.getSelectedId()==1)
    {
        configuration.headphoneRoom.useSpeakerGenerator=true;
        configuration.headphoneRoom.physicalReferencePlayback=true;
    }
    invalidHeadphoneBed=false;
    listeningStereoXtc=stereo;listeningStereo=stereo;listeningBypass=false;
    listeningTracking=stereo&&destination.getSelectedId()==1&&listeningTracking;
    if(listeningTracking&&mode.getSelectedId()==1)mode.setSelectedId(2,juce::dontSendNotification);
    processing.setSelectedId(2,juce::dontSendNotification);
    candidates.setSelectedId(1,juce::dontSendNotification);
    updateEnabled();speakerXtc.setToggleState(stereo,juce::dontSendNotification);speakerXtc.getToggleStateValue()=stereo;
    updateEnabled();updatePreview();resized();scheduleApply();listeningControls.refresh();
}
void SpatialRendererComponent::editStereoTracking(bool on)
{
    if(on&&!configuration.measuredYawPoses.empty())return;
    if(!isEnabled()||pending||!listeningStereoXtc||destination.getSelectedId()!=1)return;
    listeningTracking=on;resized();scheduleApply();listeningControls.refresh();
    if(on&&mode.getSelectedId()==1)mode.setSelectedId(2,juce::dontSendNotification);
    updateEnabled();resized();
}
void SpatialRendererComponent::editTrackingDistance(double metres)
{
    if(!isEnabled()||pending||!std::isfinite(metres)||metres<1.5||metres>3)return;
    listeningDistance=metres;scheduleApply();listeningControls.refresh();
}
void SpatialRendererComponent::requestApply()
{juce::String error;requestApply(error,true);}
bool SpatialRendererComponent::requestApply(juce::String& error,bool regenerateVirtualReference)
{
    error.clear();
    const auto reject=[this,&error](const juce::String& reason,bool retry=true)
    {error=reason;setStatus(reason,retry);return false;};
    applyDue=0;
    if(pending||!isEnabled())return reject("Finish the current Renderer operation.",false);
    if(invalidHeadphoneBed&&!listeningBypass&&!listeningStereoXtc)
    {return reject(juce::String::fromUTF8("저장된 헤드폰 + BED 직접 출력은 사용할 수 없습니다. 공간 처리 또는 스테레오 XTC를 명시적으로 선택하세요."));}
    controlEditsPending=true;
    if(processing.getSelectedId()==2&&candidates.getSelectedId()>=2){beginLoad(package.manifest,true);return pending!=nullptr;}
    auto next=configuration;next.spatialBypassed=listeningBypass;next.stereoXtc=listeningStereoXtc;next.stereoListening=listeningStereo;next.rendererMode=processing.getSelectedId()==2?RendererMode::spatial:RendererMode::direct;
    next.stereoXtcTracking=listeningTracking&&listeningStereoXtc&&destination.getSelectedId()==1;next.trackingDistanceMetres=listeningDistance;
    if(listeningStereo)next.rendererMode=destination.getSelectedId()==2&&speakerXtc.getToggleState()?RendererMode::xtcOnly:RendererMode::direct;
    next.directPcmSideSurround=pcmOrder.getSelectedId()==2;
    const auto editedField=readFieldControls();
    if(validPerceptualField(editedField))next.field=editedField;
    else if(!next.spatialBypassed&&next.rendererMode==RendererMode::spatial&&!listeningStereo)
    {return reject(editedField.archivedRecipe.isObject()?"Stored filters are retained. Choose RFZ, Hall or Intimate before generating new room filters.":"Check field parameters: high-band decay must not exceed low-band decay.");}
    // Invalid, unapplied field edits must not prevent switching to PCM bypass
    // or Stereo XTC. Keep the last valid stored recipe for these dry modes.
    next.field.enabled=next.rendererMode==RendererMode::spatial&&!listeningStereo;
    if(next.field.enabled&&next.field.mode==0)next.brirPlaybackTaps=next.field.taps;
    next.enabled=true;next.rawBrirPlayback=true;next.projectWorkflow=true;next.sharedModel=false;
    next.roleManagedOutputs=true;next.fixedRmsGain=true;
    const bool virtualStereo=destination.getSelectedId()==1&&speakerXtc.getToggleState();
    next.headphoneRoom.mode=virtualStereo?1:0;
    if(virtualStereo){next.rendererMode=RendererMode::spatial;next.headphoneRoom.useSpeakerGenerator=true;}
    if(regenerateVirtualReference&&virtualStereo&&!next.spatialBypassed)next.headphoneRoom.physicalReferencePlayback=true;
    if(virtualStereo&&next.inputCount<2)return reject("Virtual Stereo XTC requires two active inputs.");
    next.destination=next.rendererMode==RendererMode::xtcOnly?RenderDestination::speakers:destination.getSelectedId()==1?RenderDestination::headphones:RenderDestination::speakers;
    next.continuousBrir=modelledField.getToggleState(); // Retain the preference while auditioning Stereo or XTC.
    next.speakerXtcEnabled=processing.getSelectedId()!=4&&(next.rendererMode==RendererMode::xtcOnly||speakerXtc.getToggleState());
    if(processing.getSelectedId()==4){next.stereoListening=false;next.stereoXtc=false;next.stereoXtcTracking=false;next.destination=RenderDestination::speakers;next.field.enabled=false;next.headphoneRoom.mode=0;next.speakerXtcEnabled=false;}
    next.rawHeadphoneEqEnabled=keepEq.getToggleState();
    if((!usesHardwareInput||usesHardwareInput())&&!next.stereoListening&&inputs.getSelectedId()!=1)
    {
        if(inputs.getSelectedId()==2&&next.inputCount<2)return reject("Stereo input requires two active inputs.");
        next.virtualLayout=inputs.getSelectedId()==3&&directions.getText()=="BC"?LayoutKind::monoRear:LayoutKind::combined;
        next.scene.sources.clear();
        if(inputs.getSelectedId()==2)next.scene.sources=pcmScene(2,false);
        else {const auto catalogue=channelCatalogue();const int at=findChannel(catalogue,directions.getText().toStdString());if(at<0)return reject("Choose an object direction.");const auto& d=catalogue.channels[(size_t)at];next.scene.sources.push_back({"Object 1",0,SceneSourceKind::object,{d.azimuthDegrees,d.elevationDegrees,1},1,0});}
    }
    next.listening=listeningPlan;
    if(next.listening.output!=ListeningPlan::inherited)
    {
        if(next.speakerXtcEnabled)next.listening.output=ListeningPlan::xtcPair;
        else if(processing.getSelectedId()==4||next.listening.output==ListeningPlan::xtcPair)
            next.listening.output=ListeningPlan::direct;
        if(next.listening.upmix()&&next.inputCount<2)return reject("Upmix requires FL and FR.");
        if(!next.stereoListening&&!next.spatialBypassed)
        {
            next.field.mode=0;
            next.continuousBrir=false;
            if(next.listening.room&&next.listening.canDesign(next.destination==RenderDestination::headphones)&&!next.listening.calibrated)
                return reject(juce::String::fromUTF8("방 가공을 적용하려면 1점 Omni 직접음 응답을 불러오세요."));
        }
    }
    // Validate the native playback projection without replacing the editable input settings.
    SpatialConfiguration checked;if(!deserialise(serialise(nativeValidationInput(next)),checked,error))return reject(error);
    setStatus("Preparing Renderer; existing playback remains active...");return submitPlaybackConfiguration(next,&error);
}
bool SpatialRendererComponent::submitPlaybackConfiguration(const SpatialConfiguration& next,juce::String* failure)
{
    juce::String error;
    if(failure)failure->clear();
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    const auto closed=[failure]{if(failure)*failure="The Renderer closed while validating the selected output.";return false;};
    const auto reject=[this,failure](juce::String reason)
    {if(reason.isEmpty())reason="The Renderer request was not accepted.";if(failure)*failure=reason;setStatus(reason,true);return false;};
    const bool brirAccepted=!validateBrirPreparation||validateBrirPreparation(next,error);
    if(!safe)return closed();
    if(!brirAccepted)
    {
        if(onBrirPreparationDraft)onBrirPreparationDraft(next);
        if(!safe){if(failure)*failure="The Renderer closed while staging the selected output.";return false;}
        return reject(error);
    }
    const bool playbackAccepted=!validatePlaybackConfiguration||validatePlaybackConfiguration(next,error);
    if(!safe)return closed();
    if(!playbackAccepted)return reject(error);
    if(onApplyPreset){controlEditsPending=false;onApplyPreset(next);return true;}
    return reject("The Renderer apply owner is unavailable.");
}
void SpatialRendererComponent::requestBypass(){if(pending){pending->cancelled.store(true);pending.reset();updateEnabled();}editSpatialBypass(true);requestApply();}
void SpatialRendererComponent::enablementChanged()
{
    if(!isEnabled()){applyDue=0;controlEditsPending=false;headphonePresets->cancelRequests();syncFieldControls();updateEnabled();}
    else {syncFieldControls(true);updateEnabled();resized();headphonePresets->refresh();}
    if(!isEnabled()){invalidateFeatureEditors();if(editorWindow)delete editorWindow.getComponent();}
    if(!isEnabled()&&pending&&pending->apply){pending->cancelled.store(true);pending.reset();updateEnabled();setStatus("Project lock cancelled the pending renderer apply.");}
}
void SpatialRendererComponent::visibilityChanged()
{
    // Switching tabs must not cancel an edit already queued for preparation.
    // Once that one request is delivered, timerCallback stops hidden-page work.
    if(isShowing()||pending||applyDue>0)startTimerHz(10);else stopTimer();
}
void SpatialRendererComponent::setStatus(const juce::String& text, bool retryAvailable)
{
    lastPreparationReport=text;
    localRetryAvailable=retryAvailable;
    updateStatusDisplay();
}
void SpatialRendererComponent::updateStatusDisplay()
{
    const auto progress=readPreparationStatus?readPreparationStatus():juce::String();
    auto text=progress.isNotEmpty()?progress:lastPreparationReport;
    if(workbenchMode&&text.contains("Assign HPL/HPR for headphones or an FL/FR pair"))
        text=destination.getSelectedId()==1?juce::String::fromUTF8("재생 구성에서 헤드폰 왼쪽·오른쪽 출력을 지정하세요."):juce::String::fromUTF8("재생 구성에서 전면 스피커 FL·FR 출력을 지정하세요.");
    const bool retryAvailable=!pending&&applyDue==0
        &&(localRetryAvailable||(readPreparationRetryAvailable&&readPreparationRetryAvailable()));
    if(status.getText()!=text){status.setText(text,juce::dontSendNotification);status.setTooltip(text);}
    if(displayedRetryAvailable!=retryAvailable){displayedRetryAvailable=retryAvailable;resized();}
    if(workbenchMode&&workspaceSurface==WorkspaceSurface::headphoneBrirPreparation)
    {
        const auto source=brirResponseStateText();
        if(brirPreparationSummary.getText()!=source){brirPreparationSummary.setText(source,juce::dontSendNotification);resized();}
    }
}
void SpatialRendererComponent::refreshFromConfiguration(bool replacingProject)
{
    // The project lock leaves the viewport enabled. A discarded editor timer
    // must not submit its old controls after a different document is installed.
    if(replacingProject){applyDue=0;controlEditsPending=false;}
    if(hasFeatureEditor()&&inlineEditorContext!=featureEditorContext())inlineEditors->invalidateSoon();
    syncFieldControls(replacingProject);scene->refresh(configuration);refreshSceneEditor();updatePreview();updateEnabled();resized();
    if(fieldImpulseOpen&&requestFieldImpulsePreview)requestFieldImpulsePreview(fieldImpulseEndpoint);
}
bool SpatialRendererComponent::fieldParameterVisible(size_t i) const
{
    const int m=mode.getSelectedId()-1;if(m<=0)return false;
    if(fieldHasLate(m)&&lateModel.getSelectedId()==2){if(i>=7&&i<=10)return false;if(i==11)return true;}
    if(i==0)return true;
    if(i==1)return fieldHasEarly(m);
    if(i==2||(i>=6&&i<=10))return fieldHasLate(m);
    if(i==3)return perceptualFieldPreparationPolicy(decoderReferenceDraft()).decoderContext==DecoderReferenceContext::measuredNonModelledScene
        ||(!configuration.learnedHrtfEnabled&&(directPolicy.getSelectedId()==1||modelledField.getToggleState()||listeningTracking));
    return false; // Per-event tone/phase and random-seed editors are retired.
}
bool SpatialRendererComponent::roomParameterVisible(size_t i) const
{
    const int m=mode.getSelectedId()-1;
    if(!fieldHasEarly(m)&&!fieldHasLate(m))return false;
    if(i==2)return roomProfile.getSelectedId()==2;
    if(i==3||i==7)return fieldHasEarly(m);
    if(i==4)return roomProfile.getSelectedId()==1;
    return true;
}
void SpatialRendererComponent::updateProcessingChoices()
{
    const bool headphones=destination.getSelectedId()==1;
    const int selected=processing.getSelectedId();
    if(headphones&&processing.indexOfItemId(4)>=0)
    {
        if(selected==4)invalidHeadphoneBed=true;
        processing.clear(juce::dontSendNotification);
        processing.addItem(juce::String::fromUTF8("공간 처리"),2);
        processing.setSelectedId(selected==4?0:selected,juce::dontSendNotification);
    }
    else if(!headphones&&processing.indexOfItemId(4)<0)
    {
        processing.addItem(juce::String::fromUTF8("일반 스피커 · BED·객체 / 룸 보정"),4);
        if(invalidHeadphoneBed){processing.setSelectedId(4,juce::dontSendNotification);invalidHeadphoneBed=false;}
    }
    if(processing.getSelectedId()==2)invalidHeadphoneBed=false;
}
void SpatialRendererComponent::updateEnabled()
{
    updateProcessingChoices();
    const bool idle=!pending,spatialMode=processing.getSelectedId()==2&&!listeningStereo,native=spatialMode&&candidates.getSelectedId()==1&&!listeningBypass;loadButton.setEnabled(idle);importButton.setEnabled(idle);candidates.setEnabled(idle);inputs.setEnabled(idle);directions.setEnabled(idle&&inputs.getSelectedId()==3);destination.setEnabled(idle&&processing.getSelectedId()!=4);keepEq.setEnabled(idle&&destination.getSelectedId()==1);speakerXtc.setEnabled(idle&&processing.getSelectedId()==2&&!listeningBypass);eqButton.setEnabled(idle&&destination.getSelectedId()==1);applyButton.setEnabled(idle);
    processing.setEnabled(idle);
    if(preparationEditor)preparationEditor->setEnabled(!listeningBypass);
    autoGain.setVisible(false);outputTrim.setVisible(false);pcmOrder.setVisible(processing.getSelectedId()==4);speakerXtc.setButtonText(spatialMode?"Virtual field via XTC (FL/FR)":destination.getSelectedId()==1?"Virtual speaker XTC":"Stereo XTC");directPolicy.setEnabled(idle&&native&&mode.getSelectedId()>1);mode.setEnabled(idle&&native);length.setEnabled(idle&&native);timing.setEnabled(idle&&(native||(processing.getSelectedId()==1&&destination.getSelectedId()==1&&speakerXtc.getToggleState())));
    const bool headphones=destination.getSelectedId()==1;
    const bool measured=!configuration.virtualBrirs.empty()&&(destination.getSelectedId()==1||speakerXtc.getToggleState());

    const bool modelledActive=modelledField.getToggleState()&&native&&(headphones?!speakerXtc.getToggleState():speakerXtc.getToggleState());
    const auto referencePolicy=perceptualFieldPreparationPolicy(decoderReferenceDraft());
    decoderReference.setEnabled(idle&&candidates.getSelectedId()==1);
    decoderReferenceStatus.setText(candidates.getSelectedId()!=1?juce::String::fromUTF8("저장된 공간 기준입니다. 변경하려면 가져온 응답·편집 가능한 공간을 선택하세요.")
        :decoderReference.getSelectedId()!=2?juce::String::fromUTF8("다음 준비: 공간 기준은 Direct를 따릅니다.")
        :referencePolicy.decoderContext==DecoderReferenceContext::measuredNonModelledScene?juce::String::fromUTF8("다음 준비: Early·Late에는 별도의 짧은 측정 기준을 사용하고 Direct는 선택한 정책을 유지합니다.")
        :referencePolicy.inactiveReason.trim(),juce::dontSendNotification);
    parameterLabels[3].setText(referencePolicy.decoderContext==DecoderReferenceContext::measuredNonModelledScene&&directPolicy.getSelectedId()==2
        ?juce::String::fromUTF8("기준 창 (ms)"):juce::String::fromUTF8("짧은 창 (ms)"),juce::dontSendNotification);
    sourceButton.setEnabled(idle&&measured);timingButton.setEnabled(idle&&measured);timing.setEnabled(idle&&measured);
    directPolicy.setEnabled(idle&&native&&measured&&mode.getSelectedId()>1&&!modelledActive);
    const auto& anchors=configuration.virtualBrirs;
    const bool physicalStereoAnchors=!headphones&&speakerXtc.getToggleState()&&anchors.size()==2
        &&((anchors[0].channelId=="FL"&&anchors[1].channelId=="FR")||(anchors[0].channelId=="FR"&&anchors[1].channelId=="FL"))
        &&anchors[0].stereoFile.isNotEmpty()&&anchors[1].stereoFile.isNotEmpty()
        &&validMeasuredDirection(anchors[0])&&validMeasuredDirection(anchors[1]);
    const bool measuredHeadphones=headphones&&!configuration.measuredYawPoses.empty();
    modelledField.setEnabled(idle&&(measuredHeadphones?modelledField.getToggleState():
        native&&(anchors.size()>=3||physicalStereoAnchors)&&(headphones?!speakerXtc.getToggleState():speakerXtc.getToggleState())));
    modelledField.setTooltip(physicalStereoAnchors
        ?juce::String::fromUTF8("실측 FL/FR 두 방향으로 모델 필드를 만듭니다. 다른 방향은 추가 실측이 아닌 모델 추정입니다. 물리 XTC와 회전 필드는 별도로 준비됩니다.")
        :juce::String::fromUTF8("측정 직접음으로 회전 가능한 모델 필드를 만듭니다. 측정하지 않은 방향은 모델 추정입니다. 실제 공간 응답 전체를 그대로 재현하는 모드가 아닙니다."));
    modelledField.setButtonText(modelledField.getToggleState()&&!modelledActive
        ?"Modelled BRIR (stored; inactive in this mode)":juce::String::fromUTF8("모델 BRIR + 회전 머리 추적 (실험)"));
    if(measuredHeadphones)
    {
        modelledField.setButtonText(juce::String::fromUTF8(modelledField.getToggleState()?
            "실측 각도를 쓰려면 모델 BRIR 끄기":"각도별 실측 BRIR 연결됨"));
        modelledField.setTooltip(juce::String::fromUTF8("각도별 측정과 모델 BRIR은 함께 사용할 수 없습니다. 머리 추적 화면에서 중앙을 맞추세요."));
    }
    const bool trackedStereo=listeningStereoXtc&&listeningTracking&&destination.getSelectedId()==1&&!listeningBypass;
    mode.setItemEnabled(1,!modelledActive&&!trackedStereo);
    length.setItemEnabled(131072,!trackedStereo);
    if(trackedStereo){mode.setEnabled(idle);length.setEnabled(idle);directPolicy.setEnabled(false);}
    for(size_t i=0;i<parameters.size();++i)
        parameters[i].setEnabled(idle&&(native||trackedStereo)&&fieldParameterVisible(i));
    roomProfile.setEnabled(idle&&(native||trackedStereo)&&(fieldHasEarly(mode.getSelectedId()-1)||fieldHasLate(mode.getSelectedId()-1)));
    const bool hasLate=fieldHasLate(mode.getSelectedId()-1),directionalLate=hasLate&&lateModel.getSelectedId()==2;
    lateModel.setEnabled(idle&&(native||trackedStereo)&&hasLate);lateDirection.setEnabled(idle&&(native||trackedStereo)&&directionalLate);
    lateScattering.setEnabled(idle&&(native||trackedStereo)&&directionalLate);lateMeanCompensation.setEnabled(idle&&(native||trackedStereo)&&directionalLate&&lateScattering.getToggleState());
    for(auto& slider:directionalRt)slider.setEnabled(idle&&(native||trackedStereo)&&directionalLate);
    parameterLabels[1].setText("Early level rel. direct (dB)",juce::dontSendNotification);
    parameterLabels[2].setText("Late level rel. direct (dB)",juce::dontSendNotification);
    parameters[1].setTooltip("Scales surviving reflection paths relative to Direct. No per-source energy matching; absorbed or steered-away energy stays removed.");
    parameters[2].setTooltip("Scales the reserved diffuse sends relative to Direct. No per-source energy matching.");
    parameters[7].setTooltip("Low-band reference decay before surface loss. Inspect actual rendered decay separately.");
    parameters[8].setTooltip("High-band reference decay before surface loss. Not a measured room RT60.");
    for(size_t i=0;i<roomParameters.size();++i)roomParameters[i].setEnabled(idle&&(native||trackedStereo)&&roomParameterVisible(i));
    listeningControls.refresh();
}
void SpatialRendererComponent::refreshResponseList()
{
    if(!responseListModel)return;
    int selected=-1;
    for(size_t i=0;i<configuration.virtualBrirs.size();++i)
        if(juce::String(configuration.virtualBrirs[i].channelId)==selectedResponseId){selected=(int)i;break;}
    if(selected<0&&!configuration.virtualBrirs.empty())selected=0;
    responseList.updateContent();
    if(selected>=0)responseList.selectRow(selected);else responseList.deselectAllRows();
    refreshSelectedResponse();
}
juce::String SpatialRendererComponent::brirResponseStateText() const
{
    const bool preparing=readBrirSourcePreparing&&readBrirSourcePreparing();
    const bool armed=!preparing&&readBrirSourceArmed&&readBrirSourceArmed();
    const auto state=armed?juce::String::fromUTF8("Armed · 공간 구성에 사용할 현재 응답")
        :preparing?juce::String::fromUTF8("응답 처리 중"):juce::String::fromUTF8("현재 원본·설정 응답 미확정");
    const auto detail=readBrirSourcePreparationStatus?readBrirSourcePreparationStatus():juce::String{};
    return state+(detail.isNotEmpty()?"\n"+detail:juce::String{});
}
void SpatialRendererComponent::refreshSelectedResponse()
{
    const int row=responseList.getSelectedRow();
    juce::String text;
    if(juce::isPositiveAndBelow(row,(int)configuration.virtualBrirs.size()))
    {
        const auto& response=configuration.virtualBrirs[(size_t)row];selectedResponseId=juce::String(response.channelId);
        text=selectedResponseId+juce::String::fromUTF8(" · 원본 파일\nBRIR: ")
            +(response.stereoFile.isNotEmpty()?response.stereoFile:juce::String::fromUTF8("연결 없음"));
        if(response.stereoFile.isNotEmpty())text+=juce::String::fromUTF8("\n귀 채널: L ")+juce::String(response.leftChannel+1)+" / R "+juce::String(response.rightChannel+1);
        text+=juce::String::fromUTF8("\nORIR: ")+(response.omniFile.isNotEmpty()?response.omniFile:juce::String::fromUTF8("연결 없음"));
        if(response.omniFile.isNotEmpty())text+=juce::String::fromUTF8(" · 채널 ")+juce::String(response.omniChannel+1);
        text+=juce::String::fromUTF8("\n측정 거리: ")+juce::String(response.distanceMetres,2)+" m";
    }
    else {selectedResponseId.clear();text=juce::String::fromUTF8("연결된 BRIR / ORIR 원본이 없습니다.");}
    text+=juce::String::fromUTF8("\n프로젝트: ")+(configuration.destination==RenderDestination::headphones?juce::String::fromUTF8("헤드폰"):juce::String::fromUTF8("스피커"))
        +" · "+juce::String(configuration.inputCount)+juce::String::fromUTF8(" 입력 · ")+juce::String(makeLayout(configuration.listeningLayout).label);
    if(responseInformation.getText()!=text)responseInformation.setText(text,false);
}
void SpatialRendererComponent::updatePreview()
{
    refreshResponseList();
    juce::StringArray brirs,orirs;
    for(const auto& response:configuration.virtualBrirs)
    {if(response.stereoFile.isNotEmpty())brirs.addIfNotAlreadyThere(response.stereoFile);if(response.omniFile.isNotEmpty())orirs.addIfNotAlreadyThere(response.omniFile);}
    const auto names=[](const juce::StringArray& paths){juce::StringArray out;for(const auto& path:paths)out.add(juce::File(path).getFileName());return out.joinIntoString("\n");};
    brirAssets.setText(brirs.isEmpty()?juce::String::fromUTF8("BRIR 없음 · 내장 HRTF 사용 가능"):names(brirs),false);brirAssets.setTooltip(brirs.joinIntoString("\n"));
    orirAssets.setText(orirs.isEmpty()?juce::String::fromUTF8("ORIR 미연결"):names(orirs),false);orirAssets.setTooltip(orirs.joinIntoString("\n"));
    const bool nativeSpeakers=processing.getSelectedId()==2&&destination.getSelectedId()==2&&!speakerXtc.getToggleState();
    const juce::String firstField=nativeSpeakers?"No added field (native speakers)":configuration.virtualBrirs.empty()?"Direct HRTF (no added field)":juce::String::fromUTF8("측정 전체 응답");
    if(mode.getItemText(0)!=firstField){const int selected=mode.getSelectedId();mode.changeItemText(1,firstField);mode.setSelectedId(selected,juce::dontSendNotification);}
    if(processing.getSelectedId()!=2||listeningStereo)
    {
        if(listeningStereo&&destination.getSelectedId()==1&&speakerXtc.getToggleState())
        {details.setText("Virtual Stereo XTC uses the FL/FR pair already imported for headphone virtualization. Stereo input -> XTC C -> retained virtual room H -> headphone correction. Virtual XTC settings selects full, gated or frequency-decayed design responses for C; playback retains H. No second virtual BRIR import. Physical speaker XTC measurements remain separate.\n\nProject save stores the exact compiled filters. Preparation is asynchronous; an unsuccessful design keeps the installed audio. This is a one-position simulation, not proof of real-speaker cancellation or preference.",false);return;}
        details.setText(listeningStereo
            ?"Stereo target: FL/FR, with optional physical speaker XTC or headphone virtual FL/FR H*C. No added spatial field. Other named channels and objects are excluded from the two-ear target. Windows input format remains independent and is never changed by this selection.\n\nFixed reference RMS calibrates filters; the independent Atmos programme level is applied after decode and is not normalised away."
            :"BED direct / AVR speakers: named BED channels go directly to matching speaker channels; objects render to the configured geometry. Use Scene / bass to edit sources. Custom outputs receive rendered endpoints; all bass and tactile outputs share the Scene.\n\nNo field or XTC is applied. Fixed reference RMS and Room/output correction remain active.",false);
        return;
    }
    juce::String text;const int index=candidates.getSelectedId()-2;
    if(juce::isPositiveAndBelow(index,(int)package.presets.size())){const auto& p=package.presets[(size_t)index];text=p.label+"\n"+p.description+"\n"+package.provenance+"\nPackage already contains its full field; no additional Early/Late is added.\n\n";}
    else
    {
        text=juce::String((int)configuration.virtualBrirs.size())+" response directions attached. Source files are never rewritten.\n";
        for(const auto& b:configuration.virtualBrirs)text+=juce::String(b.channelId)+": "+juce::File(b.stereoFile).getFileName()+" [L "+juce::String(b.leftChannel+1)+", R "+juce::String(b.rightChannel+1)+"]"+(b.omniFile.isNotEmpty()?" + ORIR":"")+"\n";
    }
    text+=(!usesHardwareInput||usesHardwareInput())?"\nHardware inputs: see Playback > Hardware input mapping for channel-to-direction assignments.\n":"\nVirtual input: channel identities and object metadata come from the incoming format. See Playback > Live input.\n";
    text+="BRIR Preparation groups source-room correction, bass replacement and recording-prefix analysis. Direct-feature alignment and paired ITD are separate from removing a shared recording prefix. No shared recording clock can be inferred from WAV files.\n";
    text+="Direct base uses linked-ear frequency-dependent decay suppression, or an optional short window. Neither isolates a perfectly anechoic HRIR. Early delay is relative to the source direct centre; recording prefix noise adds no hidden guard. Event filters add their own phase. Late uses one shared eight-port FDN. Inspect residual room energy and tail truncation.\n";
    text+="\nPCM / object descriptors -> common Scene -> Direct/Early/Late and bass allocation -> complete endpoints -> output calibration/protection -> device PCM. No separate original-input SUB/TR route.\n";
    if(nativeSpeakers)text+="Native speakers use a parametric directional field. Imported ear responses and source-room conditioning apply to headphone / XTC strategies, not this physical-speaker field.\n";
    text+="Physical speakers use actual geometry. Headphones use the ear target and headphone correction. Static XTC and Custom FIRs are compiled into the same Renderer transfer; output room correction follows. Joint room/XTC optimization is not implemented.\n";
    text+="Scene / bass edits BED, object and LFE identities in every mode. Object pose events interpolate continuously; the current UI edits their initial pose. New Windows-format switching and headphone virtual-XTC listening require device verification. FDFDN and listening preference are not implemented. Exact Project saves preserve prepared FIRs.";
    details.setText(text,false);
}
void SpatialRendererComponent::resized()
{
    if(hasFeatureEditor()){inlineEditors->setBounds(getLocalBounds());inlineEditors->toFront(false);return;}
    fieldImpulseButton.setVisible(false);if(fieldImpulsePlot)fieldImpulsePlot->setVisible(false);

    const bool dedicatedSurface=workbenchMode&&workspaceSurface!=WorkspaceSurface::speakerVirtualization;
    if(dedicatedSurface)viewSwitch.setVisible(false);
    if(!dedicatedSurface)
    {
        for(auto* item:std::initializer_list<juce::Component*>{&prepareBrirButton,&originalBrirButton,&brirPreparationSummary,
            &responseListHeading,&responseResultHeading,&responseList,&responseInformation,&compareResponses,&closeComparison,
            &workspaceHeading,&workspaceContext})item->setVisible(false);
        if(virtualXtcEditor)virtualXtcEditor->setVisible(false);
        if(responseImporter)responseImporter->setVisible(responseEditorOpen&&!workbenchMode);
        if(comparison)comparison->setVisible(false);
    }
    processing.setVisible(!dedicatedSurface);
    auto area=getLocalBounds();
    const bool sourcePage=workbenchMode&&workspaceSurface==WorkspaceSurface::headphoneBrirPreparation;
    const bool hideHeader=sourcePage||(workbenchMode&&workspaceSurface==WorkspaceSurface::speakerPhysicalXtc&&showXtcExpert&&!showXtcExpert());
    reportButton.setVisible(!workbenchMode&&!hideHeader);status.setVisible(!hideHeader);
    auto header=area.removeFromTop(hideHeader?0:workbenchMode?38:46).reduced(16,4);
    title.setVisible(!workbenchMode);
    if(workbenchMode)
    {
        // Primary actions stay on the visible left edge even when a deep
        // editor requires horizontal overflow in the narrow outer viewport.

        if(!studioPlayback&&workspaceSurface==WorkspaceSurface::speakerVirtualization){processing.setBounds(header.removeFromLeft(220));header.removeFromLeft(10);}
        if(reportButton.isVisible()){reportButton.setBounds(header.removeFromLeft(165));header.removeFromLeft(12);}
        status.setBounds(header);
    }
    else {processing.setBounds(header.removeFromRight(240));header.removeFromRight(10);reportButton.setBounds(header.removeFromRight(165));title.setBounds(header);}
    authoringSection.setItemEnabled(2,configuration.destination==RenderDestination::headphones);
    authoringSection.setVisible(!workbenchMode);
    if(!workbenchMode)authoringSection.setBounds(area.removeFromTop(44).reduced(16,2));
    auto progress=workbenchMode?juce::Rectangle<int>{}:area.removeFromTop(40).reduced(16,0);
    applyButton.setVisible(!hideHeader&&displayedRetryAvailable);applyButton.setButtonText(juce::String::fromUTF8("설정 재적용"));
    if(!hideHeader&&displayedRetryAvailable)
    {
        if(workbenchMode){auto retry=area.removeFromTop(34).reduced(16,0);applyButton.setBounds(retry.removeFromLeft(165));}
        else applyButton.setBounds(progress.removeFromRight(165).reduced(2));
    }
    if(!workbenchMode)status.setBounds(progress);
    playback.setVisible(false);
    bypassButton.setVisible(false);viewport.setBounds(area);
    if(dedicatedSurface){layoutWorkspaceSurface();return;}
    // Reserve the potential vertical bar once so adding deep content cannot
    // silently widen the panel past the actual client viewport.
    const int width=std::max(280,viewport.getWidth()-viewport.getScrollBarThickness());
    const bool spatialMode=processing.getSelectedId()==2&&!listeningStereo;
    const bool virtualStereo=destination.getSelectedId()==1&&speakerXtc.getToggleState();
    const bool hardware=!usesHardwareInput||usesHardwareInput();
    const bool prep=(spatialMode||virtualStereo)&&preparationEditor&&(!workbenchMode||workspaceSurface==WorkspaceSurface::headphoneBrirPreparation);
    const bool columns=width>=1400&&prep;
    const int inner=width-32,gap=16;
    const int leftWidth=columns?(inner-gap)/2:inner;
    const int rightX=16+leftWidth+gap,rightWidth=inner-leftWidth-gap;
    const int prepWidth=columns?rightWidth:inner;
    const int importHeight=responseImporter&&responseEditorOpen&&!workbenchMode?860:0;
    const int prepBody=prep&&preparationHeight?preparationHeight(prepWidth):0;
    const bool headphones=destination.getSelectedId()==1;
    const bool modelledActive=modelledField.getToggleState()&&spatialMode&&(headphones?!speakerXtc.getToggleState():speakerXtc.getToggleState())&&candidates.getSelectedId()==1;
    const bool trackedStereo=virtualStereo&&listeningStereoXtc&&listeningTracking&&!listeningBypass;
    const bool measuredHeadphones=headphones&&!configuration.measuredYawPoses.empty();
    const bool resolveHrtf=measuredHeadphones&&configuration.learnedHrtfEnabled;
    const bool fieldVisible=spatialMode||trackedStereo||resolveHrtf;
    const bool assets=(spatialMode||virtualStereo)&&!workbenchMode;
    const int monitorWidth=inner<760?276:juce::jlimit(318,570,inner*39/100);
    const int listeningWidth=workbenchMode?inner:leftWidth-36;
    const int listeningControlsHeight=listeningControls.getPreferredHeight(listeningWidth);
    const int listeningHeight=listeningControlsHeight;
    const int monitorAllowance=workbenchMode?0:266;
    const bool exportAlias=!workbenchMode&&!ui::usesCanonicalNavigation(*this);
    const int leftHeight=monitorAllowance+24+34+4+(headphones||hardware?28:0)+(workbenchMode?0:listeningHeight)
        +(virtualStereo?32:8)+(headphones?headphonePresets->getPreferredHeight()+8:0)+(assets?24+42+42+38+(exportAlias?42:0)+(spatialMode?34:0):0)
        +(!assets&&spatialMode?34:0)+((processing.getSelectedId()==4||listeningBypass)&&hardware?32:0);
    const int topBase=columns?std::max(leftHeight,prepBody):leftHeight+(prep?prepBody+16:0);
    const int topHeight=topBase+(importHeight?importHeight+16:0);
    const bool showXtc=destination.getSelectedId()==2&&speakerXtc.getToggleState()&&(!workbenchMode||workspaceSurface==WorkspaceSurface::speakerPhysicalXtc);
    const int tools=showXtc&&outputTools&&outputHeight?outputHeight(inner):0;
    const bool editableScene=sceneEditor&&sceneEditor->isSceneEditable();
    const int fieldWidth=inner;
    const int gridColumns=width>=1800?3:width>=1100?2:1;
    std::array<size_t,12> fieldIndices{};std::array<size_t,17> roomIndices{};int fieldCount=0,roomCount=0;
    for(size_t i=0;i<parameters.size();++i)if(fieldParameterVisible(i))fieldIndices[(size_t)fieldCount++]=i;
    for(size_t i=0;i<roomParameters.size();++i)if(roomParameterVisible(i))roomIndices[(size_t)roomCount++]=i;
    const int gridRows=(fieldCount+gridColumns-1)/gridColumns,roomRows=(roomCount+gridColumns-1)/gridColumns;
    const bool showRoom=fieldVisible&&roomCount>0;
    const bool showLateModel=fieldVisible&&fieldHasLate(mode.getSelectedId()-1),showDirectional=showLateModel&&lateModel.getSelectedId()==2;
    const int directionalHeight=showLateModel?38+(showDirectional?38+36*3+36:0):0;
    const bool referenceVisible=fieldVisible||decoderReference.getSelectedId()==2;
    const int referenceHeight=referenceVisible?74:0;
    const int fieldHeight=(fieldVisible?((modelledActive||trackedStereo||resolveHrtf)?164:88)+36*gridRows+(showRoom?38+36*roomRows:0)+78+directionalHeight:referenceVisible?24:0)+referenceHeight;

    const bool sourceActions=workbenchMode&&(spatialMode||virtualStereo);

    const bool switchable=workbenchMode&&editableScene;
    const bool editPlan=switchable&&viewSwitch.getToggleState();
    viewSwitch.setVisible(false);
    const int presetHeight=workbenchMode&&spatialMode?(inner<620&&candidates.getNumItems()>1?92:48):0;
    constexpr int dspHeight=StudioPlaybackPanel::preferredHeight;
    const int sceneHeight=juce::jlimit(242+dspHeight,620,viewport.getHeight()-presetHeight-listeningHeight-42);
    const bool stackRoom=inner<760;
    const int inspectorHeight=editPlan?std::max(338,sceneHeight-dspHeight-12):230;
    const int mainHeight=stackRoom?sceneHeight+12+std::max(inspectorHeight,dspHeight):
        std::max(sceneHeight,inspectorHeight+12+dspHeight);
    const int workbenchHeight=workbenchMode?presetHeight+mainHeight+listeningHeight+256:0;
    const int contentHeight=16+topHeight+16+fieldHeight+(tools?tools+42:0)+workbenchHeight+(workbenchMode?208:0);
    if(!workbenchMode)panel.setSize(width,std::max(contentHeight,viewport.getHeight()));
    if(inputMonitor)inputMonitor->setBounds(16,16,leftWidth,254);
    subtitle.setVisible(false);scene->setVisible(workbenchMode);
    details.setVisible(false); // Full provenance remains available in the report.
    const auto sourceCard=juce::Rectangle<int>(16,16+monitorAllowance,leftWidth,leftHeight-monitorAllowance);
    auto left=sourceCard.reduced(18,12);
    headphonePresets->setVisible(headphones);eqButton.setVisible(headphones);keepEq.setVisible(headphones);
    auto row=left.removeFromTop(34);outputLabel.setBounds(row.removeFromLeft(105));
    if(headphones){eqButton.setBounds(row.removeFromRight(195));row.removeFromRight(8);}destination.setBounds(row);
    left.removeFromTop(4);row=left.removeFromTop(headphones||hardware?28:0);keepEq.setBounds(row.removeFromLeft(headphones?210:0));
    sceneButton.setBounds(row.removeFromRight(hardware?170:0));
    speakerXtc.setVisible(false);
    listeningControls.setBounds(left.removeFromTop(listeningControlsHeight));

    virtualXtcSettings.setVisible(virtualStereo&&!workbenchMode);
    if(virtualStereo){auto controls=left.removeFromTop(32);if(listeningTracking)trackingButton.setBounds(controls.removeFromRight(150));virtualXtcSettings.setBounds(controls);}
    else left.removeFromTop(8);
    sourceLabel.setVisible(false);candidates.setVisible(spatialMode&&(!workbenchMode||candidates.getNumItems()>1));loadButton.setVisible(spatialMode);
    importButton.setVisible((spatialMode||virtualStereo)&&!workbenchMode);
    exportInstalledButton.setVisible(exportAlias&&(spatialMode||virtualStereo)&&headphones);
    if(spatialMode||virtualStereo)
    {
        if(headphones){headphonePresets->setBounds(left.removeFromTop(headphonePresets->getPreferredHeight()+2));left.removeFromTop(6);}
        if(assets)
        {
            assetsTitle.setBounds(left.removeFromTop(24));
            row=left.removeFromTop(42);brirAssetLabel.setBounds(row.removeFromLeft(60));brirAssets.setBounds(row.reduced(2));
            row=left.removeFromTop(42);orirAssetLabel.setBounds(row.removeFromLeft(60));orirAssets.setBounds(row.reduced(2));
            row=left.removeFromTop(38);importButton.setBounds(row);importButton.setButtonText(importHeight?juce::String::fromUTF8("파일 편집기 닫기"):juce::String::fromUTF8("BRIR / ORIR 파일 변경..."));
            if(exportAlias){left.removeFromTop(4);exportInstalledButton.setBounds(left.removeFromTop(38));}else exportInstalledButton.setBounds({});
        }
        if(spatialMode){row=left.removeFromTop(34);loadButton.setBounds(row.removeFromRight(190));row.removeFromRight(8);candidates.setBounds(row);}
    }
    else if(headphones){headphonePresets->setBounds(left.removeFromTop(headphonePresets->getPreferredHeight()+2));left.removeFromTop(6);}
    for(auto* item:std::initializer_list<juce::Component*>{&assetsTitle,&brirAssetLabel,&orirAssetLabel,&brirAssets,&orirAssets})item->setVisible((spatialMode||virtualStereo)&&!workbenchMode);
    if(responseImporter&&importHeight)responseImporter->setBounds(16,topBase+32,inner,importHeight);
    sceneButton.setVisible(hardware&&!workbenchMode);
    pcmOrder.setVisible((processing.getSelectedId()==4||listeningBypass)&&hardware);pcmOrder.setBounds(left.removeFromTop(32));
    for(auto* item:std::initializer_list<juce::Component*>{&inputLabel,&inputs,&directionLabel,&directions,&sourceButton,&timingButton,&timing,&autoGain,&outputTrim})item->setVisible(false);
    const int prepX=columns?rightX:16,prepY=columns?16:16+leftHeight+16;
    if(preparationEditor)
    {
        const bool savedPreparation=configuration.learnedHrtfEnabled&&(modelledActive||trackedStereo);
        preparationEditor->setEnabled(!savedPreparation);learnedHrtfStatus.setTooltip(savedPreparation?"Direct-sound preparation is saved inside the imported model. Refit the model offline to change it, or turn off Use imported HRTF model to edit measured BRIR preprocessing.":juce::String());
        preparationEditor->setVisible(prep);preparationEditor->setBounds(prepX,prepY,prepWidth,columns?std::max(leftHeight,prepBody):prepBody);
    }
    panel.cards={sourceCard,fieldHeight>0?juce::Rectangle<int>(16,32+topHeight,inner,fieldHeight):juce::Rectangle<int>{}};
    panel.repaint();
    auto field=juce::Rectangle<int>(16,32+topHeight,fieldWidth,fieldHeight).reduced(12,6);
    decoderReference.setVisible(referenceVisible);decoderReferenceStatus.setVisible(referenceVisible);
    if(referenceVisible)
    {decoderReference.setBounds(field.removeFromTop(32));field.removeFromTop(2);decoderReferenceStatus.setBounds(field.removeFromTop(36));field.removeFromTop(4);}
    if(playbackManaged){destination.setEnabled(false);destination.setTooltip("Select Speakers or Headphones in Playback. Shared Spatial settings are retained.");headphonePresets->setVisible(false);keepEq.setVisible(false);eqButton.setVisible(false);}
    for(auto* item:std::initializer_list<juce::Component*>{&fieldLabel,&length,&mode,&directPolicy,&eventLabel})item->setVisible(fieldVisible);
    row=field.removeFromTop(34);fieldLabel.setBounds(row.removeFromLeft(105));length.setVisible(fieldVisible&&mode.getSelectedId()>1);if(length.isVisible()){length.setBounds(row.removeFromRight(160));row.removeFromRight(8);}mode.setBounds(row);
    field.removeFromTop(6);row=field.removeFromTop(32);if(spatialMode&&(headphones||speakerXtc.getToggleState()))modelledField.setBounds(row.removeFromLeft(std::max(420,row.getWidth()/2)));
    trackingButton.setVisible(!workbenchMode && !ui::usesCanonicalNavigation(*this)
                              && (modelledActive || (virtualStereo && listeningTracking)));
    trackingButton.setEnabled((bool)onHeadTrackingRequested);
    if(modelledActive && trackingButton.isVisible())trackingButton.setBounds(row.removeFromRight(150));
    const bool physicalPairModel=modelledActive&&!configuration.learnedHrtfEnabled&&destination.getSelectedId()==2&&configuration.virtualBrirs.size()==2;
    modelledHint.setText(physicalPairModel?juce::String::fromUTF8("실측 FL/FR 기준 · 나머지 방향은 모델 추정")
        :configuration.learnedHrtfEnabled?"Imported full-support HRTF bank; grid and source are recorded in the Preparation report.":trackedStereo?"Current-pose virtual FL/FR plant; same selected XTC generator follows the listener.":juce::String::fromUTF8("직접 HRTF: 양 귀 연동 짧은 창"),juce::dontSendNotification);
    modelledHint.setBounds(row);modelledHint.setVisible((modelledActive||trackedStereo)&&row.getWidth()>=260);
    directPolicy.setBounds(row);directPolicy.setVisible(fieldVisible&&mode.getSelectedId()>1&&spatialMode&&!modelledActive);field.removeFromTop(8);
    const bool learnedVisible=measuredHeadphones?resolveHrtf:(modelledActive||trackedStereo);
    learnedHrtf.setVisible(learnedVisible);learnedHrtfImport.setVisible(learnedVisible);learnedHrtfClear.setVisible(learnedVisible);learnedHrtfStatus.setVisible(learnedVisible);
    learnedHrtf.setButtonText(juce::String::fromUTF8(resolveHrtf?"실측 각도를 쓰려면 HRTF 모델 끄기":"가져온 HRTF 모델 사용"));
    learnedHrtf.setEnabled(isEnabled()&&!pending&&(resolveHrtf||configuration.learnedHrtfFile.isNotEmpty()));
    learnedHrtfImport.setEnabled(isEnabled()&&!pending&&!measuredHeadphones);
    learnedHrtfClear.setEnabled(isEnabled()&&configuration.learnedHrtfFile.isNotEmpty());
    if(learnedVisible)
    {row=field.removeFromTop(34);learnedHrtf.setBounds(row.removeFromLeft(std::min(300,row.getWidth()/2)));learnedHrtfClear.setBounds(row.removeFromRight(130));row.removeFromRight(8);learnedHrtfImport.setBounds(row.removeFromRight(std::min(210,row.getWidth())));learnedHrtfStatus.setBounds(field.removeFromTop(34));field.removeFromTop(8);}
    modelledField.setVisible(spatialMode&&(headphones||speakerXtc.getToggleState()));
    for(int r=0;r<gridRows;++r)
    {
        row=field.removeFromTop(36);
        for(int c=0;c<gridColumns;++c)
        {
            const int index=r*gridColumns+c;if(index>=fieldCount)continue;const size_t i=fieldIndices[(size_t)index];
            auto cell=row.removeFromLeft((fieldWidth-24)/gridColumns);parameterLabels[i].setBounds(cell.removeFromLeft(190));parameters[i].setBounds(cell.reduced(6,2));
        }
    }
    lateModel.setVisible(showLateModel);if(showLateModel)lateModel.setBounds(field.removeFromTop(38).reduced(0,2));
    lateDirection.setVisible(showDirectional);lateScattering.setVisible(showDirectional);lateMeanCompensation.setVisible(showDirectional);
    if(showDirectional)
    {
        lateDirection.setBounds(field.removeFromTop(38).reduced(0,2));
        const int selected=std::max(0,lateDirection.getSelectedId()-1);
        for(int b=0;b<3;++b){row=field.removeFromTop(36);directionalRtLabels[(size_t)b].setBounds(row.removeFromLeft(215));directionalRt[(size_t)selected*3+b].setBounds(row.reduced(6,2));}
        row=field.removeFromTop(36);lateScattering.setBounds(row.removeFromLeft(std::min(230,row.getWidth()/2)));lateMeanCompensation.setBounds(row);
    }
    for(auto& label:directionalRtLabels)label.setVisible(showDirectional);
    const int selectedLate=std::max(0,lateDirection.getSelectedId()-1);
    for(size_t i=0;i<directionalRt.size();++i)directionalRt[i].setVisible(showDirectional&&(int)(i/3)==selectedLate);
    roomProfile.setVisible(showRoom);if(showRoom)roomProfile.setBounds(field.removeFromTop(38).reduced(0,2));
    for(int r=0;r<roomRows;++r)
    {row=field.removeFromTop(36);for(int c=0;c<gridColumns;++c){const int index=r*gridColumns+c;if(index>=roomCount)continue;const size_t i=roomIndices[(size_t)index];auto cell=row.removeFromLeft((fieldWidth-24)/gridColumns);roomLabels[i].setBounds(cell.removeFromLeft(235));roomParameters[i].setBounds(cell.reduced(6,2));}}
    eventLabel.setBounds(field.removeFromTop(54));
    for(size_t i=0;i<parameters.size();++i){parameterLabels[i].setVisible(fieldVisible&&fieldParameterVisible(i));parameters[i].setVisible(fieldVisible&&fieldParameterVisible(i));}
    for(size_t i=0;i<roomParameters.size();++i){roomLabels[i].setVisible(showRoom&&roomParameterVisible(i));roomParameters[i].setVisible(showRoom&&roomParameterVisible(i));}
    eventLabel.setText(showRoom?juce::String::fromUTF8("1차 표면 반사 경로와 고정 축 스피커 지향성을 사용합니다. 직접음 명료도를 보호하고 초기 반사 누적을 제한하며 후기 잔향을 별도로 유지합니다. 준비 보고서를 확인하세요. 실제 청취 검증은 별도로 필요합니다."):juce::String::fromUTF8("측정 응답 재생은 유지됩니다. 직접음 중심 모드는 초기 반사나 잔향을 추가하지 않습니다."),juce::dontSendNotification);
    outputToolsTitle.setVisible(tools>0);outputToolsTitle.setBounds(16,32+topHeight+fieldHeight,inner,34);
    if(outputTools){outputTools->setVisible(tools>0);outputTools->setBounds(16,70+topHeight+fieldHeight,inner,tools);}
    if(workbenchMode)
    {
        for(int i=0;i<panel.getNumChildComponents();++i)
        {
            auto* child=panel.getChildComponent(i);
            if(child==sceneEditor.get()||child==inputMonitor.get()||child==scene.get()||child==&listeningControls)continue;
            bool core=child==&fieldLabel||child==&length||child==&mode||child==&directPolicy||child==&eventLabel
                ||child==&decoderReference||child==&decoderReferenceStatus||child==&modelledField||child==&modelledHint
                ||child==&trackingButton||child==&learnedHrtf||child==&learnedHrtfImport||child==&learnedHrtfClear||child==&learnedHrtfStatus
                ||child==&lateModel||child==&lateDirection||child==&lateScattering||child==&lateMeanCompensation||child==&roomProfile;
            for(size_t j=0;j<parameters.size();++j)core=core||child==&parameters[j]||child==&parameterLabels[j];
            for(size_t j=0;j<roomParameters.size();++j)core=core||child==&roomParameters[j]||child==&roomLabels[j];
            for(auto& item:directionalRt)core=core||child==&item;
            for(auto& item:directionalRtLabels)core=core||child==&item;
            if(child==outputTools.getComponent()||child==&outputToolsTitle)core=true;
            if(core)
            {
                int shift=workbenchHeight-topHeight;
                // Put the actual field controls first; reference policy and
                // provenance follow those controls within the same card.
                if(referenceVisible&&child!=&decoderReference&&child!=&decoderReferenceStatus
                    &&child!=outputTools.getComponent()&&child!=&outputToolsTitle)shift-=referenceHeight;
                child->setTopLeftPosition(child->getX(),child->getY()+shift);
            }
        }
        if(!panel.cards[1].isEmpty())panel.cards[1].translate(0,workbenchHeight-topHeight);

        if(referenceVisible)
        {
            const int referenceY=32+workbenchHeight+fieldHeight-referenceHeight;
            decoderReference.setBounds(28,referenceY,fieldWidth-24,32);
            decoderReferenceStatus.setBounds(28,referenceY+34,fieldWidth-24,36);
        }

        if(candidates.isVisible())
        {
            if(inner<620){candidates.setBounds(16,12,inner,34);loadButton.setBounds(16,52,inner,34);}
            else{candidates.setBounds(16,12,400,34);loadButton.setBounds(428,12,190,34);}
        }
        else if(loadButton.isVisible())loadButton.setBounds(16,12,std::min(220,inner),34);
        if(sourceActions)
        {
            const int y=!spatialMode||inner>=880?12:inner<620?92:52;
            const int x=spatialMode&&inner>=880?630:16;
            importButton.setBounds(x,y,std::min(232,inner-(x-16)),34);
        }
        const int monitorX=16+inner-monitorWidth,top=6+presetHeight;
        const int roomWidth=stackRoom?inner:inner-monitorWidth-14;
        const int inspectorY=stackRoom?top+sceneHeight+12:top;
        scene->setBounds(16,top,roomWidth,sceneHeight);
        if(sceneEditor)
        {
            scene->planEditor=editPlan?sceneEditor.get():nullptr;
            sceneEditor->setInspectorOnly(!editPlan,editPlan);
            sceneEditor->setVisible(true);
            sceneEditor->setBounds(stackRoom?16:monitorX,inspectorY,stackRoom?inner-monitorWidth-14:monitorWidth,inspectorHeight);
        }
        if(studioPlayback)
        {
            studioPlayback->setVisible(true);
            studioPlayback->setBounds(monitorX,stackRoom?inspectorY:top+inspectorHeight+12,monitorWidth,dspHeight);
            studioPlayback->resized();
        }
        viewSwitch.setBounds({});
        const int firstSection=top+mainHeight+16;
        const int listeningY=firstSection+listeningHeight>viewport.getHeight()?std::max(firstSection,viewport.getHeight()+8):firstSection;
        listeningControls.setVisible(true);listeningControls.setBounds(16,listeningY,inner,listeningControlsHeight);
        if(inputMonitor){inputMonitor->setVisible(true);inputMonitor->setBounds(16,std::max(viewport.getHeight()+8,listeningY+8+listeningHeight),inner,180);}
        const int coreBottom=32+workbenchHeight+fieldHeight;
        int detailY=layoutFieldImpulsePreview(coreBottom+(tools?tools+42:0)+16,inner);
        destination.setVisible(false);outputLabel.setVisible(false);
        sceneButton.setVisible(false);eqButton.setVisible(false);sourceButton.setVisible(false);timingButton.setVisible(false);trackingButton.setVisible(false);panel.repaint();

        // Source/file details contain only controls that are actually visible.
        // In managed direct playback there is no empty destination card.
        const int sourceWidth=prep&&columns?leftWidth:inner;
        int sourceY=detailY+12;
        const auto placeSource=[&](juce::Component& component,int height)
        {
            if(!component.isVisible())return;
            component.setBounds(34,sourceY,sourceWidth-36,height);sourceY+=height+6;
        };
        placeSource(*headphonePresets,headphonePresets->getPreferredHeight());
        placeSource(keepEq,28);
        placeSource(assetsTitle,24);
        for(auto pair:{std::pair<juce::Component*,juce::Component*>{&brirAssetLabel,&brirAssets},{&orirAssetLabel,&orirAssets}})
            if(pair.second->isVisible())
            {pair.first->setBounds(34,sourceY,60,38);pair.second->setBounds(96,sourceY,sourceWidth-100,38);sourceY+=44;}
        if(!sourceActions)placeSource(importButton,38);
        placeSource(exportInstalledButton,38);
        placeSource(pcmOrder,32);
        const int sourceHeight=sourceY>detailY+12?sourceY-detailY+6:0;
        panel.cards[0]=sourceHeight>0?juce::Rectangle<int>(16,detailY,sourceWidth,sourceHeight):juce::Rectangle<int>{};
        int end=detailY+sourceHeight;
        if(prep)
        {
            const bool paired=columns&&sourceHeight>0;
            const int actualWidth=paired?rightWidth:inner;
            const int actualHeight=preparationHeight?preparationHeight(actualWidth):prepBody;
            const int y=paired?detailY:end+(sourceHeight>0?16:0);
            preparationEditor->setBounds(paired?rightX:16,y,actualWidth,actualHeight);
            end=std::max(end,y+actualHeight);
        }
        if(responseImporter&&importHeight){responseImporter->setBounds(16,end+16,inner,importHeight);end+=importHeight+16;}
        panel.setSize(width,std::max(viewport.getHeight(),end+16));
        scene->resized();panel.repaint();
    }
    else
    {
        listeningControls.setVisible(true);destination.setVisible(true);outputLabel.setVisible(true);
        const int end=layoutFieldImpulsePreview(contentHeight,inner);panel.setSize(width,std::max(end+16,viewport.getHeight()));
    }

}
int SpatialRendererComponent::layoutFieldImpulsePreview(int y,int width)
{
    const bool phones=destination.getSelectedId()==1;
    if((!phones&&!speakerXtc.getToggleState())||processing.getSelectedId()!=2||listeningBypass)return y;
    if(!phones)fieldImpulseEndpoint=false;
    if(fieldImpulsePlot)fieldImpulsePlot->allowEndpoint(phones);
    fieldImpulseButton.setVisible(true);fieldImpulseButton.setEnabled(isEnabled());
    fieldImpulseButton.setButtonText(fieldImpulseOpen?juce::String::fromUTF8("FL 임펄스 닫기"):juce::String::fromUTF8("FL 임펄스 보기"));
    fieldImpulseButton.setBounds(16,y,std::min(240,width),36);y+=44;
    if(fieldImpulseOpen&&fieldImpulsePlot)
    {
        fieldImpulsePlot->setVisible(true);fieldImpulsePlot->setBounds(16,y,width,fieldImpulsePlot->getPreferredHeight());
        fieldImpulsePlot->setData(readFieldImpulsePreview?readFieldImpulsePreview(fieldImpulseEndpoint):nullptr);
        fieldImpulsePlot->setStatus(readFieldImpulsePreviewStatus?readFieldImpulsePreviewStatus(fieldImpulseEndpoint):juce::String());
        y+=fieldImpulsePlot->getHeight()+16;
    }
    return y;
}
void SpatialRendererComponent::layoutWorkspaceSurface()
{
    // The actual control owners are retained. Each route presents one task,
    // while hidden editors keep their pending drafts and lifetime context.
    juce::Array<juce::Component*> visible;
    const auto reveal=[&](juce::Component& c){visible.add(&c);c.setVisible(true);};
    const int width=std::max(280,viewport.getWidth()-viewport.getScrollBarThickness()),inner=width-32;
    int y=6;
    const auto place=[&](juce::Component& c,int height)
    {reveal(c);c.setBounds(16,y,inner,height);y+=height+8;};
    const bool headphones=destination.getSelectedId()==1;
    const bool virtualization=workspaceSurface==WorkspaceSurface::speakerVirtualization;
    processing.setVisible(virtualization);
    workspaceHeading.setText(virtualization?juce::String::fromUTF8("스피커 가상화 · BRIR와 공간 만들기"):
        workspaceSurface==WorkspaceSurface::headphoneVirtualXtc?juce::String::fromUTF8("헤드폰 가상 XTC"):
        workspaceSurface==WorkspaceSurface::speakerPhysicalXtc?juce::String::fromUTF8("실제 스피커 XTC"):juce::String::fromUTF8("헤드폰 BRIR 전처리"),juce::dontSendNotification);
    workspaceHeading.setVisible(false);
    juce::String context;
    if(workspaceSurface==WorkspaceSurface::headphoneBrirPreparation)
        context=juce::String::fromUTF8("1. BRIR 원본·준비 설정 확인 → 2. 선택적 소스 MIMO → 3. 공간 구성. 처리 없이 원본을 쓰는 선택도 준비에 포함됩니다. 준비는 재생을 바꾸지 않으며 비교 분석은 선택 사항입니다.");
    else if(workspaceSurface==WorkspaceSurface::headphoneVirtualXtc)
        context=headphones?juce::String::fromUTF8("가상 스피커 BRIR를 이용하는 헤드폰 XTC 설계입니다. 편집·필터 준비·실제 적용 상태는 서로 다릅니다. 가상 XTC와 다운믹스는 청취 설정에서 각각 선택합니다."):
            juce::String::fromUTF8("헤드폰 가상 XTC는 헤드폰 청취 환경에서 편집합니다. 실제 스피커 설계와 독립적으로 유지됩니다.");
    else if(workspaceSurface==WorkspaceSurface::speakerPhysicalXtc)
        context=!headphones?juce::String::fromUTF8("실제 스피커의 측정 응답과 XTC 생성기를 편집합니다. 설계 편집과 적용된 필터는 별도이며, 잠금·준비·적용 상태는 아래 실제 설계기에서 확인하세요."):
            juce::String::fromUTF8("실제 스피커 XTC는 스피커 청취 환경에서 편집합니다. 헤드폰 가상 XTC와 독립적입니다.");
    else context=invalidHeadphoneBed?juce::String::fromUTF8("저장된 헤드폰 + BED 직접 출력은 유효하지 않습니다. 공간 처리 방식을 직접 선택하세요. 페이지 이동으로 저장 설정이나 재생 필터를 변경하지 않습니다."):
        juce::String::fromUTF8("측정 BRIR를 가져와 재생하거나 방향 보간·HRTF 합성·새 방의 반사와 잔향을 만듭니다. XTC 설계와 헤드폰 BRIR 전처리는 별도 페이지에서 편집합니다.");
    if(!isEnabled())context+=juce::String::fromUTF8(" 현재 작업이 편집을 잠갔습니다.");
    // Full installed/draft diagnostics remain available in the shell disclosure.
    workspaceContext.setText(context,juce::dontSendNotification);workspaceContext.setTooltip(context);
    workspaceHeading.setTooltip(context);
    if((workspaceSurface==WorkspaceSurface::headphoneVirtualXtc&&!headphones)
        ||(workspaceSurface==WorkspaceSurface::speakerPhysicalXtc&&headphones)||!isEnabled())
    {
        const int contextHeight=std::max(36,24*(int)std::ceil((double)context.length()/std::max(24,inner/14)));
        place(workspaceContext,contextHeight);
    }
    if(workspaceSurface==WorkspaceSurface::headphoneBrirPreparation)
    {
        const bool columns=inner>=1200;
        const bool hasSources=!configuration.virtualBrirs.empty();
        const int listWidth=columns?240:inner;
        if(hasSources){reveal(responseListHeading);reveal(responseList);}
        responseListHeading.setBounds(16,y,listWidth,28);
        responseList.setBounds(16,y+32,listWidth,columns?344:156);
        const int detailX=columns&&hasSources?16+listWidth+16:16;
        const int detailWidth=columns&&hasSources?inner-listWidth-16:inner;
        int detailY=y;
        if(responseImporter)
        {
            const int height=responseImporter->getPreferredContentHeight(detailWidth);
            reveal(*responseImporter);responseImporter->setBounds(detailX,detailY,detailWidth,height);detailY+=height+8;
        }
        if(!columns&&hasSources){responseListHeading.setBounds(16,detailY,listWidth,28);responseList.setBounds(16,detailY+32,listWidth,156);detailY+=196;}
        if(hasSources)
        {
            const int infoHeight=std::max(70,16+(int)std::ceil(ui::calculateTextHeight(responseInformation.getText(),
                (float)std::max(1,detailWidth-24),responseInformation.getFont())));
            reveal(responseInformation);responseInformation.setBounds(detailX,detailY,detailWidth,infoHeight);detailY+=infoHeight+8;
        }
        if(preparationEditor&&!configuration.virtualBrirs.empty())
        {
            const bool saved=configuration.learnedHrtfEnabled&&configuration.continuousBrir;
            preparationEditor->setEnabled(!saved&&!originalBrirButton.getToggleState());
            const int height=preparationHeight?preparationHeight(detailWidth):620;
            reveal(*preparationEditor);preparationEditor->setBounds(detailX,detailY,detailWidth,height);detailY+=height+8;
        }
        y=std::max(columns&&hasSources?y+384:y,detailY);
        place(responseResultHeading,28);
        brirPreparationSummary.setText(brirResponseStateText(),juce::dontSendNotification);
        brirPreparationSummary.setTooltip(juce::String::fromUTF8("Armed는 현재 원본·처리 설정에 맞는 응답이 공간 구성에 사용할 수 있는 상태입니다. 실제 재생 적용이나 프로젝트 파일 저장을 뜻하지 않습니다.")+"\n"+brirPreparationSummary.getText());
        const int resultHeight=std::max(52,(int)std::ceil(ui::calculateTextHeight(brirPreparationSummary.getText(),(float)std::max(1,inner-8),brirPreparationSummary.getFont()))+12);
        place(brirPreparationSummary,resultHeight);
        const bool preparing=readBrirSourcePreparing&&readBrirSourcePreparing();
        const bool usesResponse=headphones||requiresMeasuredBrirPreparation(configuration);
        const bool canPrepare=usesResponse&&!configuration.virtualBrirs.empty()&&!preparing;
        prepareBrirButton.setEnabled(canPrepare);originalBrirButton.setEnabled(canPrepare);
        prepareBrirButton.setButtonText(juce::String::fromUTF8("적용"));
        originalBrirButton.setButtonText(juce::String::fromUTF8("처리 없이 원본 사용"));
        place(originalBrirButton,36);place(prepareBrirButton,36);
        if(readBrirSourceArmed&&readBrirSourceArmed())
        {
            compareResponses.setButtonText(comparisonOpen?juce::String::fromUTF8("그래프 닫기"):juce::String::fromUTF8("응답·지연 그래프 보기"));
            place(compareResponses,36);
            if(comparisonOpen&&comparison)
            {
                place(*comparison,comparison->getPreferredContentHeight(inner));
                place(closeComparison,36);
            }
        }
    }
    else if(workspaceSurface==WorkspaceSurface::headphoneVirtualXtc)
    {
        if(headphones)
        {
            // Listening mode and downmix are owned by the space configuration page.
            if(virtualXtcEditor)place(*virtualXtcEditor,820);
        }
    }
    else if(!headphones&&outputTools)
    {
        // Display the independent design even when XTC is currently off; do
        // not turn processing on merely because its editor was requested.
        place(*outputTools,outputHeight?outputHeight(inner):620);
    }
    for(auto* child:panel.getChildren())if(!visible.contains(child))child->setVisible(false);
    panel.cards={juce::Rectangle<int>{},juce::Rectangle<int>{}};
    panel.setSize(width,std::max(viewport.getHeight(),y+8));panel.repaint();
}
void SpatialRendererComponent::scheduleApply()
{
    if(!isEnabled()||candidates.getSelectedId()!=1)return;
    controlEditsPending=true;
    applyDue=juce::Time::getMillisecondCounterHiRes()+650.;startTimer(40);
}
bool SpatialRendererComponent::hasPendingControlEdits() const noexcept
{return controlEditsPending||(inlineEditors&&inlineEditors->hasPendingLiveEdits());}
bool SpatialRendererComponent::flushPendingControlEdits(juce::String& error)
{
    if(inlineEditors&&inlineEditors->hasPendingLiveEdits())
    {
        if(!isEnabled()||inlineEditorContext!=featureEditorContext())
        {error="Playback source changed or editing is locked. Pending feature changes are retained.";return false;}
        const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
        if(!inlineEditors->flushPendingLiveEdits(error))return false;
        if(!safe){error="Playback closed while saving feature changes.";return false;}
    }
    if(!controlEditsPending)return true;
    if(!pending)requestApply(error);
    if(!controlEditsPending)return true;
    error=pending?"Wait for the Renderer changes to finish preparing.":status.getText();
    return false;
}
std::unique_ptr<juce::Component> SpatialRendererComponent::createVirtualXtcEditor()
{
    struct Editor final:juce::Component
    {
        xtc::GeneratorSettingsComponent generator;juce::TextButton apply{juce::String::fromUTF8("이 XTC 설계 적용")};juce::Label note;
        juce::ComboBox preparation;juce::Slider window;HeadphoneRoomSettings recipe;
        std::function<void(HeadphoneRoomSettings)> accept;
        Editor(const HeadphoneRoomSettings& settings):recipe(settings)
        {
            for(auto* item:std::initializer_list<juce::Component*>{&generator,&apply,&note,&preparation,&window})addAndMakeVisible(item);
            generator.setInputContext(false,false,0,false);generator.setSettings(settings.generator);
            preparation.addItem(juce::String::fromUTF8("XTC 설계 응답: 전체 BRIR"),1);preparation.addItem(juce::String::fromUTF8("XTC 설계 응답: 양 귀 연동 짧은 창"),2);preparation.addItem(juce::String::fromUTF8("XTC 설계 응답: 주파수별 감쇠"),3);
            preparation.setSelectedId(settings.designPreparation+1,juce::dontSendNotification);preparation.setComponentID("renderer.virtualXtcPreparation");
            window.setRange(.5,20,.1);window.setValue(settings.designWindowMs);window.setTextValueSuffix(juce::String::fromUTF8(" ms · 직접음 이후"));window.setSliderStyle(juce::Slider::LinearHorizontal);window.setTextBoxStyle(juce::Slider::TextBoxRight,false,150,24);
            const auto updatePreparation=[this]
            {
                apply.setEnabled(generation::publicStereoSupported(generator.getSettings()));
                const bool research=generation::isResearchXtc(generator.getSettings().kind);
                preparation.setEnabled(!research);
                window.setEnabled(!research&&preparation.getSelectedId()==2);
                const auto hint=research?juce::String::fromUTF8("연구 XTC는 전체 BRIR에서 자체 시간 창을 계산합니다. 이 응답 추출 설정은 유지되며 다른 생성기에서 사용합니다."):juce::String();
                preparation.setTooltip(hint);window.setTooltip(hint);
            };
            preparation.onChange=updatePreparation;generator.onChange=updatePreparation;updatePreparation();
            note.setMinimumHorizontalScale(1.f);note.setJustificationType(juce::Justification::topLeft);
            note.setText(juce::String::fromUTF8("헤드폰 BRIR의 가상 FL/FR로 XTC를 설계합니다. 설계용 응답 추출은 청취 BRIR와 독립적이며, 실제 스피커 XTC는 별도의 측정 응답과 설계를 사용합니다. 편집 후 적용을 누르면 새 필터를 준비하며 기존 적용 필터는 유지합니다."),juce::dontSendNotification);
            apply.onClick=[this]{if(!generation::publicStereoSupported(generator.getSettings()))return;recipe.generator=generator.getSettings();recipe.designPreparation=preparation.getSelectedId()-1;recipe.designWindowMs=window.getValue();if(accept)accept(recipe);if(auto* host=findParentComponentOfClass<SpatialRendererComponent>()){host->dismissFeatureEditor(*this);return;}if(auto* w=findParentComponentOfClass<ui::StudioModal>())w->finish();};setSize(800,780);
        }
        void resized()override{auto a=getLocalBounds().reduced(14);note.setBounds(a.removeFromTop(90));preparation.setBounds(a.removeFromTop(32));window.setBounds(a.removeFromTop(32));apply.setBounds(a.removeFromBottom(36));generator.setBounds(a);}
    };
    auto editor=std::make_unique<Editor>(configuration.headphoneRoom);
    const juce::Component::SafePointer<SpatialRendererComponent> safe(this);
    const auto generation=virtualXtcContextGeneration;
    editor->accept=[safe,generation](auto settings){if(!safe||!safe->isEnabled())return;
        if(generation!=safe->virtualXtcContextGeneration){safe->setStatus(juce::String::fromUTF8("프로젝트 또는 편집 문맥이 바뀌었습니다. XTC 페이지를 다시 열어 현재 설계를 확인하세요."));return;}safe->configuration.headphoneRoom.generator=settings.generator;safe->configuration.headphoneRoom.designPreparation=settings.designPreparation;safe->configuration.headphoneRoom.designWindowMs=settings.designWindowMs;safe->configuration.headphoneRoom.useSpeakerGenerator=true;safe->configuration.headphoneRoom.physicalReferencePlayback=true;if(safe->onDraftEdited)safe->onDraftEdited();safe->scheduleApply();};
    return editor;
}
void SpatialRendererComponent::openVirtualXtc()
{showEditor(createVirtualXtcEditor(),juce::String::fromUTF8("헤드폰 가상 XTC 설계"));}
void SpatialRendererComponent::paint(juce::Graphics& g){g.fillAll(ui::bodyColour());}
void SpatialRendererComponent::ContentPanel::paint(juce::Graphics& g)
{g.fillAll(ui::bodyColour());for(const auto& card:cards)ui::paintCard(g,card);}
void SpatialRendererComponent::mouseWheelMove(const juce::MouseEvent& event,const juce::MouseWheelDetails& wheel)
{
    // Calling Viewport::mouseWheelMove would bubble back here when the entire
    // page fits, recursively forwarding the same event at fullscreen sizes.
    viewport.useMouseWheelMoveIfNeeded(event.getEventRelativeTo(&viewport),wheel);
}
}
