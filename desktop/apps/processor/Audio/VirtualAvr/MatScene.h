#pragma once
#include <array>
#include <cstdint>

namespace xtc::avr {
// Decoded-source contract, NOT a MAT wire parser or a claim about wire slot order.
// A future verified payload decoder must explicitly bind its sources to these IDs.
// HDMI Spatial Sound supports 12 static (7.1.4) + 20 dynamic sources.
inline constexpr unsigned matStaticChannels=12,matDynamicChannels=20,sceneChannels=32;
inline constexpr std::array<const char*,matStaticChannels> matStaticIds{
    "LFE","FL","FR","FC","SL","SR","BL","BR","TFL","TFR","TBL","TBR"};
struct MatSceneMetadata {
    std::uint32_t dynamicMask=0;
    std::uint16_t staticMask=0;
    std::uint8_t version=0,reserved=0;
    bool operator==(const MatSceneMetadata&)const=default;
};
inline bool validMatScene(const MatSceneMetadata& m)noexcept {
    if(!m.version)return m==MatSceneMetadata{};
    return m.version==1&&!m.reserved&&m.staticMask<0x1000&&m.dynamicMask<0x100000;
}
inline bool activeMatSource(const MatSceneMetadata& m,unsigned source)noexcept {
    return source<matStaticChannels?bool(m.staticMask&(1u<<source)):
        source<sceneChannels&&bool(m.dynamicMask&(1u<<(source-matStaticChannels)));
}
}
