#pragma once
#include "JuceIncludes.h"
#include <juce_cryptography/juce_cryptography.h>
#include <set>

namespace xtc::head_tracking
{
// Blocking worker/control path only. Never called by paint, tab activation or
// audio/pose callbacks. Installation remains private to the executable folder.
inline bool verifyPackagedTrackingRuntime(const juce::File& root,juce::String& error)
{
    const auto fail=[&](const juce::String& detail){error="Built-in camera tracking files are incomplete or changed: "+detail
        +". Re-extract the complete SPARC DSP folder, including HeadTracking.";return false;};
    const auto manifestFile=root.getChildFile("manifest.json");
    if(root.getChildFile("PACKAGE_INCOMPLETE.txt").exists()||!manifestFile.existsAsFile()||manifestFile.getSize()>1024*1024)
        return fail("runtime manifest");
    const auto manifest=juce::JSON::parse(manifestFile.loadFileAsString());
    const auto* entries=manifest["files"].getArray();
    if((int)manifest["formatVersion"]!=1||manifest["archiveSha256"].toString()!=
        "ba399fc50ce0da25e66ee669e212162551e30ae6c3bdb3806bb6f5e0e82b519e"||!entries||entries->size()<20||entries->size()>1024)
        return fail("runtime manifest format");
    std::set<juce::String> seen;bool licenses=false;juce::int64 total=0;
    for(const auto& entry:*entries)
    {
        const auto path=entry["path"].toString();const auto hash=entry["sha256"].toString();
        const auto bytes=(juce::int64)entry["bytes"];
        if(path.isEmpty()||path.contains("..")||path.containsChar('\\')||juce::File::isAbsolutePath(path)
            ||!seen.insert(path.toLowerCase()).second||hash.length()!=64||!hash.containsOnly("0123456789abcdef")
            ||bytes<0||bytes>256ll*1024*1024||(total+=bytes)>1024ll*1024*1024)return fail("invalid file entry");
        const auto file=root.getChildFile(path);
        if(!file.isAChildOf(root)||!file.existsAsFile()||file.getSize()!=bytes)return fail(path);
        juce::FileInputStream stream(file);
        if(!stream.openedOk()||juce::SHA256(stream,bytes).toHexString()!=hash)return fail(path);
        licenses=licenses||path.startsWith("Licenses/");
    }
    for(const auto* required:{"Binary/facetracker.exe","Binary/python37.dll","Binary/base_library.zip",
        "Binary/dshowcapture_x64.dll","models/lm_model0_opt.onnx","models/lm_model2_opt.onnx",
        "models/lm_model3_opt.onnx","models/mnv3_detection_opt.onnx","LICENSE"})
        if(!seen.count(juce::String(required).toLowerCase()))return fail(required);
    if(!licenses)return fail("third-party license notices");
    error.clear();return true;
}
}
