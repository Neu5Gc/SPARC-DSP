#pragma once

#include <cstddef>
#include <vector>

namespace sparc::listening
{
// Offline, planar samples. All signals and impulse responses must share a rate.
using Signal = std::vector<float>;
using Audio = std::vector<Signal>;

enum class Image { original, surround };
enum class Transport { channels, stereoXtc, binauralXtc };
enum class Output { speakers, headphones };

struct Settings
{
    Image image = Image::original;
    Transport transport = Transport::channels;
    Output output = Output::speakers;
    float centre = .75f;   // Fraction of the coherent middle sent to C.
    float surround = .70f; // Fraction of the lateral residual sent to SL/SR.
    float room = 0;        // Additional early reflections, independent of image.
};

struct Plan
{
    std::size_t sourceChannels, sceneChannels, outputChannels;
    bool needsSceneBrir, needsXtc, needsPlaybackBrir;
};

// One left/right output pair per input in input-major order. For two
// loudspeakers that is FL->L, FL->R, FR->L, FR->R. No implicit diagonal paths.
struct Filters
{
    Audio sceneBrir;    // Virtual scene directions -> ear targets.
    Audio xtc;          // Ear targets -> two loudspeaker feeds, supplied FIRs.
    Audio playbackBrir; // Actual or virtual loudspeaker feeds -> headphone ears.
};

// Throws std::invalid_argument on unsupported combinations. No device changes.
Plan plan(const Settings&, std::size_t sourceChannels);

// Surround order is FL FR C SL SR. A stereo fold with C and corresponding
// surround each at 1/sqrt(2) restores the input before room and rendering.
Audio render(const Audio& source, unsigned sampleRate,
             const Settings& settings, const Filters& filters = {});
}
