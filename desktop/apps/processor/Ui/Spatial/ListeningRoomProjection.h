#pragma once
#include "Audio/Spatial/LiveSources.h"
#include "JuceIncludes.h"
#include "UiTheme.h"
#include <cmath>
#include <array>

namespace xtc::spatial
{
// Listener coordinates: x points right, y up and z forward. Orthographic
// projection keeps a change of viewpoint independent of the audio scene.
class ListeningRoomProjection
{
public:
    struct Position { double x, y, z; };
    struct Trail
    {
        std::array<Position,10> history{};
        unsigned count=0;
        float opacity=0,level=0;
        bool object=false;

        void advance(const LiveSources::Source& source) noexcept
        {
            if(source.rms>0.0001f)
            {
                if(object!=source.object)count=0;
                object=source.object;
                count=std::min(count+1,unsigned(history.size()));
                for(unsigned i=count-1;i>0;--i)history[i]=history[i-1];
                history[0]=fromPose(source.azimuth,source.elevation,source.distance);
                opacity=1;
                level=std::clamp(std::sqrt(source.rms),0.f,1.f);
            }
            else if((opacity=std::max(0.f,opacity-.1f))==0)count=0;
        }
    };
    void drawTrail(juce::Graphics& g,const Trail& trail) const
    {
        if(!trail.count)return;
        const auto colour=trail.object?ui::signalColour():ui::accentColour();
        for(unsigned i=1;i<trail.count;++i)
        {
            g.setColour(colour.withAlpha(trail.opacity*(1.f-.1f*i)));
            g.drawLine(juce::Line<float>(project(trail.history[i-1]),project(trail.history[i])),2.f);
        }
        const auto p=project(trail.history[0]);
        const float r=7.f+18.f*trail.level;
        g.setColour(colour.withAlpha(trail.opacity*.8f));
        g.drawEllipse(p.x-r,p.y-r,2*r,2*r,2.f);
        g.setColour(colour.withAlpha(trail.opacity));
        g.fillEllipse(p.x-4,p.y-4,8,8);
        g.setColour(juce::Colours::white.withAlpha(trail.opacity));
        g.drawEllipse(p.x-4,p.y-4,8,8,1.f);
    }
    static constexpr double initialYaw = .56, initialPitch = .81;
    double yaw = initialYaw, pitch = initialPitch, extent = 1., halfRoomHeight = .76;
    double zoom=1.;
    void reset() { yaw=initialYaw; pitch=initialPitch; zoom=1.; }
    double depthOf(Position p) const
    {
        return p.y*std::sin(pitch)+(p.x*std::sin(yaw)-p.z*std::cos(yaw))*std::cos(pitch);
    }
    double sceneScale() const
    {
        // Fixed-distance orthographic camera. The diagonal is independent of the
        // orientation and encloses every vertex, including elevated channels.
        const double w=2.20*extent,d=2.24*extent,h=2.*halfRoomHeight*extent;
        const double radius=.5*std::sqrt(w*w+d*d+h*h);
        return .496*std::min(bounds.getWidth(),bounds.getHeight())*extent/radius*zoom;
    }
    juce::Rectangle<float> bounds;

