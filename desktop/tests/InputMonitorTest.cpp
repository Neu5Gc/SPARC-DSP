// SPDX-License-Identifier: AGPL-3.0-only
#include "Ui/Routing/InputMeterPanel.h"
#include "Audio/Engine/InputPeakBank.h"
#include <iostream>
#include <limits>
#include <chrono>
#include <thread>
#include <stdexcept>

namespace
{
using namespace xtc;

void require (bool ok, const char* message)
{
    if (! ok) throw std::runtime_error (message);
}

avr::Diagnostics pcm (unsigned mask)
{
    avr::Diagnostics input;
    input.connected = input.receiving = true;
    input.transport = SparcPcm;
    input.channels = (unsigned) std::popcount (mask);
    input.mask = mask;
    input.format.content_rate = 48000;
    return input;
}

RuntimePeakSnapshot sample (float db, std::uint32_t ms = 1000)
{
    RuntimePeakSnapshot result;
    result.hasData = true;
    result.updatedMs = ms;
    result.peakDb = db;
    return result;
}

void channelIdentities()
{
    // Independent WAVE header order: BC precedes the sides on the wire,
    // but the receiver preserves the original eight lanes and appends BC.
    constexpr unsigned bits[]{ 1, 2, 4, 8, 16, 32, 256, 512, 1024 };
    constexpr int lanes[]{ 0, 1, 2, 3, 4, 5, 8, 6, 7 };
    constexpr const char* names[]{ "FL", "FR", "FC", "LFE", "BL", "BR", "BC", "SL", "SR" };
    int cases = 0;
    for (unsigned subset = 1; subset < 511; ++subset)
    {
        unsigned mask = 0;
        for (int i = 0; i < 9; ++i)
            if (subset & (1u << i)) mask |= bits[i];
        const auto format = pcm (mask);
        auto display = describeVirtualInput (format);
        require (display.signals.size() == format.channels, "Receiver channel missing");
        int source = 0;
        for (int i = 0; i < 9; ++i)
        {
            if (!(mask & bits[i])) continue;
            float samples[8]{};
            samples[source++] = 0.5f;
            const auto frame = avr::mapFrame (samples, format.channels, mask);
            display.updateLevels (1000, [&frame] (int lane)
            {
                RuntimePeakMonitor meter;
                RuntimePeakBlock block;
                block.observe (frame[(size_t) lane]);
                meter.publish (block, 0.01, 1000);
                return meter.snapshot();
            });
            require (display.active == 1 && std::abs (display.peak + 6.0206f) < 0.001f, "Wrong meter level");
            for (const auto& signal : display.signals)
                if (signal.level == PlaybackInputPresentation::Level::active)
                    require (signal.slot == lanes[i] && signal.label == names[i], "Mislabelled speaker");
            ++cases;
        }
    }
    require (cases == 2295, "Speaker coverage");
    for (const auto mask : { 0u, 64u, 0x73fu })
        require (describeVirtualInput (pcm (mask)).signals.empty(), "Invented layout");
    auto mismatch = pcm (3);
    ++mismatch.channels;
    require (describeVirtualInput (mismatch).signals.empty(), "Channel count disagrees with mask");
    std::cout << "PCM PASS: 510 masks / " << cases << " isolated lanes\n";
}

void freshness()
{
    auto display = describeVirtualInput (pcm (3));
    auto pair = [&] (RuntimePeakSnapshot l, RuntimePeakSnapshot r)
    {
        display.updateLevels (1000, [&] (int lane) { return lane == 0 ? l : r; });
    };
    pair (sample (-60.0f, 501), sample (-59.0f, 500));
    require (display.active == 1 && display.fresh == 1 && display.expired == 1 && display.peak == -60.f, "Expiry boundary");
    pair (sample (-60.1f), sample (-160.f));
    require (!display.active && display.fresh == 2 && display.peak < -60.f, "Low level mistaken for activity");
    pair (sample (-10.f, 1020), sample (0.f, 1021));
    require (display.expired == 1 && display.peak == -10.f, "Concurrent timestamp");
    pair (sample (std::numeric_limits<float>::quiet_NaN()), sample (std::numeric_limits<float>::infinity()));
    require (!display.active && display.expired == 2 && !display.fresh, "Invalid meter accepted");
    display.updateLevels (3, [] (int) { return sample (-3.f, UINT32_MAX - 6); });
    require (display.active == 2, "Clock wrap");
    pair ({}, {});
    require (!display.fresh && !display.active && !display.expired && display.peak == -160.f, "Stale peak retained");

    auto input = pcm (3);
    input.renderBlocked = true;
    display = describeVirtualInput (input);
    pair (sample (-4.f), sample (-10.f));
    require (display.active == 2 && display.blocked, "Rendering gate hid received inputs");
    input.receiving = false;
    display = describeVirtualInput (input);
    pair (sample (0.f), sample (0.f));
    require (!display.fresh && !display.active && display.pending.isNotEmpty(), "Paused stream still active");
    input.decodeRejected = true;
    require (describeVirtualInput (input).signals.empty(), "Rejected receiver still metered");
    LoopbackCaptureDiagnostics capture;
    capture.running = true;
    capture.capturedFrames = 100;
    capture.sourceChannels = 2;
    for (int state = 0; state < 4; ++state)
    {
        display = {};
        capture.idle = state == 1;
        capture.priming = state == 2;
        capture.running = state != 3;
        describeCapture (display, capture);
        require (display.pending.isEmpty() == (state == 0), "Capture readiness");
    }
    std::cout << "Input freshness / receiver gates PASS\n";
}

PlaybackInputPresentation matInput()
{
    avr::Diagnostics input;
    input.connected = input.receiving = input.mat21Test = true;
    for (auto transport : {SparcDdp, SparcDdpAtmos, SparcMat10})
    {
        input.transport = transport;
        input.channels = transport == SparcMat10 ? 12 : 16;
        const auto objects = describeVirtualInput(input);
        require(objects.pending.isEmpty() && objects.signals.size()==input.channels
                && objects.signals.front().label=="LFE" && objects.signals[1].label=="Obj 1",
                "Decoded object inputs incorrectly marked pending");
        input.channels = 0;
        require(describeVirtualInput(input).signals.empty(), "Object lanes fabricated before sync");
    }
    input.transport = SparcMat21;
    require (describeVirtualInput (input).signals.empty(), "Unsynchronised MAT");
    input.channels = avr::matStaticChannels;
    auto fixed = describeVirtualInput (input);
    require (fixed.signals.size() == 12 && !fixed.dynamicMask, "MAT fixed width");
    for (size_t i = 0; i < fixed.signals.size(); ++i)
        require (fixed.signals[i].slot == (int) i && fixed.signals[i].label == avr::matStaticIds[i], "MAT static identity");
    input.channels = avr::sceneChannels;
    input.dynamicMask = 0x80001;
    auto moving = describeVirtualInput (input);
    require (moving.signals.size() == 12 && moving.slotNames() == "1, 20", "MAT slots confused with input meters");
    input.receiving = false;
    require (!describeVirtualInput (input).dynamicMask, "Paused MAT still reports motion");
    input.receiving = true;
    input.decodeRejected = true;
    require (describeVirtualInput (input).signals.empty() && !describeVirtualInput (input).dynamicMask,
             "Muted MAT still reports activity");
    input.connected = false;
    require (describeVirtualInput (input).signals.empty(), "Disconnected receiver");
    return moving;
}

void inputBoundaries()
{
    avr::PcmQueue queue;
    queue.reset();
    InputPeakBank bank;
    std::vector<avr::Frame> audio (6144);
    for (auto& frame : audio) { frame.pcmChannels = 2; frame[0] = 1.0f; }
    float first[256]{};
    float* samples[]{ first };
    const auto publish = [&] (std::uint64_t epoch, std::uint32_t now)
    {
        bank.publish (samples, 1, 256, 256.0 / 48000, now, epoch);
    };
    const auto read = [&] (int slot) { return bank.snapshot (slot); };
    const auto matches = [&] (std::uint64_t epoch) { return bank.matchesReceiver (epoch); };

    require (queue.push (audio), "PCM queue push");
    const auto old = queue.pull (samples, 1, 256);
    require (old && old == queue.sourceEpoch(), "Missing PCM epoch");
    publish (old, 1000);
    require (read (0).peakDb > -1.f && matches (old), "Missing PCM front");

    queue.discontinuity();
    const auto next = queue.sourceEpoch();
    require (next != old && !matches (next), "Receiver format changed before callback");
    auto mat = matInput();
    mat.sourceEpoch = next;
    mat.updateReceiverLevels (1001, matches, read);
    require (!mat.fresh && mat.pending.isNotEmpty(), "Old front relabelled as LFE");

    auto interrupted = describeVirtualInput (pcm (3));
    interrupted.sourceEpoch = old;
    interrupted.updateReceiverLevels (1002, matches, [&] (int lane)
    {
        const auto value = read (lane);
        bank.clear();
        return value;
    });
    require (!interrupted.fresh && !interrupted.active, "Changed source during meter read");

    for (auto& frame : audio)
    {
        frame = {};
        frame.mat.version = 1;
        frame.mat.staticMask = 0xfff;
        frame.objects = true;
    }
    const std::span<const avr::Frame> bed (audio);
    require (queue.push (bed.first (960)), "MAT preroll push");
    require (!queue.pull (samples, 1, 256), "Preroll presented a live format");
    require (queue.push (bed.subspan (960)), "MAT push");
    require (queue.pull (samples, 1, 256) == next, "MAT epoch not consumed");
    publish (next, 1005);
    require (matches (next) && read (0).peakDb == -160.f, "PCM envelope leaked into MAT");

    // Also exercise a seamless change with no silent callback between epochs.
    std::fill_n (first, 256, 1.f);
    publish (next, 1010);
    std::fill_n (first, 256, 0.f);
    publish (next + 1, 1015);
    require (read (0).peakDb == -160.f && !matches (next), "Same-width epoch retained old peak");
    std::fill_n (first, 256, 1.f);
    publish (0, 1020);
    bank.clear();
    require (!read (0).hasData, "Held source kept active meters");
    std::fill_n (first, 256, 0.f);
    publish (0, 1025);
    require (read (0).peakDb == -160.f && !matches (0), "Meter reset retained a synthetic peak");
    std::cout << "Input epoch / interrupted read / same-width reset / MAT preroll PASS\n";
}

void layouts()
{
    for (int width = 856; width <= 3840; ++width)
        for (int gains = 1; gains <= 4; ++gains)
        {
            const auto layout = ui::InputDockLayout::forWidth (width, gains);
            const int area = width - 24 - (width < 1180 ? 158 : 180) - 12;
            require (layout.stripWidth >= 244 && layout.rows <= 2, "Input strip displaced workbench");
            require ((area - layout.stripWidth) / layout.columns >= 204, "Gain editor overlap");
        }
}

void render (const char* directory)
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto stereo = describeVirtualInput (pcm (3));
    auto rear = describeVirtualInput (pcm (0x3f));
    auto side = describeVirtualInput (pcm (0x60f));
    auto centre = describeVirtualInput (pcm (0x70f));
    auto moving = matInput();
    auto blocked = moving;
    blocked.blocked = true;
    auto paused = pcm (3);
    paused.receiving = false;
    int index = 0;
    for (auto frame : { stereo, rear, side, centre, moving, blocked, describeVirtualInput (paused) })
    {
        frame.updateLevels (1000, [] (int slot)
        {
            constexpr float levels[]{ -6, -12, -3, -65, -160, -33, 0, -5, -24, -160, -36, -16 };
            return sample (levels[slot]);
        });
        ui::InputMeterStrip strip;
        ui::InputMeterPanel panel;
        strip.showInput (frame);
        panel.showInput (frame);
        require (strip.getDescription() == panel.getDescription() && strip.getDescription().isNotEmpty(),
                 "Summary and detail disagree");
        for (int width : { 860, 1280 })
        {
            const int column = width - (width < 1180 ? 260 : 320);
            strip.setSize (ui::InputDockLayout::forWidth (width, width < 1180 ? 4 : 1).stripWidth, 52);
            panel.setSize (column, panel.preferredHeight);
            juce::Image image (juce::Image::RGB, column, panel.getHeight() + 60, true, juce::SoftwareImageType());
            {
                juce::Graphics g (image);
                g.fillAll (ui::cardColour());
                strip.paintEntireComponent (g, false);
                g.setOrigin (0, 60);
                panel.paintEntireComponent (g, false);
            }
            // Valid dimensions alone can pass even when a deferred drawing
            // backend has not committed any pixels.
            const auto painted = [&image] (juce::Rectangle<int> area)
            {
                int ink = 0, paper = 0;
                for (int y = area.getY(); y < area.getBottom(); y += 2)
                    for (int x = 0; x < area.getWidth(); x += 2)
                    {
                        const auto brightness = image.getPixelAt (x, y).getBrightness();
                        ink += brightness < .75f;
                        paper += brightness > .9f;
                    }
                return ink > 20 && paper > 100;
            };
            require (painted (strip.getLocalBounds()), "Blank summary");
            require (painted (panel.getLocalBounds().translated (0, 60)), "Blank panel");
            if (directory != nullptr)
            {
                const auto root = juce::File (juce::String::fromUTF8 (directory));
                const auto file = root.getChildFile ("input-" + juce::String (index) + "-" + juce::String (width) + ".png");
                require (root.isDirectory() && !file.exists(), "Use an empty review directory");
                juce::FileOutputStream stream (file);
                require (stream.openedOk() && juce::PNGImageFormat().writeImageToStream (image, stream), "PNG write");
            }
        }
        ++index;
    }
    std::cout << "MAT metadata / layout / " << index * 2 << " offscreen input views PASS\n";
}
}

