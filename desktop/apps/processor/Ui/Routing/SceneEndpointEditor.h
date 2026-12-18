#pragma once
#include "Routing/RoutingModel.h"
#include "Spatialization/SpatialConfiguration.h"
#include "UiTheme.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <vector>
namespace xtc
{
/** One physical-layout draft; camera movement never edits endpoints. */
class SceneEndpointEditor final : public juce::Component
{
public:
    using Outputs=std::vector<OutputChannelConfig>;
    using Commit=std::function<bool(const Outputs&,juce::String&)>;
    static bool isSpatial(const OutputChannelConfig& o)
    {return o.role==OutputRole::speaker||o.role==OutputRole::lfe||o.role==OutputRole::tr;}
    static OutputChannelConfig::SceneEndpoint effectiveEndpoint(const OutputChannelConfig& o)
    {
        auto e=o.endpoint;
        if(!e.positioned){static const auto c=spatial::channelCatalogue();const int at=spatial::findChannel(c,o.speakerPosition.toStdString());
            e.azimuth=0;e.elevation=0;e.distance=1;if(at>=0){const auto& d=c.channels[(size_t)at];e.azimuth=d.azimuthDegrees;e.elevation=d.elevationDegrees;e.distance=d.distanceMetres;}}
        return e;
    }
    SceneEndpointEditor(Outputs initial,int selectedOutput,Commit changed):draft(std::move(initial)),apply(std::move(changed)),canvas(*this)
    {
        setComponentID("speakerLayout3dEditor");
        addAndMakeVisible(canvas);addAndMakeVisible(roles);addAndMakeVisible(mode);
        roles.setComponentID("speakerLayout3dRole");mode.setComponentID("speakerLayout3dMode");
        mode.addItem(juce::String::fromUTF8("시점 회전"),1);mode.addItem(juce::String::fromUTF8("출력 평면 이동"),2);mode.addItem(juce::String::fromUTF8("출력 높이 이동"),3);mode.setSelectedId(1,juce::dontSendNotification);
        for(size_t i=0;i<draft.size();++i)if(isSpatial(draft[i]))roles.addItem(roleName((int)i),(int)i+1);
        roles.onChange=[this]{selected=roles.getSelectedId()-1;loadInspector();canvas.refreshProjection();};
        const std::array<const char*,10> names{"방위각 (+ 왼쪽)","고도각","거리 (m · 표기용)","고역통과 (Hz)","저역통과 (Hz)","직접음 계수","초기반사 계수","후기잔향 계수","LFE 성분 계수","저역 분담 가중치"};
        const double lo[]{-180,-90,.05,5,20,0,0,0,0,0},hi[]{180,90,1000,10000,24000,4,4,4,4,4};
        for(int i=0;i<10;++i){labels[(size_t)i].setText(juce::String::fromUTF8(names[(size_t)i]),juce::dontSendNotification);addAndMakeVisible(labels[(size_t)i]);auto& v=values[(size_t)i];v.setRange(lo[i],hi[i],.01);v.setTextBoxStyle(juce::Slider::TextBoxRight,false,88,26);v.setComponentID("speakerLayout3dValue"+juce::String(i));v.onValueChange=[this,i]{editValue(i);};addAndMakeVisible(v);}
        for(auto* c:{&positioned,&redirect,&support})addAndMakeVisible(c);
        positioned.onClick=[this]{if(validSelection()){auto& o=draft[(size_t)selected];const bool use=positioned.getToggleState();if(use&&!o.endpoint.positioned)o.endpoint=effectiveEndpoint(o);o.endpoint.positioned=use;loadInspector();markEdited();}};
        redirect.onClick=[this]{if(validSelection()){draft[(size_t)selected].endpoint.redirectBass=redirect.getToggleState();markEdited();}};
        support.onClick=[this]{if(validSelection()){draft[(size_t)selected].endpoint.bassSupport=support.getToggleState();markEdited();}};
        addAndMakeVisible(save);addAndMakeVisible(status);addAndMakeVisible(resetView);addAndMakeVisible(hint);
        save.setComponentID("speakerLayout3dApply");status.setComponentID("speakerLayout3dStatus");ui::stylePrimaryButton(save);ui::styleSecondaryButton(resetView);
        resetView.onClick=[this]{canvas.yaw=-.35;canvas.pitch=.8;canvas.refreshProjection();};
        hint.setText(juce::String::fromUTF8("청취점 기준 전체 배치 · 모드를 고른 뒤 점을 끌어 이동하세요. 수치와 끌기는 같은 초안입니다. 회전은 좌표를 바꾸지 않습니다. 공간 성분·필터 범위는 스피커 재생 설정에 적용됩니다."),juce::dontSendNotification);hint.setMinimumHorizontalScale(1.0f);
        save.onClick=[this]{juce::String error;for(const auto& o:draft)if(isSpatial(o)&&!validSceneEndpoint(o.endpoint)){error=juce::String::fromUTF8("모든 출력 수치와 고역통과 < 저역통과 조건을 확인하세요.");break;}if(error.isEmpty()&&apply(draft,error))error=juce::String::fromUTF8("전체 배치 적용됨. 재생을 준비합니다.");status.setText(error,juce::dontSendNotification);};
        if(juce::isPositiveAndBelow(selectedOutput,(int)draft.size())&&isSpatial(draft[(size_t)selectedOutput]))selected=selectedOutput;else for(size_t i=0;i<draft.size();++i)if(isSpatial(draft[i])){selected=(int)i;break;}
        roles.setSelectedId(selected+1,juce::dontSendNotification);loadInspector();setSize(800,730);ui::applyThemeRecursively(*this);
    }
    const Outputs& draftOutputs() const noexcept{return draft;}
    void paint(juce::Graphics& g) override{g.fillAll(ui::cardColour());}
    void resized() override
    {
        auto a=getLocalBounds().reduced(16);hint.setBounds(a.removeFromTop(58));a.removeFromTop(8);
        auto bar=a.removeFromTop(34);roles.setBounds(bar.removeFromLeft(juce::jmin(250,bar.getWidth()/3)));bar.removeFromLeft(12);mode.setBounds(bar.removeFromLeft(juce::jmin(230,bar.getWidth()/2)));resetView.setBounds(bar.removeFromRight(130));a.removeFromTop(12);
        auto footer=a.removeFromBottom(68);save.setBounds(footer.removeFromTop(32).removeFromRight(180));status.setBounds(footer);
        auto inspector=a.removeFromRight(juce::jmin(390,a.getWidth()/2));canvas.setBounds(a.withTrimmedRight(14));positioned.setBounds(inspector.removeFromTop(30));
        for(int i=0;i<10;++i){auto r=inspector.removeFromTop(32);labels[(size_t)i].setBounds(r.removeFromLeft(juce::jmin(154,r.getWidth()/2)));values[(size_t)i].setBounds(r);}redirect.setBounds(inspector.removeFromTop(38));support.setBounds(inspector.removeFromTop(38));
    }
private:
    friend struct RcStartupRoleTestAccess;
    bool validSelection() const{return juce::isPositiveAndBelow(selected,(int)draft.size());}
    juce::String roleName(int i) const{const auto& o=draft[(size_t)i];return (o.speakerPosition.isNotEmpty()?o.speakerPosition:juce::String("TR"))+juce::String::fromUTF8(" · 출력 ")+juce::String(i+1);}
    void markEdited(){status.setText(juce::String::fromUTF8("배치 초안 · 전체 배치 적용 전까지 재생 좌표는 유지됩니다."),juce::dontSendNotification);canvas.refreshProjection();}
    void loadInspector()
    {
        const juce::ScopedValueSetter<bool> guard(loading,true);const bool valid=validSelection();for(auto& v:values)v.setEnabled(valid);positioned.setEnabled(valid);redirect.setEnabled(valid);support.setEnabled(valid);save.setEnabled(valid);if(!valid)return;
        const auto e=effectiveEndpoint(draft[(size_t)selected]);const double v[]{e.azimuth,e.elevation,e.distance,e.lowHz,e.highHz,e.direct,e.early,e.late,e.lfe,e.bassWeight};for(int i=0;i<10;++i)values[(size_t)i].setValue(v[i],juce::dontSendNotification);
        positioned.setToggleState(e.positioned,juce::dontSendNotification);redirect.setToggleState(e.redirectBass,juce::dontSendNotification);support.setToggleState(e.bassSupport,juce::dontSendNotification);positioned.setButtonText(e.positioned?juce::String::fromUTF8("편집·측정 좌표 사용"):juce::String::fromUTF8("표준 좌표 사용 (수치 편집 시 전환)"));
    }
    void editValue(int i)
    {
        if(loading||!validSelection())return;auto& e=draft[(size_t)selected].endpoint;
        if(i<3&&!e.positioned){const auto v=effectiveEndpoint(draft[(size_t)selected]);e.azimuth=v.azimuth;e.elevation=v.elevation;e.distance=v.distance;e.positioned=true;}
        double* fields[]{&e.azimuth,&e.elevation,&e.distance,&e.lowHz,&e.highHz,&e.direct,&e.early,&e.late,&e.lfe,&e.bassWeight};*fields[i]=values[(size_t)i].getValue();loadInspector();markEdited();
    }
    struct Canvas final : juce::Component
    {
        explicit Canvas(SceneEndpointEditor& e):owner(e)
        {
            setComponentID("speakerLayout3dCanvas");setMouseCursor(juce::MouseCursor::DraggingHandCursor);
            nodes.reserve(e.draft.size());tags.reserve(e.draft.size()+3);grid.reserve(40);
        }
        struct XYZ{double x,y,z;};
        struct Node{int output;XYZ position;juce::Point<float> point,floor;};
        struct Tag{int output;juce::String text;juce::Point<float> anchor;juce::Rectangle<float> bounds;};
        static XYZ world(const OutputChannelConfig::SceneEndpoint& e){const double r=juce::MathConstants<double>::pi/180,a=e.azimuth*r,b=e.elevation*r;return {-std::sin(a)*std::cos(b)*e.distance,std::cos(a)*std::cos(b)*e.distance,std::sin(b)*e.distance};}
        juce::Point<float> rotated(XYZ p) const
        {const double x=p.x*std::cos(yaw)-p.y*std::sin(yaw),d=p.x*std::sin(yaw)+p.y*std::cos(yaw);return {(float)x,(float)(-p.z*std::cos(pitch)-d*std::sin(pitch))};}
        float scale() const{return dragging?dragScale:fitScale;}
        juce::Point<float> project(XYZ p,float s) const{return origin+rotated(p)*s;}
        void resized() override{refreshProjection();}
        static double niceStep(double extent)
        {const auto ideal=std::max(.01,extent/3),power=std::pow(10.,std::floor(std::log10(ideal))),n=ideal/power;return power*(n<=1?1:n<=2?2:n<=5?5:10);}
        void refreshProjection()
        {
            nodes.clear();tags.clear();grid.clear();
            if(getWidth()<60||getHeight()<120){repaint();return;}
            if(!dragging)
            {
                double radius=1.5,z=1;
                for(const auto& o:owner.draft)if(isSpatial(o)){const auto p=world(effectiveEndpoint(o));radius=std::max(radius,std::hypot(p.x,p.y)*1.12);z=std::max(z,p.z+.25);}
                gridStep=niceStep(radius);roomHalf=std::ceil(radius/gridStep)*gridStep;heightGuide=std::ceil(z/gridStep)*gridStep;
                float left=0,right=0,top=0,bottom=0;
                const auto include=[&](XYZ p){const auto q=rotated(p);left=std::min(left,q.x);right=std::max(right,q.x);top=std::min(top,q.y);bottom=std::max(bottom,q.y);};
                // Fit the geometry we actually draw: floor, listener height
                // axis and endpoints. A ceiling at every room corner is not
                // drawn and would shrink the visible floor on wide canvases.
                for(double x:{-roomHalf,roomHalf})for(double y:{-roomHalf,roomHalf})include({x,y,0});
                include({0,0,heightGuide});
                for(const auto& o:owner.draft)if(isSpatial(o))include(world(effectiveEndpoint(o)));
                const auto frame=getLocalBounds().toFloat().reduced(22,52);
                fitScale=std::min(frame.getWidth()/std::max(.01f,right-left),frame.getHeight()/std::max(.01f,bottom-top));
                origin=frame.getCentre()-juce::Point<float>{(left+right)*.5f,(top+bottom)*.5f}*fitScale;
            }
            const auto s=scale();
            const int steps=(int)std::lround(roomHalf/gridStep);
            for(int i=-steps;i<=steps;++i)
            {const double k=i*gridStep;grid.emplace_back(project({k,-roomHalf,0},s),project({k,roomHalf,0},s));grid.emplace_back(project({-roomHalf,k,0},s),project({roomHalf,k,0},s));}
            listener=project({0,0,0},s);front=project({0,roomHalf*.72,0},s);height=project({0,0,heightGuide},s);
            for(size_t i=0;i<owner.draft.size();++i)if(isSpatial(owner.draft[i]))
            {const auto p=world(effectiveEndpoint(owner.draft[i]));nodes.push_back({(int)i,p,project(p,s),project({p.x,p.y,0},s)});}
            // Placement is bounded by the prepared output count and is cached.
            // Repainting does no trigonometry, text layout or label search.
            for(const auto& n:nodes)if(n.output==owner.selected)addTag(n.output,shortRole(n.output),n.point,96);
            addTag(-1,juce::String::fromUTF8("청취점"),listener,64);
            addTag(-2,juce::String::fromUTF8("앞"),front,38);
            addTag(-3,juce::String::fromUTF8("높이"),height,50);
            for(const auto& n:nodes)if(n.output!=owner.selected)addTag(n.output,shortRole(n.output),n.point,96);
            caption=juce::String::fromUTF8("배치 격자 ")+juce::String(gridStep,gridStep<1?2:0)+" m";
            if(owner.validSelection())
            {const auto p=world(effectiveEndpoint(owner.draft[(size_t)owner.selected]));caption+=juce::String::fromUTF8(" · 선택 높이 ")+juce::String(p.z,2)+" m";}
            repaint();
        }
        juce::String shortRole(int output) const
        {const auto& o=owner.draft[(size_t)output];return juce::String(output+1)+juce::String::fromUTF8(" · ")+(o.speakerPosition.isNotEmpty()?o.speakerPosition:juce::String("TR"));}
        bool tagFits(juce::Rectangle<float> area) const
        {
            if(!getLocalBounds().toFloat().reduced(6,30).contains(area))return false;
            for(const auto& tag:tags)if(tag.bounds.expanded(3).intersects(area))return false;
            for(const auto& node:nodes)if(juce::Rectangle<float>(node.point.x-12,node.point.y-12,24,24).intersects(area))return false;
            for(const auto p:{listener,front,height})if(juce::Rectangle<float>(p.x-7,p.y-7,14,14).intersects(area))return false;
            return true;
        }
        void addTag(int output,juce::String text,juce::Point<float> anchor,float width)
        {
            constexpr float h=24;
            const std::array<juce::Point<float>,12> offsets{{{14,-h-8},{14,8},{-width-14,-h-8},{-width-14,8},
                {-width*.5f,-h-18},{-width*.5f,18},{22,-h*.5f},{-width-22,-h*.5f},
                {14,-h-38},{14,38},{-width-14,-h-38},{-width-14,38}}};
            for(const auto delta:offsets){const juce::Rectangle<float> bounds(anchor.x+delta.x,anchor.y+delta.y,width,h);if(tagFits(bounds)){tags.push_back({output,std::move(text),anchor,bounds});return;}}
            // Dense/colocated layouts use clear indexed tags in free slots and
            // leaders to exact points, never invented offsets in world space.
            for(float y=32;y+h<=getHeight()-30;y+=h+6)for(float x=8;x+width<=getWidth()-6;x+=width+8)
            {const juce::Rectangle<float> bounds(x,y,width,h);if(tagFits(bounds)){tags.push_back({output,std::move(text),anchor,bounds});return;}}
            // More roles than available pixels still retain their exact marker
            // and dropdown target; a selected role is always placed first.
        }
        int pickOutput(juce::Point<float> point) const
        {
            for(const auto& tag:tags)if(tag.output>=0&&tag.bounds.contains(point))return tag.output;
            int picked=-1;float nearest=22;
            for(const auto& node:nodes)
            {
                const auto d=node.point.getDistanceFrom(point);
                if(d<nearest-.5f||(d<=nearest+.5f&&node.output==owner.selected))
                {nearest=d;picked=node.output;}
            }
            return picked;
        }
        void paint(juce::Graphics& g) override
        {
            g.fillAll(ui::bodyColour());g.setColour(ui::textColour().withAlpha(.16f));for(const auto& line:grid)g.drawLine(line);
            g.setColour(ui::textColour().withAlpha(.45f));g.drawArrow(juce::Line<float>(listener,front),1.2f,6,7);
            g.drawLine(juce::Line<float>(listener,height),1.5f);g.fillEllipse(listener.x-5,listener.y-5,10,10);
            for(const auto& n:nodes)
            {g.setColour(ui::textColour().withAlpha(.35f));g.drawLine(juce::Line<float>(n.floor,n.point),1.5f);g.drawEllipse(n.floor.x-3,n.floor.y-3,6,6,1);}
            for(bool selected:{false,true})for(const auto& n:nodes)if((n.output==owner.selected)==selected)
            {g.setColour(selected?juce::Colour(0xff008b9e):juce::Colour(0xff628b9c));g.fillEllipse(n.point.x-8,n.point.y-8,16,16);if(selected)g.drawEllipse(n.point.x-12,n.point.y-12,24,24,2);}
            g.setFont(juce::FontOptions(14.f));
            for(const auto& tag:tags)
            {
                const bool selected=tag.output>=0&&tag.output==owner.selected;
                const juce::Point<float> end{juce::jlimit(tag.bounds.getX(),tag.bounds.getRight(),tag.anchor.x),juce::jlimit(tag.bounds.getY(),tag.bounds.getBottom(),tag.anchor.y)};
                g.setColour(selected?juce::Colour(0xff008b9e):ui::textColour().withAlpha(.4f));g.drawLine(juce::Line<float>(tag.anchor,end),1);
            }
            for(const auto& tag:tags)
            {
                const bool selected=tag.output>=0&&tag.output==owner.selected;
                g.setColour(selected?juce::Colour(0xffd7eef0):ui::cardColour());g.fillRoundedRectangle(tag.bounds,4);
                g.setColour(selected?juce::Colour(0xff008b9e):ui::borderColour());g.drawRoundedRectangle(tag.bounds,4,1);
                g.setColour(ui::textColour());xtc::ui::drawText(g,tag.text,tag.bounds.reduced(4,0).toNearestInt(),juce::Justification::centred,false);
            }
            g.setColour(ui::textColour().withAlpha(.8f));xtc::ui::drawText(g,caption,getLocalBounds().removeFromBottom(28).reduced(8,0),juce::Justification::centredLeft,false);
        }
        void mouseDown(const juce::MouseEvent& event) override
        {
            start=event.position;startYaw=yaw;startPitch=pitch;dragScale=scale();hit=pickOutput(start);dragging=true;
            if(hit>=0){owner.selected=hit;owner.roles.setSelectedId(hit+1,juce::dontSendNotification);owner.loadInspector();initial=world(effectiveEndpoint(owner.draft[(size_t)hit]));refreshProjection();}
        }
        void mouseDrag(const juce::MouseEvent& event) override
        {
            dragBy(event.position-start);
        }
        void mouseUp(const juce::MouseEvent&) override{dragging=false;refreshProjection();}
        void dragBy(juce::Point<float> delta)
        {
            if(owner.mode.getSelectedId()==1){yaw=startYaw+delta.x*.008;pitch=juce::jlimit(.25,1.35,startPitch+delta.y*.008);refreshProjection();return;}if(hit<0)return;auto p=initial;
            if(owner.mode.getSelectedId()==3)p.z-=delta.y/(dragScale*std::cos(pitch));else{const double u=delta.x/dragScale,d=-delta.y/(dragScale*std::sin(pitch));p.x+=u*std::cos(yaw)+d*std::sin(yaw);p.y+=-u*std::sin(yaw)+d*std::cos(yaw);}
            auto& e=owner.draft[(size_t)hit].endpoint;const double distance=std::sqrt(p.x*p.x+p.y*p.y+p.z*p.z);e.positioned=true;e.distance=juce::jlimit(.05,1000.,distance);e.azimuth=std::atan2(-p.x,p.y)*180/juce::MathConstants<double>::pi;e.elevation=std::atan2(p.z,std::hypot(p.x,p.y))*180/juce::MathConstants<double>::pi;owner.loadInspector();owner.markEdited();
        }
        SceneEndpointEditor& owner;double yaw=-.35,pitch=.8,startYaw=-.35,startPitch=.8,gridStep=.5,roomHalf=1.5,heightGuide=1;
        int hit=-1;float dragScale=1,fitScale=1;bool dragging=false;juce::Point<float> start,origin,listener,front,height;XYZ initial{};
        std::vector<Node> nodes;std::vector<Tag> tags;std::vector<juce::Line<float>> grid;juce::String caption;
    };
    Outputs draft;Commit apply;int selected=-1;bool loading=false;Canvas canvas;
    juce::ComboBox roles,mode;std::array<juce::Label,10> labels;std::array<juce::Slider,10> values;juce::Label status,hint;
    juce::ToggleButton positioned,redirect{juce::String::fromUTF8("저역 분리 시 이 출력의 저역을 재분배")},support{juce::String::fromUTF8("재분배 저역도 수신 (자체 저역 제외)")};juce::TextButton save{juce::String::fromUTF8("전체 배치 적용")},resetView{juce::String::fromUTF8("시점 초기화")};
};
}
