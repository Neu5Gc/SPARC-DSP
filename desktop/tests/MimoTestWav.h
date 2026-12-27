#pragma once
#include "JuceIncludes.h"
#include <stdexcept>

namespace xtc::test
{
// Float32, interleaved stereo at the physical matrix sample rate.
inline void writeMimoWav(const juce::AudioBuffer<float>& audio, const char* name)
{
    juce::MemoryOutputStream wav;
    const int bytes=audio.getNumSamples()*8;
    wav.write("RIFF",4); wav.writeInt(36+bytes); wav.write("WAVEfmt ",8); wav.writeInt(16);
    wav.writeShort(3); wav.writeShort(2); wav.writeInt(48000); wav.writeInt(48000*8);
    wav.writeShort(8); wav.writeShort(32); wav.write("data",4); wav.writeInt(bytes);
    for (int i=0;i<audio.getNumSamples();++i)
        for (int c=0;c<2;++c) wav.writeFloat(audio.getSample(c,i));
    if (!juce::File::getCurrentWorkingDirectory().getChildFile(name)
        .replaceWithData(wav.getData(),wav.getDataSize()))
        throw std::runtime_error("Cannot export guardrail fixture");
}
}
