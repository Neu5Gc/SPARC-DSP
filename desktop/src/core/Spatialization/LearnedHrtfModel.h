#pragma once
#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace xtc::spatial {
class SphericalHrtfBank;
/** Prepared personal phase9 model. File I/O, cache preparation, FFT and neural
    evaluation are control/worker operations, NEVER audio-callback operations.
    Immutable after loading; concurrent queries use independent scratch. No
    runtime Python/Torch, fitting, gain normalization, cropping or policy fallback.
*/
class LearnedHrtfModel final {
public:
    struct Metadata {
        int sampleRate=48000,anchorLength=2048,referenceSample=512,synthesisFft=0;
        int rawSampleRate=0,rawLength=0,anchors=0;
        std::string provenanceJson; // includes source hashes, original licences
        std::string artifactSha256;
    };
    struct Response {
        std::array<std::vector<float>,2> ears;
        std::vector<double> targetLogMagnitude; // L1025 then R1025, dB
        double predictedItdSamples=0,renderedItdSamples=0,nearestMeasuredDegrees=0,edgeEnergyRatio=0;
        bool measuredAnchor=false;
        std::string error;
        explicit operator bool()const noexcept{return error.empty()&&!ears[0].empty();}
    };
    struct Load {std::shared_ptr<const LearnedHrtfModel> model;std::string error;explicit operator bool()const noexcept{return model!=nullptr;}};
    static Load load(const std::string& path);
    static Load loadBytes(const void* bytes,std::size_t size);
    static std::shared_ptr<const LearnedHrtfModel> load(const std::string& path,std::string& error)
    {auto result=load(path);error=result.error;return result.model;}
    bool save(const std::string& path,std::string& error)const;
    const std::vector<unsigned char>& encodedBytes()const noexcept;
    const std::vector<unsigned char>& originalRawContainerBytes()const noexcept;
    const Metadata& metadata()const noexcept;
    int sampleRate()const noexcept{return metadata().sampleRate;}
    int support()const noexcept{return metadata().synthesisFft;}
    std::size_t anchorCount()const noexcept{return (std::size_t)metadata().anchors;}
    std::array<double,3> anchorDirection(std::size_t index)const;
    Response anchor(std::size_t index)const;
    std::array<std::vector<double>,2> rawAnchor(std::size_t index)const;
    Response query(double azimuthDegrees,double elevationDegrees)const;
    Response queryDirection(std::array<double,3> unitDirection)const;
    ~LearnedHrtfModel();
private:
    friend class SphericalHrtfBank;
    // Preparation-only recipe for an explicitly different phase representation.
    // This backing is NOT an accepted audible HRIR and has no Response conversion.
    // Only Bank may derive its spectrum, then qualify the complete policy3 field.
    struct PhaseReplacementSource {
        std::array<std::vector<float>,2> timeBacking;
        double sourceItdSamples=0,nearestMeasuredDegrees=0;
        bool measuredAnchor=false;
        std::string error;
        explicit operator bool()const noexcept{return error.empty()&&!timeBacking[0].empty();}
    };
    PhaseReplacementSource sourceForPhaseReplacement(double azimuthDegrees,double elevationDegrees)const;
    PhaseReplacementSource sourceDirectionForPhaseReplacement(std::array<double,3> unitDirection)const;
    struct Data;std::shared_ptr<const Data> data;
    explicit LearnedHrtfModel(std::shared_ptr<const Data> d):data(std::move(d)){}
};
}
