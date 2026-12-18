#pragma once
namespace xtc::ui::spatial_tabs
{
inline constexpr int renderer = 0, upmix = renderer, spatializer = renderer, process = renderer,
    analysis = 1, headTracking = 2, measurements = 3;
// Persist page identities: legacy Process0, Analysis1, Measurements2,
// HeadTracking3. Upmix gets a new identity4; old selections retain meaning.
constexpr int storedIndex(int visual) noexcept
{ return visual==renderer?4:visual==analysis?1:visual==measurements?2:3; }
constexpr int visualIndex(int stored) noexcept
{ return stored==0||stored==4||stored==5||stored==6?renderer:stored==1?analysis:stored==2?measurements:headTracking; }
}