void checkInputMonitor (const char* directory)
{
    channelIdentities();
    freshness();
    inputBoundaries();
    layouts();
    render (directory);
}

// Opt-in duration test. The writer changes receiver identity before it
// publishes the next audio block, just like an asynchronous format switch.
// Even epochs have silent MAT beds. Odd epochs have a PCM left signal.
void exerciseInputMonitor (int seconds)
{
    using namespace std::chrono;
    using Clock = steady_clock;
    require (seconds > 0 && seconds <= 1800, "Duration must be 1..1800 seconds");
    juce::ScopedJuceInitialiser_GUI gui;
    xtc::InputPeakBank bank;
    xtc::ui::InputMeterStrip strip;
    xtc::ui::InputMeterPanel panel;
    auto left = describeVirtualInput (pcm (3));
    auto bed = matInput();
    juce::Image image (juce::Image::RGB, 960, 320, true, juce::SoftwareImageType());
    std::atomic<std::uint64_t> announced { 0 };
    const auto start = Clock::now(), deadline = start + std::chrono::seconds (seconds);
    int reads = 0, waiting = 0, frames = 0, failures = 0, loud = 0, silent = 0;
    double longest = 0;
    std::thread producer ([&]
    {
        float zero[480]{}, tone[480];
        std::fill_n (tone, 480, .5f);
        const float* samples[12];
        std::fill_n (samples, 12, zero);
        for (unsigned n = 0; Clock::now() < deadline; ++n)
        {
            const auto epoch = 1 + n / 23;
            announced.store (epoch, std::memory_order_release);
            samples[0] = (epoch & 1) ? tone : zero;
            if (n % 46 == 0) bank.clear();
            else bank.publish (samples, 12, 480, .01, juce::Time::getMillisecondCounter(), epoch);
            std::this_thread::sleep_for (milliseconds (10));
        }
    });
    struct Join { std::thread& t; ~Join() { t.join(); } } join { producer };
    auto next = start;
    while (Clock::now() < deadline)
    {
        const auto epoch = announced.load (std::memory_order_acquire);
        auto state = (epoch & 1) ? left : bed;
        state.sourceEpoch = epoch;
        state.updateReceiverLevels (juce::Time::getMillisecondCounter(),
            [&] (auto key) { return bank.matchesReceiver (key); },
            [&] (int slot) { return bank.snapshot (slot); });
        ++reads;
        if (!state.fresh) ++waiting;
        else if (epoch & 1)
        {
            ++loud;
            failures += state.active != 1 || state.signals[0].level != xtc::PlaybackInputPresentation::Level::active;
        }
        else
        {
            ++silent;
            failures += state.active != 0 || state.peak != -160.f;
        }
        if (Clock::now() >= next)
        {
            const auto before = Clock::now();
            strip.setSize (frames % 2 ? 244 : 520, 52);
            panel.setSize (frames % 2 ? 600 : 960, panel.preferredHeight);
            strip.showInput (state);
            panel.showInput (state);
            {
                juce::Graphics g (image);
                strip.paintEntireComponent (g, false);
                g.setOrigin (0, 60);
                panel.paintEntireComponent (g, false);
            }
            const double ms = duration<double, std::milli> (Clock::now() - before).count();
            if (frames > 1) longest = std::max (longest, ms);
            if (++frames % 240 == 0)
                std::cout << frames << " frames, " << reads << " reads, " << failures << " mismatches" << std::endl;
            next += milliseconds (250);
        }
        std::this_thread::sleep_for (milliseconds (3));
    }
    std::cout << "seconds=" << seconds << " reads=" << reads << " PCM=" << loud << " MAT=" << silent
              << " pending=" << waiting << " mismatches=" << failures << " frames=" << frames
              << " warm_render_max_ms=" << longest << std::endl;
    require (loud && silent && !failures, "Wrong live channel during format switch");
}