    static Position fromPose(double azimuth, double elevation, double distance)
    {
        const auto az = juce::degreesToRadians(azimuth), el = juce::degreesToRadians(elevation);
        return { -distance * std::cos(el) * std::sin(az), distance * std::sin(el),
                 distance * std::cos(el) * std::cos(az) };
    }
    juce::Point<float> project(Position p) const
    {
        const auto scale = sceneScale()/extent;
        const auto horizontal = p.x * std::cos(yaw) + p.z * std::sin(yaw);
        const auto depth = -p.x * std::sin(yaw) + p.z * std::cos(yaw);
        return bounds.getCentre() + juce::Point<float>((float)(horizontal * scale),
            (float)(-(p.y * std::cos(pitch) + depth * std::sin(pitch)) * scale));
    }
    bool showsAngles() const
    {
        return std::abs(pitch-juce::MathConstants<double>::halfPi)<.01
            || (std::abs(pitch)<.01 && std::abs(std::cos(yaw))<.01);
    }
    juce::Point<float> guideEnd(int angle) const
    {
        return project(std::abs(pitch)<.01 ? fromPose(0.,angle,.68*extent) : fromPose(angle,0.,.86*extent));
    }
    juce::Rectangle<float> guideLabel(int angle) const
    {
        const auto origin=project(listenerCentre);
        return juce::Rectangle<float>(42.f,18.f).withCentre(origin+(guideEnd(angle)-origin)*.76f);
    }
    bool overlapsAngleGuide(juce::Rectangle<float> box) const
    {
        if(showsAngles())
            for(int angle:{0,-30,30,-110,110})
                if(guideLabel(angle).expanded(3.f).intersects(box))return true;
        return false;
    }
    void draw(juce::Graphics& g) const
    {
        const double width = 1.10*extent, depth = 1.12*extent;
        const double floor = -halfRoomHeight*extent, ceiling = halfRoomHeight*extent;
        const auto line = [&](Position a, Position b)
        { g.drawLine(juce::Line<float>(project(a), project(b)), 1.f); };
        const auto ink=ui::studioColour(0xff59616c,0xffa4b2c4);
        const auto surface=[&](Position a,Position b,Position c,Position d,juce::Colour tint)
        {
            juce::Path p;
            p.startNewSubPath(project(a));p.lineTo(project(b));p.lineTo(project(c));p.lineTo(project(d));p.closeSubPath();
            g.setGradientFill(juce::ColourGradient(tint.darker(.08f),project(a),tint,project(c),false));
            g.fillPath(p);
        };
        const double back=std::cos(yaw)>=0?depth:-depth;
        const double side=std::sin(yaw)>=0?-width:width;
        surface({-width,floor,back},{width,floor,back},{width,ceiling,back},{-width,ceiling,back},
                ui::studioColour(0xfffafafb,0xff202936));
        surface({side,floor,-depth},{side,floor,depth},{side,ceiling,depth},{side,ceiling,-depth},
                ui::studioColour(0xfff3f4f6,0xff19212c));
        if(back>0)
            surface({-.6*extent,0,depth},{.6*extent,0,depth},{.6*extent,.55*extent,depth},{-.6*extent,.55*extent,depth},
                    ui::studioColour(0xffffffff,0xff384859));
        juce::Path plane;
        plane.startNewSubPath(project({-width,floor,-depth}));
        plane.lineTo(project({width,floor,-depth}));plane.lineTo(project({width,floor,depth}));
        plane.lineTo(project({-width,floor,depth}));plane.closeSubPath();
        g.setGradientFill(juce::ColourGradient(ui::studioColour(0xffdcdee1,0xff151b24),project({0,floor,back}),ui::studioColour(0xfff3f4f6,0xff242c38),project({0,floor,-back}),false));g.fillPath(plane);
        for(int i=-7;i<=7;++i)
        {
            g.setColour(ink.withAlpha(i==0?.27f:i%2?.07f:.12f));
            line({width*i/8.,floor,-depth},{width*i/8.,floor,depth});
            line({-width,floor,depth*i/8.},{width,floor,depth*i/8.});
        }
        g.setColour(ink.withAlpha(.34f));
        for(double x : {-width,width})
            for(double z : {-depth,depth}) line({x,floor,z},{x,ceiling,z});
        for(double h : {floor,ceiling})
        {
            for(double x : {-width,width}) line({x,h,-depth},{x,h,depth});
            for(double z : {-depth,depth}) line({-width,h,z},{width,h,z});
        }
        g.setColour(ink.withAlpha(.58f));
        line({-width,floor,depth},{width,floor,depth});
        for(double x:{-.6*extent,.6*extent})line({x,0,depth},{x,.55*extent,depth});
        for(double y:{0.,.55*extent})line({-.6*extent,y,depth},{.6*extent,y,depth});
        g.setColour(ui::mutedTextColour());
        const auto wall = project({0,ceiling,depth});
        g.setFont(15.f);
        if(showsAngles())
        {
            const auto origin=project(listenerCentre);
            for(int angle : {0,-30,30,-110,110})
            {
                const auto end=guideEnd(angle);
                g.setColour(ui::mutedTextColour().withAlpha(.23f));
                g.drawLine(juce::Line<float>(origin,end),1.f);
                g.setColour(ui::mutedTextColour());
                g.drawText((angle>0?juce::String("+"):juce::String())+juce::String(angle)+juce::String::fromUTF8("°"),
                           guideLabel(angle),juce::Justification::centred);
            }
        }
        else g.drawText(juce::String::fromUTF8("정면 0°"), juce::Rectangle<float>(wall.x-34,std::max(bounds.getY(),wall.y-28),68,18),
                   juce::Justification::centred);
    }

