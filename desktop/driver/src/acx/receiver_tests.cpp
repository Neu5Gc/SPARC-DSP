// SPDX-License-Identifier: AGPL-3.0-only
#include "test_wave.h"
#include "AvrDecode.h"
#include "MatFixture.h"

int main()
{
    for (bool extended : {false, true})
    {
        Wave wave(0x30c, 8, 192000, 0x63f, extended);
        SparcPacketHeader h{};
        h.magic = SPARC_AVR_MAGIC;
        h.version = SPARC_AVR_VERSION;
        h.header_bytes = sizeof h;
        h.generation = 1;
        h.qpc_frequency = 10000000;
        h.payload_bytes = Mat21Input::bytes / 2;
        check(wave.accept(h.format), "ACX refused MAT 2.1");
        h.format.dma_bytes = Mat21Input::bytes;
        h.format.period_bytes = h.payload_bytes;
        unsigned n = 0;
        xtc::avr::Decoder decoder([&](std::span<const xtc::avr::Frame> frames) {
            for (const auto& frame : frames)
            {
                if (n >= 64 && n < 960)
                    check(frame.mat.dynamicMask == 0x80001 &&
                          frame[12] == .5f && frame[31] == -.25f, "Lost object audio");
                ++n;
            }
        }, []{});
        const auto period = make(Scene::moving);
        decoder.beginInputSegment(h, true, true);
        const std::span<const uint8_t> bytes(period);
        decoder.push(h, bytes.first(h.payload_bytes));
        check(n == 0, "Partial carrier reached playback");
        ++h.sequence;
        h.byte_position = h.payload_bytes;
        h.qpc = h.qpc_frequency / 100;
        decoder.push(h, bytes.last(h.payload_bytes));
        check(n == 960 && decoder.decodedChannels() == 32, "Receiver rejected ACX format");
        decoder.finish();
    }
}
