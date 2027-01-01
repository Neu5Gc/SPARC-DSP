#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace xtc::avr {
// Stable labels; never infer Windows channel order from the number of lanes.
enum class TrueHdChannel : std::uint32_t { absent,L,R,C,LFE,Ls,Rs,Tfl,Tfr,Tsl,Tsr,Tbl,Tbr,Lsc,Rsc,Lb,Rb,Cb,Tc,Lsd,Rsd,Lw,Rw,Tfc,LFE2 };
struct TrueHdProgramme {
    std::uint16_t formatFlags;std::uint8_t sixAssignment,substreamInfo;
    std::uint16_t eightAssignment;std::uint8_t extendedInfo,substreams;
    std::array<std::uint8_t,4> presentationMasks;
    std::uint8_t controls;std::array<std::uint8_t,3> dialogueNorm,mixLevel;
    std::array<std::uint8_t,2> sourceFormat;std::int8_t heavyDrc,drc;
    std::array<std::uint8_t,3> modifiers;std::uint8_t multiChannel;
    std::array<std::uint8_t,5> reserved;
    bool operator==(const TrueHdProgramme&)const=default;
};
struct TrueHdInfo {
    std::uint32_t version,samples,rate,channels;
    std::uint64_t firstSample,sequence;
    std::uint32_t inputTiming,presentation,duplicate;
    std::uint32_t boundary; // bits: 1 valid branch, 2 segment start, 4 substream change.
    std::array<TrueHdChannel,16> labels;
    TrueHdProgramme programme;
    bool operator==(const TrueHdInfo&)const=default;
};
static_assert(sizeof(TrueHdProgramme)==32&&sizeof(TrueHdInfo)==144);
struct TrueHdBlock {
    TrueHdInfo info{};
    // Signed 24-bit, sample-major, with unused storage zero. No dialnorm/DRC/
    // downmix/user gain applied. This is NOT the audible Frame/Scene contract.
    std::array<std::array<std::int32_t,16>,160> pcm{};
    bool operator==(const TrueHdBlock&)const=default;
};
class TrueHdDecoder {
public:
    static constexpr std::uint32_t highestPresentation=UINT32_MAX;
    using Sink=std::function<void(const TrueHdBlock&)>;
    explicit TrueHdDecoder(Sink,std::uint32_t presentation=highestPresentation);
    ~TrueHdDecoder();
    TrueHdDecoder(const TrueHdDecoder&)=delete;
    TrueHdDecoder& operator=(const TrueHdDecoder&)=delete;
    void push(std::span<const std::uint8_t> completeAccessUnit);
private:
    struct Impl;std::unique_ptr<Impl> impl;
};
}
