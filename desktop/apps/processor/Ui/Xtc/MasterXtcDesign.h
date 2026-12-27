// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Audio/Engine/AudioEngine.h"
#include "Xtc/Design/FilterDesignTypes.h"

namespace xtc::master_xtc
{
    using Beat=AudioEngine::StereoPipeline::Beat;
    // A bounded first-order inverse of the two measured cross paths.
    // In reflective rooms reduce the correction as late energy increases.
    inline Beat::Bank makeBank(const BrirData& data,bool protective)
    {
        if(data.getSampleRate()!=48000)return {};
        float matrix[4*Beat::activeTaps]{};
        matrix[0]=matrix[3]=1.f;
        const auto peak=[](const auto& v){
            return int(std::max_element(v.begin(),v.end(),[](float a,float b){return std::abs(a)<std::abs(b);})-v.begin());
        };
        for(int input=0;input<2;++input)
        {
            const auto& direct=data.getChannel(ResponseChannel(input?0:3));
            const auto& cross=data.getChannel(ResponseChannel(input?2:1));
            if(direct.empty()||cross.empty())return {};
            const int d=peak(direct),x=peak(cross),lag=x-d;
            if(lag<0||lag>=Beat::activeTaps||std::abs(direct[d])<1.e-8f)return {};
            double energy=0,late=0;
            for(int k=0;k<int(cross.size());++k)
            {
                const double e=double(cross[k])*cross[k];
                energy+=e;
                if(k>x+96)late+=e;
            }
            const float limit=protective?float(.15/(1.+late/std::max(energy,1.e-15))):.30f;
            matrix[4*lag+2-input]=-juce::jlimit(-limit,limit,cross[x]/direct[d]);
        }
        return Beat::Bank::certifyR3(matrix,std::size(matrix));
    }

    // The unified scene renderer folds the centre FIR into its endpoint matrix.
    // Keep the configured latency so existing room correction remains aligned.
    inline bool renderCentre(const Beat::Bank& bank, DesignedFilterSet& result)
    {
        const int offset=result.designDelaySamples;
        if(!bank || offset<0 || offset+Beat::activeTaps>result.filterLength)return false;
        for(int path=0;path<4;++path)
        {
            auto& taps=result.impulseResponses[(size_t)path];
            taps.assign((size_t)result.filterLength,0.f);
            for(int k=0;k<Beat::activeTaps;++k)
                taps[(size_t)(offset+k)]=bank.coefficient(path/2,k,path%2);
        }
        result.analysisImpulseResponses=result.impulseResponses;
        result.rawSolverImpulseResponses={};
        result.generatorRegularizationPerBin.clear();
        result.outputTrimLinear=1.;
        result.hasRecommendedXtcInputGain=false;
        result.generatorDiagnosticsJson=R"({"generator":"BeatBACCH-SPARC Master","rate":48000,"taps":192})";
        result.summary="BeatBACCH-SPARC Master";
        return result.isValid();
    }
}
