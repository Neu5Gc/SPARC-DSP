// SPDX-License-Identifier: AGPL-3.0-only
#include "VirtualAvr/AvrDecode.h"
#ifndef _WIN32
#include "VirtualAvr/VirtualAvrInput.h"
#endif
#include "MatFixture.h"
#include "JuceIncludes.h"
#include "HeadTracking/PackagedTrackingRuntime.h"
#include "Ui/Settings/ReleaseCheck.h"
#include <cstring>
#include <iostream>
#include <limits>
#include <cstdio>
#include <stdexcept>

namespace avr = xtc::avr;

static SparcPacketHeader packet(unsigned size = Mat21Input::bytes)
{
    SparcPacketHeader h{};
    h.magic = SPARC_AVR_MAGIC;
    h.version = SPARC_AVR_VERSION;
    h.header_bytes = sizeof h;
    h.generation = 1;
    h.qpc_frequency = 10000000;
    h.payload_bytes = size;
    auto& f = h.format;
    f.transport = SparcMat21;
    f.carrier_rate = 192000;
    f.content_rate = 48000;
    f.channels = 8;
    f.bits = f.valid_bits = 16;
    f.block_align = 16;
    f.channel_mask = 0x63f;
    f.dma_bytes = 61440;
    f.period_bytes = 30720;
    f.subformat = {0x30c,0x0cea,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
    const std::uint8_t wave[]{0xfe,0xff,8,0,0,0xee,2,0,0,0xe0,0x2e,0,
                              16,0,16,0,22,0,16,0,0x3f,6,0,0};
    f.wave_bytes = 40;
    std::memcpy(f.wave, wave, sizeof wave);
    std::memcpy(f.wave + 24, &f.subformat, sizeof f.subformat);
    return h;
}

static void advance(SparcPacketHeader& h)
{
    ++h.sequence;
    h.byte_position += h.payload_bytes;
    h.qpc += h.qpc_frequency * h.payload_bytes / 3072000;
}

static void checkPacketErrors()
{
    auto h = packet(16);
    auto& f = h.format;
    f.wave_bytes = 52;
    f.wave[16] = 34;
    std::memcpy(f.wave + 40, &f.content_rate, 4);
    const auto valid = [&] { return avr::validatePacket(h, sizeof h + h.payload_bytes); };
    for (unsigned count : {0u, 1u, 32u, 33u})
    {
        std::memcpy(f.wave + 44, &count, 4);
        check(valid() == (count >= 1 && count <= 32), "MAT extended channel count");
    }
    f.wave[44] = 8;
    f.content_rate = 0;
    std::memcpy(f.wave + 40, &f.content_rate, 4);
    check(!valid(), "Missing MAT extension rate");

    f.transport = SparcPcm;
    f.carrier_rate = f.content_rate = 48000;
    f.channels = 2;
    f.channel_mask = 3;
    f.block_align = 8;
    f.bits = f.valid_bits = 32;
    f.subformat.data1 = 3;
    f.subformat.data2 = 0;
    const std::uint8_t wave[]{0xfe,0xff,2,0,0x80,0xbb,0,0,0,0xdc,5,0,
                              8,0,32,0,34,0,32,0,3,0,0,0};
    std::memcpy(f.wave, wave, sizeof wave);
    std::memcpy(f.wave + 24, &f.subformat, sizeof f.subformat);
    std::memcpy(f.wave + 40, &f.content_rate, 4);
    check(!valid(), "PCM accepted an IEC extension");
    f.wave[16] = 22;
    f.wave_bytes = 40;
    check(valid(), "Invalid stereo packet");

    unsigned received = 0;
    avr::Decoder decoder([&](std::span<const avr::Frame> frames) { received += unsigned(frames.size()); });
    float samples[]{.5f, -.5f, 0.f, std::numeric_limits<float>::quiet_NaN()};
    const std::span<const std::uint8_t> data(reinterpret_cast<const std::uint8_t*>(samples), sizeof samples);
    try { decoder.push(h, data); check(false, "Non-finite PCM accepted"); }
    catch (const std::runtime_error&) {}
    check(!received && !decoder.decodedChannels() && !decoder.decodedMask(), "Rejected PCM retained state");
    samples[3] = 1.f;
    decoder.push(h, data);
    check(received == 2 && decoder.decodedChannels() == 2 && decoder.decodedMask() == 3
          && !decoder.discontinuities(), "Rejected PCM advanced continuity");
#ifndef _WIN32
    // Exercise the start gate only where the device backend cannot run.
    avr::VirtualAvrInput input;
    input.start(std::numeric_limits<double>::quiet_NaN());
    input.stop();
    check(input.diagnostics().message.find("48000") != std::string::npos, "NaN rate started receiver");
#endif
}

void checkInputMonitor (const char* directory);
void exerciseInputMonitor (int seconds);
void checkRender(const std::vector<avr::Frame>&);

void checkNativeMimo (const char*);
void checkPublicXtc();
void checkBinauralBrir();
void checkTrackerInstall (const juce::File&);

void checkListeningRoom(const char* directory);

int main(int argc, char** argv) try
{
    if ((argc == 2 || argc == 3) && std::strcmp(argv[1], "--listening-room") == 0)
    {
        checkListeningRoom(argc == 3 ? argv[2] : nullptr);
        return 0;
    }
    if ((argc == 2 || argc == 3) && std::strcmp(argv[1], "--input-monitor") == 0)
    {
        checkInputMonitor (argc == 3 ? argv[2] : nullptr);
        return 0;
    }
    if (argc == 3 && std::strcmp(argv[1], "--input-monitor-soak") == 0)
    {
        exerciseInputMonitor (std::stoi (argv[2]));
        return 0;
    }
    // Opt-in developer check. No camera, helper process or persistent install.
    if (argc == 2 && std::strcmp(argv[1], "--check-online") == 0)
    {
        const auto releases = xtc::releases::query();
        std::cout << juce::JSON::toString (releases, true) << std::endl;
        if (releases["tag"].toString().isEmpty()) return 2;
        const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
            .getChildFile ("sparc-online-" + juce::Uuid().toString());
        if (folder.exists() || folder.createDirectory().failed()) return 3;
        struct Cleanup { juce::File path; ~Cleanup() { path.deleteRecursively(); } } cleanup {folder};
        auto installed = xtc::head_tracking::installer::install (folder.getChildFile ("tracker"), [] {return false;},
            [] (int p) { if (p % 20 == 0) std::cout << p << std::endl; });
        if (installed.failed()) throw std::runtime_error (installed.getErrorMessage().toStdString());
        puts ("Online tracker verification PASS");
        return 0;
    }
    if (argc >= 2 && std::strcmp(argv[1], "--tracker") == 0)
    {
        checkTrackerInstall (argc > 2 ? juce::File (juce::String::fromUTF8 (argv[2])) : juce::File{});
        puts ("Tracker installer PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--binaural-brir") == 0) { checkBinauralBrir(); return 0; }
    if ((argc == 2 || argc == 3) && std::strcmp(argv[1], "--native-mimo") == 0)
    {
        checkNativeMimo (argc == 3 ? argv[2] : nullptr);
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--xtc") == 0) { checkPublicXtc(); return 0; }
    checkPacketErrors();
    std::vector<avr::Frame> pcm;
    unsigned epochs = 0;
    avr::Decoder dec([&](std::span<const avr::Frame> data) {
        pcm.insert(pcm.end(), data.begin(), data.end());
    }, [&]{ ++epochs; });
    const auto reject = [&](const SparcPacketHeader& h, const Bytes& data, const char* why) {
        const auto before = pcm.size();
        try { dec.push(h, data); }
        catch (const std::runtime_error&)
        {
            dec.finish();
            check(pcm.size() == before && !dec.decodedChannels() && !dec.decodedDynamicMask() && !dec.pendingCarrierBytes(),
                  "Rejected packet leaked audio or retained decoder state");
            return;
        }
        check(false, why);
    };
    const auto bed = make(Scene::bed);
    const auto moving = make(Scene::moving);
    auto h = packet();
    check(avr::validatePacket(h, sizeof h + bed.size()), "Invalid test packet");
    reject(h, bed, "MAT enabled by default");
    dec.beginInputSegment(h, false, true);
    reject(h, moving, "Object permission bypassed MAT switch");
    dec.beginInputSegment(h, true);
    reject(h, moving, "Fixed mode accepted dynamic objects");
    dec.beginInputSegment(h, true);
    dec.push(h, bed);
    check(pcm.size() == 960 && dec.decodedChannels() == 12 && !dec.decodedDynamicMask(), "7.1.4 period length or width");
    dec.finish();
    check(pcm.size() == 1088, "Missing LFE filter tail");
    for (const auto& frame : pcm)
        check(avr::validMatFrame(frame) && frame.mat.version == 1 &&
              frame.mat.staticMask == 0xfff && !frame.mat.dynamicMask, "Invalid static metadata");
    // The LFE fractional phases can ring before the peak. Its integer phase
    // must align exactly with the other eleven lanes.
    for (unsigned k = 0; k < 12; ++k)
    {
        const unsigned lane = k == 3 ? 0 : k < 3 ? k + 1 : k;
        for (unsigned i = 0; i < 64; i += lane ? 1 : 4)
            check(pcm[i][lane] == 0, "Early static lane");
        check(pcm[64][lane] == float(k + 1) / 32, "Wrong lane, alignment or gain");
        check(pcm[64 + (lane ? 959 : 956)][lane] == -1, "Truncated final sample");
    }

    pcm.clear();
    h = packet(30720);
    dec.beginInputSegment(h, true, true);
    const std::span<const std::uint8_t> data(moving);
    dec.push(h, data.first(30720));
    check(pcm.empty() && dec.pendingCarrierBytes() == 30720 && !dec.decodedDynamicMask(), "Premature partial period");
    advance(h);
    dec.push(h, data.last(30720));
    check(pcm.size() == 960 && dec.decodedChannels() == 32, "Dynamic period length or width");
    check(dec.decodedDynamicMask() == 0x80001u, "Expected slots 1 and 20");
    dec.finish();
    check(!dec.decodedDynamicMask(), "Object telemetry survived finish");
    check(pcm.size() == 1088, "Missing object tail");
    for (unsigned i = 0; i < pcm.size(); ++i)
    {
        const auto& frame = pcm[i];
        const bool active = i >= 64 && i < 1024;
        check(avr::validMatFrame(frame) && frame.mat.staticMask == 0xfff &&
              frame.mat.dynamicMask == (active ? 0x80001u : 0u), "Object timeline");
        check(frame[12] == (active ? .5f : 0.f) && frame[31] == (active ? -.25f : 0.f),
              "Object audio collapsed, misplaced or delayed");
        if (active)
            check(frame.points[31] == avr::ObjectPoint{0,1,1,1}, "Last slot position");
    }
    check(pcm[64].points[12].x == 0 && pcm[543].points[12].x == 0 &&
          pcm[783].points[12].x == .5f && pcm[1023].points[12].x == 1,
          "Object ramp not sample-aligned");
    checkRender(pcm);

    pcm.clear();
    h = packet();
    reject(h, moving, "MAT permission survived finish");
    dec.beginInputSegment(h, true, true);
    auto protectedHeader = h;
    protectedHeader.flags = SparcProtected;
    reject(protectedHeader, moving, "Protected packet accepted");
    dec.beginInputSegment(h, true, true);
    dec.push(h, make(Scene::all));
    check(pcm.size() == 960 && pcm[64].mat.dynamicMask == 0xfffff && dec.decodedDynamicMask() == 0xfffff, "Missing object slots");
    for (unsigned i = 12; i < 32; ++i)
        check(pcm[64][i] == 1.f / 32, "Incorrect object level");
    advance(h);
    auto bad = moving;
    bad[57000] ^= 1;
    const auto before = epochs;
    reject(h, bad, "Corrupt second block accepted after lock");
    check(epochs == before + 1, "Corruption did not retire epoch");
    reject(h, moving, "Corruption failed to disarm receiver");
    dec.beginInputSegment(h, true, true);
    dec.push(h, bed);
    advance(h);
    reject(h, make(Scene::badPosition), "Invalid position accepted after lock");
    dec.beginInputSegment(h, true, true);
    dec.push(h, moving);
    advance(h);
    ++h.sequence;
    reject(h, moving, "Missing packet ignored");
    check(dec.discontinuities() == 1, "Loss count");

    const float surround[6]{0,0,0,0,.5f,-.25f};
    const auto rear = avr::mapFrame(surround, 6, 0x3f);
    const auto side = avr::mapFrame(surround, 6, 0x60f);
    check(rear[4] == .5f && rear[5] == -.25f && !rear[6] && !rear[7], "5.1 rear mapping");
    check(side[6] == .5f && side[7] == -.25f && !side[4] && !side[5], "5.1 side mapping");
}
catch (const std::exception& error)
{
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
