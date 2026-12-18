#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include <cmath>

namespace xtc::spatial
{
// Listener coordinates: x points right, y up and z forward. Orthographic
// projection keeps a change of viewpoint independent of the audio scene.
class ListeningRoomProjection
{
public:
    struct Position { double x, y, z; };
    double yaw = -.28, pitch = .49, zoom = 1., extent = 1.;
    juce::Rectangle<float> bounds;

    static Position fromPose(double azimuth, double elevation, double distance)
    {
        const auto az = juce::degreesToRadians(azimuth), el = juce::degreesToRadians(elevation);
        return { -distance * std::cos(el) * std::sin(az), distance * std::sin(el),
                 distance * std::cos(el) * std::cos(az) };
    }
    juce::Point<float> project(Position p) const
    {
        const auto scale = std::min(bounds.getWidth()/3.8, bounds.getHeight()/3.8) * zoom / extent;
        const auto horizontal = p.x * std::cos(yaw) + p.z * std::sin(yaw);
        const auto depth = -p.x * std::sin(yaw) + p.z * std::cos(yaw);
        return bounds.getCentre() + juce::Point<float>((float)(horizontal * scale),
            (float)(-(p.y * std::cos(pitch) + depth * std::sin(pitch)) * scale));
    }
    void draw(juce::Graphics& g) const
    {
        const double width = 1.24*extent, depth = 1.42*extent;
        const double floor = -.82*extent, ceiling = 1.14*extent;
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
        g.setColour(ui::textColour());
        const auto origin = project({0,0,0}), front = project({0,0,.22*extent});
        g.drawArrow({origin,front},2.f,7.f,6.f);
        g.fillEllipse(origin.x-3.5f,origin.y-3.5f,7.f,7.f);
        const auto wall = project({0,ceiling,depth});
        g.drawText(juce::String::fromUTF8("앞"), juce::Rectangle<float>(wall.x-18,wall.y-20,36,18),
                   juce::Justification::centred);
    }
};
}