    static constexpr Position listenerCentre {0.,0.,0.};
    Position ear(int side) const { return {side*.096*extent,0.,0.}; }
    Position gazeTip() const { return {0.,0.,.42*extent}; }

    void drawListener(juce::Graphics& g) const
    {
        const auto ink=ui::signalColour();
        const Position right{1,0,0}, up{0,1,0}, forward{0,0,1};
        const auto drawEar=[&](int side)
        {
            drawBox(g,ear(side),right,up,forward,{.018,.046,.031},ink.darker(.4f));
        };
        const auto drawGaze=[&]
        {
            drawBox(g,{0,0,.195*extent},right,up,forward,{.013,.013,.105},ink);
            // Square pyramid with its axis on the zero-elevation centre line.
            const double r=.062*extent, z=.30*extent;
            const std::array<Position,4> base {{{-r,-r,z},{r,-r,z},{r,r,z},{-r,r,z}}};
            const auto tip=project(gazeTip());
            for(size_t i=0;i<base.size();++i)
            {
                juce::Path face;
                face.startNewSubPath(project(base[i]));
                face.lineTo(project(base[(i+1)%base.size()]));
                face.lineTo(tip);
                face.closeSubPath();
                g.setColour(ink);
                g.fillPath(face);
            }
        };
        const int nearSide=depthOf(right)>0 ? 1 : -1;
        const bool facingCamera=depthOf(forward)>0;
        if(!facingCamera)drawGaze();
        drawEar(-nearSide);
        drawBox(g,listenerCentre,right,up,forward,{.084,.105,.094},ink);
        drawEar(nearSide);
        if(facingCamera)drawGaze();
    }
    void drawDrop(juce::Graphics& g,Position centre,bool selected) const
    {
        const auto foot=project({centre.x,-halfRoomHeight*extent,centre.z});
        const auto p=project(centre);
        g.setColour((selected?ui::signalColour():ui::mutedTextColour()).withAlpha(selected?.85f:.46f));
        if(foot.getDistanceFrom(p)>1)g.drawLine({foot,p},1.f);
        g.drawEllipse(foot.x-4,foot.y-2,8,4,1.f);
    }
    void drawSpeaker(juce::Graphics& g,Position centre,double azimuth,double elevation,bool selected) const
    {
        const auto normal=fromPose(azimuth,elevation,-1.);
        const auto right=fromPose(azimuth-90.,0.,1.);
        const auto up=fromPose(azimuth,elevation+90.,1.);
        const auto ink=selected?ui::signalColour():ui::studioColour(0xff61758a,0xff8ca1b5);
        drawBox(g,centre,right,up,normal,{.103*.74,.103,.103*.65},ink);
    }

private:
    void drawBox(juce::Graphics& g,Position centre,Position right,Position up,Position normal,
                 Position halfSize,juce::Colour ink) const
    {
        const auto unit=extent;
        auto vertex=[&](double x,double y,double z){
            return project({centre.x+unit*(right.x*x+up.x*y+normal.x*z),
                            centre.y+unit*(right.y*x+up.y*y+normal.y*z),
                            centre.z+unit*(right.z*x+up.z*y+normal.z*z)});
        };
        auto face=[&](Position axis,double sign,auto a,auto b,auto c,auto d){
            juce::Path p;
            p.startNewSubPath(a);p.lineTo(b);p.lineTo(c);p.lineTo(d);p.closeSubPath();
            const auto light=float(sign*(-.40*axis.x+.83*axis.y-.39*axis.z));
            g.setColour(light>0?ink.brighter(.62f*light):ink.darker(-.68f*light));
            g.fillPath(p);
        };
        const auto [x,y,z]=halfSize;
        const double u=depthOf(right)>0?1.:-1.,v=depthOf(up)>0?1.:-1.,w=depthOf(normal)>0?1.:-1.;
        face(right,u,vertex(u*x,-y,-z),vertex(u*x,y,-z),vertex(u*x,y,z),vertex(u*x,-y,z));
        face(up,v,vertex(-x,v*y,-z),vertex(x,v*y,-z),vertex(x,v*y,z),vertex(-x,v*y,z));
        face(normal,w,vertex(-x,-y,w*z),vertex(x,-y,w*z),vertex(x,y,w*z),vertex(-x,y,w*z));
    }
};
}
