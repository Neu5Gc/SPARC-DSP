#pragma once
#include "JuceIncludes.h"
#include "Measurements/EtcEnvelope.h"
namespace xtc::spatial
{
// Immutable versioned embedded assets. These identifiers are not file paths.
inline constexpr const char* builtInAnechoicTarget="builtin:dtu-hats-frontal-v1";
inline constexpr const char* builtInBassTarget="builtin:iosr-bass-managed-fc-v1";
inline bool isBuiltInResponseTarget(const juce::String& s)
{return s==builtInAnechoicTarget||s==builtInBassTarget;}
inline bool isMeasuredEtcTarget(const juce::String& s)
{return s==builtInAnechoicTarget||s.endsWithIgnoreCase(".wav")||s.endsWithIgnoreCase(".wave");}
// Worker-only, complete support, strict 48 kHz. Known builtins use memory;
// user WAV/CSV retains the existing portable asset collection contract.
bool loadBassResponseTarget(const juce::String&,int channel,std::vector<float>&,
 juce::String& report,juce::String& error,const std::function<bool()>& cancelled={});
bool resolveEtcResponseTarget(const juce::String&,acoustic::EtcSettings&,
 juce::String& report,juce::String& error,const std::function<bool()>& cancelled={});
// Report the source -> decay -> XTC order without changing measured validity.
void appendDecayOrderReport(const acoustic::EtcSettings&,bool bassEnabled,juce::String& report);
}
