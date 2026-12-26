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
        juce::Path front;
        front.startNewSubPath(project({-width,floor,depth}));front.lineTo(project({width,floor,depth}));
        front.lineTo(project({width,ceiling,depth}));front.lineTo(project({-width,ceiling,depth}));front.closeSubPath();
        g.setColour(juce::Colour(0x123d94ea));g.fillPath(front);
        for(int i=-7;i<=7;++i)
        {
            g.setColour(juce::Colour(i==0?0xa35297d1:i%2?0x347792ac:0x647792ac));
            line({width*i/8.,floor,-depth},{width*i/8.,floor,depth});
            line({-width,floor,depth*i/8.},{width,floor,depth*i/8.});
        }
        g.setColour(juce::Colour(0xb07891aa));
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
        g.setColour(juce::Colour(0xff568bc2));
        const auto wall = project({0,ceiling,depth});
        g.drawText(juce::String::fromUTF8("정면 0°"), juce::Rectangle<float>(wall.x-34,std::max(bounds.getY(),wall.y-19),68,18),
                   juce::Justification::centred);
    }

    void drawListener(juce::Graphics& g) const
    {
        using V=juce::Point<float>;
        const float scale=float(sceneScale());
        const auto floor=project({0,-halfRoomHeight*extent,0});
        const float shadowHeight=scale*float(.045+.14*std::abs(std::sin(pitch)));
        for(int i=10;i>0;--i)
        {
            g.setColour(juce::Colour(0x12071429));
            g.fillEllipse(juce::Rectangle<float>(scale*(.26f+.052f*i),shadowHeight*(1.f+.15f*i)).withCentre(floor));
        }
        const auto gaze=[&]
        {
            const auto nearPoint=project({0,0,.18*extent}),farPoint=project({0,0,.50*extent});
            if(nearPoint.getDistanceFrom(farPoint)<6)return;
            g.setColour(juce::Colour(0xff36b6ef));g.drawArrow({nearPoint,farPoint},1.8f,8,7);
        };
        if(depthOf({0,0,1})<0)gaze();

        // Elliptical cross-sections. Shade the vertices from their surface
        // normals, with an upper key, soft fill and a cool grazing highlight.
        struct Ring{double y,rx,rz;};
        const Ring body[]={{-.67,0,0},{-.66,.17,.10},{-.64,.203,.128},{-.57,.212,.14},
            {-.46,.237,.154},{-.39,.265,.158},{-.34,.282,.15},{-.305,.279,.14},
            {-.28,.257,.133},{-.26,.215,.122},{-.245,.16,.109},{-.22,.103,.09},
            {-.20,.077,.076},{-.17,.068,.071},{-.095,.072,.074},{-.09,0,0}};
        struct Face {V v[4];double depth;juce::Colour colour;};
        std::vector<Face> mesh;mesh.reserve(800);
        auto surface=[&](const auto& rings,double cx,double cz,juce::Colour base)
        {
            constexpr double step=juce::MathConstants<double>::twoPi/32;
            auto vertex=[&](Ring r,double a){return Position{extent*(cx+r.rx*std::sin(a)),extent*r.y,extent*(cz+r.rz*std::cos(a))};};
            for(size_t j=1;j<std::size(rings);++j)
            {
                const auto a=rings[j-1],b=rings[j];
                for(int i=0;i<32;++i)
                {
                    const double t=(i+.5)*step,s=std::sin(t),c=std::cos(t);
                    const double rx=a.rx+b.rx,rz=a.rz+b.rz;
                    const double x=rz*s*(b.y-a.y),z=rx*c*(b.y-a.y),y=rz*s*s*(a.rx-b.rx)+rx*c*c*(a.rz-b.rz);
                    const double len=std::sqrt(x*x+y*y+z*z);
                    const double facing=depthOf({x,y,z})/len;
                    if(facing<0)continue;
                    const double light=std::clamp(.32+(-.32*x+.58*y-.22*z)/len+.30*std::pow(1-facing,3),0.,1.);
                    const auto colour=base.interpolatedWith(juce::Colour(0xffc8e3fc),float(light));
                    mesh.push_back({{project(vertex(a,i*step)),project(vertex(a,(i+1)*step)),
                        project(vertex(b,(i+1)*step)),project(vertex(b,i*step))},
                        .5*(depthOf(vertex(a,t))+depthOf(vertex(b,t))),colour});
                }
            }
        };
        surface(body,0,0,juce::Colour(0xff203856));
        auto oval=[&](double x,double y,double z,double w,double h,double d,juce::uint32 colour)
        {
            std::array<Ring,21> rings;
            for(int i=0;i<=20;++i)
            {
                const double t=(i-10)*juce::MathConstants<double>::pi/20;
                rings[i]={y+h*std::sin(t),w*std::cos(t),d*std::cos(t)};
            }
            surface(rings,x,z,juce::Colour(colour));
        };
        oval(0,0,0,.132,.174,.151,0xff547597);
        for(double x:{-.131,.131})oval(x,-.02,.0,.026,.052,.036,0xff416585);
        oval(0,-.024,.144,.023,.030,.026,0xff7593ad);
        std::sort(mesh.begin(),mesh.end(),[](auto& a,auto& b){return a.depth<b.depth;});
        juce::Path patch;
        for(const auto& f:mesh)
        {
            patch.clear();patch.startNewSubPath(f.v[0]);patch.lineTo(f.v[1]);patch.lineTo(f.v[2]);patch.lineTo(f.v[3]);patch.closeSubPath();
            g.setColour(f.colour);g.fillPath(patch);g.strokePath(patch,juce::PathStrokeType(.72f));
        }
        if(depthOf({0,0,1})>=0)gaze();
    }



    void drawDrop(juce::Graphics& g,Position centre,bool selected) const
    {
        const auto foot=project({centre.x,-halfRoomHeight*extent,centre.z});
        const auto p=project(centre);
        const float dash[]={3,4};
        g.setColour(juce::Colour(selected?0xff219ede:0xff7094b9).withAlpha(.76f));
        if(foot.getDistanceFrom(p)>1)g.drawDashedLine({foot,p},dash,2,1);
        g.drawEllipse(foot.x-4,foot.y-2,8,4,1.2f);
        if(selected)
        {
            const float radius=float(.32*sceneScale());
            g.setGradientFill(juce::ColourGradient(juce::Colour(0xb845cdff),p,juce::Colour(0x0039baff),p.translated(radius,0),true));
            g.fillEllipse(p.x-radius,p.y-radius,radius*2,radius*2);
        }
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
        const auto face=[&](juce::Point<float> a1,juce::Point<float> b,juce::Point<float> c,juce::Point<float> d,juce::uint32 colour)
        {
            juce::Path path;path.startNewSubPath(a1);path.lineTo(b);path.lineTo(c);path.lineTo(d);path.closeSubPath();
            g.setColour(juce::Colour(colour));g.fillPath(path);
            g.setColour(juce::Colour(selected?0xff4ae0ff:0xff7794b2));g.strokePath(path,juce::PathStrokeType(.8f));
        };
        const double x=depthOf(right)>0?.8:-.8,y=depthOf(up)>0?1.35:-1.35,z=depthOf(front)>0?.85:-.85;
        face(local(x,-y,-z),local(x,y,-z),local(x,y,z),local(x,-y,z),0xff31455c);
        face(local(-x,y,-z),local(x,y,-z),local(x,y,z),local(-x,y,z),0xff6b86a2);
        face(local(-x,-y,z),local(x,-y,z),local(x,y,z),local(-x,y,z),0xff101a2c);
        if(z<0)return;
        const auto disc=[&](double y0,double r,juce::uint32 light,juce::uint32 shade)
        {
            juce::Path ring;
            for(int i=0;i<32;++i)
            {
                const double angle=i*juce::MathConstants<double>::pi/16;
                auto p=local(r*std::cos(angle),y0+r*std::sin(angle),z);
                if(i==0)ring.startNewSubPath(p);else ring.lineTo(p);
            }
            ring.closeSubPath();
            g.setGradientFill(juce::ColourGradient(juce::Colour(light),local(-.4*r,y0+.88*r,z),
                juce::Colour(shade),local(.4*r,y0-.88*r,z),false));g.fillPath(ring);
        };
        disc(-.43,.68,0xff97afc5,0xff49627a);
        disc(-.43,.60,0xff060a13,0xff192c40);
        disc(-.43,.46,0xff23364b,0xff9db6ca);
        disc(-.43,.21,0xff7793a8,0xff050a15);
        disc(.75,.36,0xffc0d4de,0xff4c667f);
        disc(.75,.28,0xff0c1726,0xff223852);
        disc(.75,.16,0xffeffbff,0xff58799d);
    }
};
}

