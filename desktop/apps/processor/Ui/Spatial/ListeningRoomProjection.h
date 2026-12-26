#pragma once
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
    static constexpr double initialYaw = .15, initialPitch = .61548;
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
        const double w=2.48*extent,d=2.84*extent,h=2.*halfRoomHeight*extent;
        const double radius=.5*std::sqrt(w*w+d*d+h*h);
        return .49*std::min(bounds.getWidth(),bounds.getHeight())*extent/radius*zoom;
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
    void draw(juce::Graphics& g) const
    {
        const double width = 1.24*extent, depth = 1.42*extent;
        const double floor = -halfRoomHeight*extent, ceiling = halfRoomHeight*extent;
        const auto line = [&](Position a, Position b)
        { g.drawLine(juce::Line<float>(project(a), project(b)), 1.f); };
        const auto ink=ui::studioDark?ui::metaColour():ui::accentColour();
        juce::Path plane;
        plane.startNewSubPath(project({-width,floor,-depth}));
        plane.lineTo(project({width,floor,-depth}));plane.lineTo(project({width,floor,depth}));
        plane.lineTo(project({-width,floor,depth}));plane.closeSubPath();
        g.setColour(ui::studioColour(0xffedf1f6,0xff18232f));g.fillPath(plane);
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
        for(double x:{-.6*extent,.6*extent})line({x,0,depth},{x,.63*extent,depth});
        for(double y:{0.,.63*extent})line({-.6*extent,y,depth},{.6*extent,y,depth});
        g.setColour(ui::mutedTextColour());
        const auto wall = project({0,ceiling,depth});
        g.drawText(juce::String::fromUTF8("정면 0°"), juce::Rectangle<float>(wall.x-34,std::max(bounds.getY(),wall.y-19),68,18),
                   juce::Justification::centred);
    }

    void drawListener(juce::Graphics& g) const
    {
        const auto centre=project({0,0,0});
        const auto anchor=project({0,-halfRoomHeight*extent,0});
        const float r=juce::jlimit(9.f,23.f,float(.147*sceneScale()));
        const auto ink=ui::studioDark?ui::textColour():ui::accentColour();
        g.setColour(ink.withAlpha(.32f));
        g.drawLine({centre,anchor},1.f);
        for(float width:{2.1f,3.1f})
        {
            const float height=std::max(3.f,width*r*float(std::abs(std::sin(pitch))));
            g.drawEllipse(juce::Rectangle<float>(width*r,height).withCentre(anchor),1.f);
        }
        // A circular head remains legible edge-on. The ear axis and the
        // chevron rotate with the projected listener, including side views.
        auto forward=project({0,0,extent})-centre;
        const float length=forward.getDistanceFromOrigin();
        forward=length>.01f?forward/length:juce::Point<float>(0,-1);
        const juce::Point<float> side{-forward.y,forward.x};
        g.setColour(ui::cardColour());g.fillEllipse(juce::Rectangle<float>(2*r,2*r).withCentre(centre));
        g.setColour(ink);g.drawEllipse(juce::Rectangle<float>(2*r,2*r).withCentre(centre),1.8f);
        for(float offset:{-1.f,1.f})
            g.fillEllipse(juce::Rectangle<float>(5,5).withCentre(centre+side*(offset*r)));
        const auto tip=centre+forward*(r+10);
        const auto base=centre+forward*(r+4);
        juce::Path chevron;
        chevron.startNewSubPath(base-side*5.f);chevron.lineTo(tip);chevron.lineTo(base+side*5.f);
        g.setColour(ui::signalColour());
        g.strokePath(chevron,juce::PathStrokeType(2.f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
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
        // Local +z points from the cabinet to the listener, including elevation.
        const double a=juce::degreesToRadians(azimuth), e=juce::degreesToRadians(elevation);
        const Position right{std::cos(a),0,std::sin(a)},up{std::sin(a)*std::sin(e),std::cos(e),-std::cos(a)*std::sin(e)};
        const Position front=fromPose(azimuth,elevation,-1.);
        const double unit=extent*.126;
        const auto local=[&](double x,double y,double z)
        {return project({centre.x+unit*(right.x*x+up.x*y+front.x*z),
                         centre.y+unit*(up.y*y+front.y*z),centre.z+unit*(right.z*x+up.z*y+front.z*z)});};
        const auto cabinet=selected?ui::signalColour():ui::accentColour();
        const auto edge=cabinet.interpolatedWith(juce::Colours::white,.50f);
        const auto face=[&](juce::Point<float> a1,juce::Point<float> b,juce::Point<float> c,juce::Point<float> d,float light)
        {
            juce::Path path;
            path.startNewSubPath(a1);path.lineTo(b);path.lineTo(c);path.lineTo(d);path.closeSubPath();
            g.setColour(cabinet.interpolatedWith(juce::Colours::white,light));g.fillPath(path);
            g.setColour(edge);g.strokePath(path,juce::PathStrokeType(.8f));
        };
        const double x=depthOf(right)>0?.8:-.8,y=depthOf(up)>0?1.35:-1.35,z=depthOf(front)>0?.85:-.85;
        face(local(x,-y,-z),local(x,y,-z),local(x,y,z),local(x,-y,z),.18f);
        face(local(-x,y,-z),local(x,y,-z),local(x,y,z),local(-x,y,z),.35f);
        face(local(-x,-y,z),local(x,-y,z),local(x,y,z),local(-x,y,z),0.f);
        if(z<0)return;
        juce::Path baffle;
        for(int i=0;i<=32;++i)
        {
            const double angle=i*juce::MathConstants<double>::pi/16;
            const auto point=local(.55*std::cos(angle),-.42+.55*std::sin(angle),z);
            if(i==0)baffle.startNewSubPath(point);else baffle.lineTo(point);
        }
        baffle.startNewSubPath(local(-.31,.72,z));baffle.lineTo(local(.31,.72,z));
        g.setColour(juce::Colours::white.withAlpha(.83f));
        g.strokePath(baffle,juce::PathStrokeType(1.25f));
    }
};
}
