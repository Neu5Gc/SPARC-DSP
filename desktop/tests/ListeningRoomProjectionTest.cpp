// SPDX-License-Identifier: AGPL-3.0-only
#include "Ui/Spatial/ListeningRoomProjection.h"
#include <cstdio>
#include <stdexcept>

namespace
{
using Room = xtc::spatial::ListeningRoomProjection;
using Pixel = juce::Point<float>;

void require(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

// Capture the actual filled geometry before raster rounding, including both ears.
struct Recorder : juce::LowLevelGraphicsSoftwareRenderer
{
    using LowLevelGraphicsSoftwareRenderer::LowLevelGraphicsSoftwareRenderer;
    std::vector<Pixel> vertices;

    void fillPath(const juce::Path& path, const juce::AffineTransform& transform) override
    {
        juce::Path::Iterator it(path);
        while (it.next())
            if (it.elementType == juce::Path::Iterator::startNewSubPath
                || it.elementType == juce::Path::Iterator::lineTo)
                vertices.push_back(Pixel(it.x1,it.y1).transformedBy(transform));
        LowLevelGraphicsSoftwareRenderer::fillPath(path,transform);
    }
};

std::vector<Pixel> listenerVertices(const Room& room)
{
    juce::Image image(juce::Image::ARGB,800,800,true,juce::SoftwareImageType{});
    Recorder recorder(image);
    juce::Graphics g(recorder);
    room.drawListener(g);
    const auto origin = room.project(Room::listenerCentre);
    require(image.getPixelAt(400,400).getAlpha() > 0, "No head at ear height");
    const auto contains = [&](Pixel p) {
        return std::any_of(recorder.vertices.begin(),recorder.vertices.end(),
                           [p](Pixel v){ return v.getDistanceFrom(p) < .001f; });
    };
    require(contains(room.project(room.gazeTip())), "Missing projected gaze tip");
    // Each visible box has a corner on the camera-facing side of all three axes.
    const auto checkCorner = [&](Room::Position centre, Room::Position halfSize) {
        const auto offset = [&](Room::Position axis, double size) {
            return (room.depthOf(axis)>0 ? size : -size)*room.extent;
        };
        require(contains(room.project({centre.x+offset({1,0,0},halfSize.x),
                                       centre.y+offset({0,1,0},halfSize.y),
                                       centre.z+offset({0,0,1},halfSize.z)})), "Misplaced head or ear");
    };
    checkCorner(Room::listenerCentre,{.084,.105,.094});
    for (int side : {-1,1}) checkCorner(room.ear(side),{.018,.046,.031});
    for (auto& v : recorder.vertices) v -= origin;
    return recorder.vertices;
}

float checkDirection(const Room& room)
{
    const auto origin = room.project(Room::listenerCentre);
    const auto speaker = [&](double az) { return Room::fromPose(az,0.,room.extent); };
    for (double az : {30.,-30.,110.,-110.})
        require(speaker(az).y == Room::listenerCentre.y && speaker(az).y == room.ear(-1).y
                && speaker(az).y == room.ear(1).y, "Listener off speaker plane");
    const auto mid = (room.project(speaker(30.))+room.project(speaker(-30.)))*.5f;
    const auto expected = (mid-origin)*float(.42/std::cos(juce::degreesToRadians(30.)));
    const auto error = (room.project(room.gazeTip())-origin).getDistanceFrom(expected);
    require(error < .001f, "Gaze not aligned to FL/FR midpoint");
    return error;
}

void snapshot(const Room& room, const char* directory, const char* name)
{
    juce::Image image(juce::Image::RGB,800,800,true,juce::SoftwareImageType{});
    {
        juce::Graphics g(image);
        g.fillAll(juce::Colours::white);
        room.draw(g);
        for (double az : {30.,-30.,110.,-110.})
        {
            const auto position = Room::fromPose(az,0.,room.extent);
            room.drawDrop(g,position,false);
            room.drawSpeaker(g,position,az,0.,false);
        }
        room.drawListener(g);
    }
    require(image.getPixelAt(400,400) != juce::Colours::black, "Empty room snapshot");
    juce::MemoryOutputStream png;
    require(juce::PNGImageFormat().writeImageToStream(image,png), "PNG encode failed");
    require(juce::File(directory).getChildFile(juce::String(name)+".png")
                .replaceWithData(png.getData(),png.getDataSize()), "PNG write failed");
}
}

void checkListeningRoom(const char* directory)
{
    Room::Trail trail;
    xtc::spatial::LiveSources frame;
    for(int i=0;i<16;++i)
    {
        frame.set(31,i*5.,15.,2.,32.,128,true);
        trail.advance(frame.slots[31]);
    }
    require(trail.count==10&&trail.object&&trail.level>.7f,"Bounded RMS object history");
    require(trail.history[0].x<trail.history[9].x,"Motion in world coordinates");
    Room display;
    display.bounds={0,0,600,600};
    display.extent=2.;
    juce::Image overlay(juce::Image::ARGB,600,600,true,juce::SoftwareImageType{});
    juce::Graphics graphics(overlay);
    display.drawTrail(graphics,trail);
    auto marker=display.project(trail.history[0]).roundToInt();
    require(overlay.getPixelAt(marker.x,marker.y).getAlpha()>0,"Missing live dot");
    for(int i=0;i<11;++i)trail.advance({});
    require(!trail.count&&trail.opacity==0,"Stale source must fade");
    Room room;
    room.bounds = {0,0,800,800};
    room.extent = 2.4;
    room.halfRoomHeight = .68;
    const auto quarter = juce::MathConstants<double>::halfPi;
    struct View { const char* name; double yaw, pitch; };
    for (auto view : {View{"Top",0.,quarter}, View{"Side",quarter,0.},
                      View{"Iso",Room::initialYaw,Room::initialPitch}, View{"Front",0.,0.}})
    {
        room.yaw = view.yaw;
        room.pitch = view.pitch;
        room.zoom = 1.;
        if (directory) snapshot(room,directory,view.name);
        const auto reference = listenerVertices(room);
        float maxZoomError = 0, maxDirectionError = 0;
        for (double zoom : {.5,1.,2.})
        {
            room.zoom = zoom;
            maxDirectionError = std::max(maxDirectionError,checkDirection(room));
            const auto actual = listenerVertices(room);
            require(actual.size()==reference.size(), "Zoom changed listener topology");
            for (size_t i=0;i<actual.size();++i)
                maxZoomError = std::max(maxZoomError,actual[i].getDistanceFrom(reference[i]*float(zoom)));
        }
        std::printf("%s: height delta 0, gaze %.7f px, zoom %.7f px\n",view.name,maxDirectionError,maxZoomError);
        require(maxZoomError < .001f, "Listener vertices do not scale with room zoom");
    }
    for (int yaw=0;yaw<360;yaw+=5)
        for (int pitch=-90;pitch<=90;pitch+=5)
        {
            room.yaw = juce::degreesToRadians(double(yaw));
            room.pitch = juce::degreesToRadians(double(pitch));
            checkDirection(room);
        }
}
