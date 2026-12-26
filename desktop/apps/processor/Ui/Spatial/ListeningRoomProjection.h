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
    static constexpr double initialYaw = .296706, initialPitch = .558505;
    double yaw = initialYaw, pitch = initialPitch, extent = 1., halfRoomHeight = .76;
    void reset() { yaw=initialYaw; pitch=initialPitch; }
    double depthOf(Position p) const
    {
        return p.y*std::sin(pitch)+(p.x*std::sin(yaw)-p.z*std::cos(yaw))*std::cos(pitch);
    }
    double sceneScale() const
    {
        const double halfWidth=1.24*std::abs(std::cos(yaw))+1.42*std::abs(std::sin(yaw));
        const double halfDepth=1.24*std::abs(std::sin(yaw))+1.42*std::abs(std::cos(yaw));
        const double halfHeight=halfRoomHeight*std::abs(std::cos(pitch))+halfDepth*std::abs(std::sin(pitch));
        return .46*std::min(bounds.getWidth()/halfWidth,bounds.getHeight()/halfHeight);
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
        g.setColour(ui::borderColour().withAlpha(.5f));
        for(int i=-3;i<=3;++i)
        {
            line({width*i/4.,floor,-depth},{width*i/4.,floor,depth});
            line({-width,floor,depth*i/4.},{width,floor,depth*i/4.});
        }
        g.setColour(ui::mutedTextColour());
        for(double x : {-width,width})
            for(double z : {-depth,depth}) line({x,floor,z},{x,ceiling,z});
        for(double h : {floor,ceiling})
        {
            for(double x : {-width,width}) line({x,h,-depth},{x,h,depth});
            for(double z : {-depth,depth}) line({-width,h,z},{width,h,z});
        }
        g.setColour(juce::Colour(0xff549ad8));
        line({-width,floor,depth},{width,floor,depth});
        for(double x:{-.6*extent,.6*extent})line({x,0,depth},{x,.63*extent,depth});
        for(double y:{0.,.63*extent})line({-.6*extent,y,depth},{.6*extent,y,depth});
        g.setColour(ui::textColour());
        const auto wall = project({0,ceiling,depth});
        g.drawText(juce::String::fromUTF8("정면 0°"), juce::Rectangle<float>(wall.x-34,std::max(bounds.getY(),wall.y-19),68,18),
                   juce::Justification::centred);
    }

    // Revolve a shoulder, neck and head profile around the listener's vertical axis.
    void drawListener(juce::Graphics& g) const
    {
        struct Ring { double y, width, depth; };
        const Ring profile[]={{-.65,.21,.14},{-.38,.27,.15},{-.28,.25,.14},
            {-.20,.10,.09},{-.15,.075,.07},{-.11,.12,.13},{.045,.14,.16},
            {.13,.105,.12},{.17,.045,.055},{.18,0,0}};
        const auto point=[&](Ring r,double a)
        {return Position{extent*r.width*std::sin(a),extent*r.y,extent*r.depth*std::cos(a)};};
        const auto face=[&](Position a,Position b,Position c,Position d,juce::Colour colour)
        {
            juce::Path p;
            p.startNewSubPath(project(a));p.lineTo(project(b));p.lineTo(project(c));p.lineTo(project(d));p.closeSubPath();
            g.setColour(colour);g.fillPath(p);g.strokePath(p,juce::PathStrokeType(.65f));
        };
        const auto gaze=[&]
        {
            g.setColour(juce::Colour(0xff438edf));
            g.drawArrow({project({0,0,.16*extent}),project({0,0,.51*extent})},2.f,8.f,7.f);
        };
        if(depthOf({0,0,1})<0)gaze();
        for(int k=0;k<9;++k)
        {
            const int j=std::sin(pitch)>0?k:8-k;
            const auto a=profile[j], b=profile[j+1];
            for(int i=0;i<20;++i)
            {
                const double t=juce::MathConstants<double>::pi/10, mid=(i+.5)*t;
                const Position normal{std::sin(mid)*(b.y-a.y),a.width-b.width,std::cos(mid)*(b.y-a.y)};
                if(depthOf(normal)<0)continue;
                auto colour=juce::Colour(j<4?0xff496484:0xff94b5d1);
                face(point(a,i*t),point(a,(i+1)*t),point(b,(i+1)*t),point(b,i*t),
                     colour.brighter(float(.2+.14*std::cos(mid)+.1*std::sin(mid))));
            }
        }
        if(depthOf({0,0,1})>=0)gaze();
        // Close the base when the camera rotates underneath the shoulders.
        if(std::sin(pitch)<0)
        {
            juce::Path base;
            base.startNewSubPath(project(point(profile[0],0)));
            for(int i=1;i<20;++i)base.lineTo(project(point(profile[0],i*juce::MathConstants<double>::pi/10)));
            base.closeSubPath();g.setColour(juce::Colour(0xff496484));g.fillPath(base);
        }
    }

    void drawSpeaker(juce::Graphics& g,Position centre,double azimuth,double elevation) const
    {
        // Local +z points from the cabinet to the listener, including elevation.
        const double a=juce::degreesToRadians(azimuth), e=juce::degreesToRadians(elevation);
        const Position right{std::cos(a),0,std::sin(a)},up{std::sin(a)*std::sin(e),std::cos(e),-std::cos(a)*std::sin(e)};
        const Position front=fromPose(azimuth,elevation,-1.);
        const double unit=extent*std::clamp(8./sceneScale(),.065,.14);
        const auto local=[&](double x,double y,double z)
        {return project({centre.x+unit*(right.x*x+up.x*y+front.x*z),
                         centre.y+unit*(up.y*y+front.y*z),centre.z+unit*(right.z*x+up.z*y+front.z*z)});};
        const auto face=[&](juce::Point<float> a1,juce::Point<float> b,juce::Point<float> c,juce::Point<float> d,juce::uint32 colour)
        {
            juce::Path path;path.startNewSubPath(a1);path.lineTo(b);path.lineTo(c);path.lineTo(d);path.closeSubPath();
            g.setColour(juce::Colour(colour));g.fillPath(path);
            g.setColour(juce::Colour(0xff7194c1));g.strokePath(path,juce::PathStrokeType(.8f));
        };
        const double x=depthOf(right)>0?.8:-.8,y=depthOf(up)>0?1.35:-1.35,z=depthOf(front)>0?.85:-.85;
        face(local(x,-y,-z),local(x,y,-z),local(x,y,z),local(x,-y,z),0xff203852);
        face(local(-x,y,-z),local(x,y,-z),local(x,y,z),local(-x,y,z),0xff55769a);
        face(local(-x,-y,z),local(x,-y,z),local(x,y,z),local(-x,y,z),0xff16283f);
        if(z>0)
            for(double offset:{-.43,.72})
            {
                const double radius=offset<0?.54:.24;
                juce::Path driver;
                for(int i=0;i<16;++i)
                {
                    const double angle=i*juce::MathConstants<double>::pi/8;
                    auto p=local(radius*std::cos(angle),offset+radius*std::sin(angle),z);
                    if(i==0)driver.startNewSubPath(p);else driver.lineTo(p);
                }
                driver.closeSubPath();g.setColour(juce::Colour(0xff68c9fa));g.strokePath(driver,juce::PathStrokeType(1.2f));
            }
    }
};
}

