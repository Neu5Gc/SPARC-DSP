// SPARC Virtual AVR IPC v1. Fixed-width, pointer-free, little endian, x64 ABI.
#pragma once
#ifdef _KERNEL_MODE
typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;
typedef unsigned __int64 uint64_t;
#else
#include <stdint.h>
#endif
#define SPARC_AVR_VERSION 1u
#define SPARC_AVR_MAGIC 0x52564153u
#define SPARC_AVR_PAYLOAD 65536u
#define SPARC_AVR_SLOTS 64u
#define SPARC_AVR_DMA_LIMIT 1048576u
#define SPARC_AVR_DEVICE L"\\\\.\\SPARCAVR"
// FILE_DEVICE_UNKNOWN, METHOD_BUFFERED, FILE_READ_DATA. No user pointers.
#define SPARC_AVR_IOCTL_STATUS 0x00226000u
#define SPARC_AVR_IOCTL_READ   0x00226004u
// Append-only values: existing v1 PCM/MAT20/MAT21 captures keep their meaning.
enum SparcTransport : uint32_t { SparcUnknown, SparcPcm, SparcMat20, SparcMat21, SparcMat10, SparcDdp, SparcDdpAtmos, SparcAc3 };
enum SparcFlags : uint32_t {
    SparcDiscontinuity = 1, SparcOverrun = 2, SparcUnderrun = 4,
    SparcClockGap = 8, SparcProtected = 16,
    // Additive v1 loss reasons, always accompanied by SparcOverrun.
    SparcControlContention = 32, SparcQueueFull = 64
};
#pragma pack(push, 8)
struct SparcGuid { uint32_t data1; uint16_t data2, data3; uint8_t data4[8]; };
struct SparcFormat {
    uint32_t transport, carrier_rate, content_rate; // content_rate 0 = unknown
    uint32_t channels, bits, valid_bits, block_align, channel_mask;
    uint32_t dma_bytes, period_bytes;
    SparcGuid subformat; // actual accepted WAVEFORMATEXTENSIBLE.SubFormat
    uint32_t wave_bytes, reserved;
    uint8_t wave[64]; // exact accepted WAVEFORMATEX including IEC61937 extension
};
struct SparcPacketHeader {
    uint32_t magic, version, header_bytes, payload_bytes;
    uint64_t generation, sequence, byte_position;
    uint64_t qpc, qpc_frequency; // QPC at end of consumed interval
    uint64_t dropped_packets, dropped_bytes;
    uint32_t flags, reserved;
    SparcFormat format;
};
struct SparcPacket { SparcPacketHeader header; uint8_t payload[SPARC_AVR_PAYLOAD]; };
struct SparcStatus {
    uint32_t magic, version, struct_bytes, active;
    uint64_t generation, next_sequence, dropped_packets, dropped_bytes;
    uint64_t underruns, clock_gaps;
    uint32_t queued_packets, capacity_packets, protected_content;
    uint32_t loss_flags; // v1 reserved word: cause bits since generation start;
                         // 0 on older drivers means cause unavailable, not no loss.
    SparcFormat format;
};
#pragma pack(pop)
static_assert(sizeof(SparcGuid) == 16, "GUID ABI");
static_assert(sizeof(SparcFormat) == 128, "format ABI");
static_assert(sizeof(SparcPacketHeader) == 208, "packet ABI");
static_assert(sizeof(SparcStatus) == 208, "status ABI");
