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
        g.drawText(juce::String::fromUTF8("정면 0°"), juce::Rectangle<float>(wall.x-34,std::max(bounds.getY(),wall.y-28),68,18),
                   juce::Justification::centred);
    }

    void drawListener(juce::Graphics& g) const
    {
        const auto centre=project({0,0,0});
        const auto anchor=project({0,-halfRoomHeight*extent,0});
        const float r=float(.18*sceneScale());
        const float shadow=std::max(3.f,1.45f*r*float(std::abs(std::sin(pitch))));
        g.setColour(ui::accentColour().withAlpha(.16f));
        g.fillEllipse(juce::Rectangle<float>(2.3f*r,shadow).withCentre(anchor));
        g.setColour(ui::metaColour().withAlpha(.42f));g.drawLine({centre,anchor},1.f);

        // Depth-test the geometric head and forward marker.
        const double cy=std::cos(yaw),sy=std::sin(yaw),cp=std::cos(pitch),sp=std::sin(pitch);
        const Position eye{sy*cp,sp,-cy*cp};
        struct Part {Position centre,radius;juce::Colour tint;};
        const auto shell=ui::studioColour(0xff456885,0xff9bbcd1);
        const auto neck=ui::studioColour(0xff274867,0xff507892);
        const Part parts[]={
            {{0,-1.05,-.14},{.48,.62,.46},neck},
            {{0,.06,0},{.83,1.12,.98},shell},
            {{0,-.36,.34},{.70,.72,.67},shell},
            {{0,-.12,1.0},{.18,.28,.30},ui::signalColour()}};
        const int side=2*int(std::ceil(1.85*r));
        juce::Image image(juce::Image::ARGB,side*2,side*2,true);
        juce::Image::BitmapData pixels(image,juce::Image::BitmapData::writeOnly);
        for(int y=0;y<side*2;++y)for(int x=0;x<side*2;++x)
        {
            const double u=(x+.5-side)/(2*r),v=(side-y-.5)/(2*r);
            const Position origin{u*cy-v*sy*sp,v*cp,u*sy+v*cy*sp};
            double nearest=-3.;
            for(const auto& part:parts)
            {
                const auto a=part.radius;
                const double dx=origin.x-part.centre.x,dy=origin.y-part.centre.y,dz=origin.z-part.centre.z;
                const double ix=1/(a.x*a.x),iy=1/(a.y*a.y),iz=1/(a.z*a.z);
                const double A=eye.x*eye.x*ix+eye.y*eye.y*iy+eye.z*eye.z*iz;
                const double B=dx*eye.x*ix+dy*eye.y*iy+dz*eye.z*iz;
                const double C=dx*dx*ix+dy*dy*iy+dz*dz*iz-1.;
                const double disc=B*B-A*C;
                if(disc<0)continue;
                const double t=(std::sqrt(disc)-B)/A;
                if(t<=nearest)continue;
                nearest=t;
                const double nx=(dx+eye.x*t)*ix,ny=(dy+eye.y*t)*iy,nz=(dz+eye.z*t)*iz;
                const double light=(-.46*(nx*cy+nz*sy)+.72*(ny*cp+(nz*cy-nx*sy)*sp)
                    +.52*(nx*eye.x+ny*eye.y+nz*eye.z))/std::sqrt(nx*nx+ny*ny+nz*nz);
                const auto colour=light<0?part.tint.darker(float(-light)*1.6f)
                    :part.tint.interpolatedWith(juce::Colours::white,float(light*light)*.72f);
                pixels.setPixelColour(x,y,colour);
            }
        }
        g.setOpacity(1.f);
        g.drawImage(image,juce::Rectangle<float>(float(side),float(side)).withCentre(centre));
        auto forward=project({0,0,extent})-centre;
        if(forward.getDistanceFromOrigin()>1.f)
        {
            forward/=forward.getDistanceFromOrigin();
            const juce::Point<float> right{-forward.y,forward.x};
            const auto base=centre+forward*(r*1.32f);
            juce::Path marker;marker.addTriangle(base-right*5,base+forward*8,base+right*5);
            g.setColour(ui::signalColour());g.fillPath(marker);
        }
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
        // A shallow chamfered acoustic panel. Its front faces the listening point.
        const auto normal=fromPose(azimuth,elevation,-1.);
        const auto right=fromPose(azimuth-90.,0.,1.);
        const auto up=fromPose(azimuth,elevation+90.,1.);
        const auto unit=.103*extent;
        auto vertex=[&](double x,double y,double z){
            return project({centre.x+unit*(right.x*x+up.x*y+normal.x*z),
                            centre.y+unit*(right.y*x+up.y*y+normal.y*z),
                            centre.z+unit*(right.z*x+up.z*y+normal.z*z)});
        };
        const auto ink=selected?juce::Colour(0xff0e7490):ui::studioColour(0xff415876,0xff86a8c6);
        const bool front=depthOf(normal)>0;
        const double z=front?.46:-.46;
        const double xs[]={-.54,.54,.82,.82,.54,-.54,-.82,-.82};
        const double ys[]={1.,1.,.72,-.72,-1.,-1.,-.72,.72};
        juce::Path face;
        for(int i=0;i<8;++i)
        {
            const int j=(i+1)%8;
            auto a=vertex(xs[i],ys[i],z),b=vertex(xs[j],ys[j],z);
            if(i==0)face.startNewSubPath(a);
            face.lineTo(b);
            const double light=(xs[i]+xs[j])*depthOf(right)+(ys[i]+ys[j])*depthOf(up);
            if(light<=0)continue;
            juce::Path edge;edge.startNewSubPath(a);edge.lineTo(b);
            edge.lineTo(vertex(xs[j],ys[j],-z));edge.lineTo(vertex(xs[i],ys[i],-z));edge.closeSubPath();
            g.setColour(ys[i]+ys[j]>.4?ink.brighter(.56f):ink.darker(.46f));g.fillPath(edge);
            g.strokePath(edge,juce::PathStrokeType(.65f));
        }
        face.closeSubPath();
        g.setGradientFill(juce::ColourGradient(ink.brighter(.32f),vertex(-.6,1,z),ink.darker(.18f),vertex(.5,-1,z),false));
        g.fillPath(face);
        g.setColour(juce::Colours::white.withAlpha(.46f));g.strokePath(face,juce::PathStrokeType(.8f));
        if(front)
        {
            g.setColour(juce::Colours::white.withAlpha(.85f));
            for(double y:{-.32,0.,.32})g.drawLine({vertex(-.48,y,z),vertex(.48,y,z)},1.35f);
        }
        if(depthOf(normal)>-.2)
        {
            juce::Path aim;
            aim.addTriangle(vertex(-.28,0,.56),vertex(.28,0,.56),vertex(0,0,1.15));
            g.setColour(ink);g.fillPath(aim);
        }
        if(selected)
        {
            const auto c=project(centre);
            const auto size=float(unit*sceneScale()/extent)*2.9f;
            g.setColour(ui::signalColour());g.drawRoundedRectangle(juce::Rectangle<float>(size,size).withCentre(c),6.f,1.7f);
        }
    }
};
}
