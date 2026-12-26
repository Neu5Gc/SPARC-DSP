#pragma once

#include "BusMatrixComponent.h"
#include "Routing/RoutingModel.h"
#include "Spatialization/SpatialConfiguration.h"
#include "Spatialization/SpatialOutputRouting.h"

#include <algorithm>

namespace xtc
{
// Translate the installed/draft routing contract into the three Mix views.
// Legacy output layouts are materialised only in this local copy; opening Mix
// must never change the saved graph.
inline std::array<BusMatrixStageSnapshot, 3> makeBusMatrixSnapshots (
    const spatial::SpatialConfiguration& draft, const RoutingState& routing, int activeInputs = -1, bool rendererWorkflow = false)
{
    auto configuration = draft;
    spatial::initialiseOutputRouting (configuration, routing);
    spatial::updateRoleManagedOutputs(configuration,routing);
    std::array<BusMatrixStageSnapshot, 3> stages;
    const auto layout = spatial::makeLayout (configuration.virtualLayout);
    const auto inputCount = std::clamp (activeInputs >= 0 ? activeInputs : configuration.inputCount, 0, 16);
    const auto pluginInputCount = std::clamp (configuration.pluginInputChannels, 1, 32);
    const auto pluginOutputCount = std::clamp (configuration.pluginOutputChannels, 1, 32);
    const auto fillLabels = [] (BusMatrixViewSnapshot& view, int sources, int destinations,
                                const juce::String& sourcePrefix, const juce::String& destinationPrefix)
    {
        for (int i = 0; i < sources; ++i) view.sourceLabels.push_back (sourcePrefix + juce::String (i + 1));
        for (int i = 0; i < destinations; ++i) view.destinationLabels.push_back (destinationPrefix + juce::String (i + 1));
        view.cells.resize ((size_t) sources * (size_t) destinations);
    };
    const auto fillUpmixCells = [&] (BusMatrixViewSnapshot& view)
    {
        for (int output = 0; output < (int) layout.channels.size(); ++output)
            view.destinationLabels[(size_t) output] = juce::String (layout.channels[(size_t) output].label);
        for (const auto& path : configuration.matrix)
        {
            const auto output = spatial::findChannel (layout, path.destinationId);
            if (auto* cell = view.cellAt (path.input, output))
            {
                cell->connected = true;
                cell->gain = path.gain;
                cell->firEditable = true;
                if (path.impulseFile.isNotEmpty())
                {
                    cell->firOwner = "Upmix";
                    cell->firDescription = juce::File (path.impulseFile).getFileName();
                }
            }
        }
    };
    auto& upmix = stages[0];
    upmix.title = "Input Source -> BUS1";
    upmix.bypassAvailable=true;upmix.bypassed=spatial::isUpmixBypassed(configuration);
    upmix.vstActive = !upmix.bypassed && spatial::usesUpmixPlugin (configuration);
    upmix.status = spatial::isUpmixBypassed(configuration)
        ? "Upmix bypass: input channels pass to BUS1 in order."
        : upmix.vstActive ? "VST3 active: both matrices form the input stage."
                         : "Routing matrix active.";
    upmix.direct.title = "Input -> BUS1";
    fillLabels (upmix.direct, inputCount, (int) layout.channels.size(), "Input ", "BUS1 ");
    fillUpmixCells (upmix.direct);
    if (spatial::isUpmixBypassed(configuration))
    {
        for (auto& cell : upmix.direct.cells) { cell.connected = false; cell.editable = false; cell.firDescription.clear(); cell.firOwner.clear(); }
        for (int i = 0; i < std::min (inputCount, (int) layout.channels.size()); ++i)
            if (auto* cell = upmix.direct.cellAt (i, i)) { cell->connected = true; cell->gain = 1.0f; }
    }
    upmix.beforeVst.title = "A. Input -> VST3 host input";
    fillLabels (upmix.beforeVst, inputCount, pluginInputCount, "Input ", "VST3 in ");
    if (configuration.pluginInputRoutingExplicit)
    {
        for (const auto& route : configuration.pluginInputRoutes)
            if (auto* cell = upmix.beforeVst.cellAt (route.input, route.output))
            { cell->connected = true; cell->gain = route.gain; }
    }
    else for (int i = 0; i < std::min (inputCount, pluginInputCount); ++i)
        if (auto* cell = upmix.beforeVst.cellAt (i, i)) { cell->connected = true; cell->gain = 1.0f; }
    upmix.afterVst.title = "B. VST3 host output -> BUS1";
    fillLabels (upmix.afterVst, pluginOutputCount, (int) layout.channels.size(), "VST3 out ", "BUS1 ");
    fillUpmixCells (upmix.afterVst);

    auto& middle = stages[1];
    middle.title = "BUS1 -> BUS2";
    middle.bypassAvailable=true;middle.bypassed=!configuration.enabled;
    middle.status = middle.bypassed ? "BYPASSED: processing and C matrix are skipped; settings retained."
        : configuration.destination==spatial::RenderDestination::headphones
            ? "Headphone: BRIR and Headphone EQ -> C matrix -> BUS2."
            : "Speaker: Stereo XTC -> C matrix -> BUS2.";
    middle.direct.title = "C. Processed output + original inputs -> BUS2";
    fillLabels (middle.direct, spatial::outputRoutingWidth, spatial::outputRoutingWidth, "Source ", "BUS2 ");
    middle.direct.sourceLabels[0] = "Processed L";
    middle.direct.sourceLabels[1] = "Processed R";
    for (int i = 0; i < 16; ++i)
        middle.direct.sourceLabels[(size_t) (i + 2)] = "Original Input " + juce::String (i + 1);
    for (const auto& route : configuration.spatialToVirtual)
        if (auto* cell = middle.direct.cellAt (route.input, route.output))
        {
            cell->connected = true; cell->gain = route.gain; cell->firEditable = true;
            if(route.impulseFile.isNotEmpty())
            {cell->firOwner="BUS1 -> BUS2";cell->firDescription=juce::File(route.impulseFile).getFileName();}
        }
    if(configuration.projectWorkflow&&!configuration.enabled)
    {
        for(auto& cell:middle.direct.cells){cell={};cell.editable=false;}
        for(int lane=0;lane<spatial::outputRoutingWidth;++lane)
            if(auto* cell=middle.direct.cellAt(lane,lane)){cell->connected=true;cell->gain=1.0f;}
    }

    auto& final = stages[2];
    final.title = "BUS2 -> Hardware Output";
    final.status = "FIR, RC, EQ, delay and TR on each output run after its row is summed.";
    final.direct.title = "D. BUS2 -> Hardware Output";
    fillLabels (final.direct, spatial::outputRoutingWidth,
                std::min (32, (int) routing.outputChannels.size()), "BUS2 ", "Output ");
    for (int i = 0; i < (int) final.direct.destinationLabels.size(); ++i)
    {
        const auto& output = routing.outputChannels[(size_t) i];
        if (output.speakerPosition.isNotEmpty())
            final.direct.destinationLabels[(size_t) i] += " (" + output.speakerPosition + ")";
    }
    for (const auto& route : configuration.virtualToHardware)
        if (auto* cell = final.direct.cellAt (route.input, route.output))
        {
            cell->connected = true; cell->gain = route.gain; cell->firEditable = true;
            if(route.impulseFile.isNotEmpty())
            {cell->firOwner="BUS2 -> Hardware";cell->firDescription=juce::File(route.impulseFile).getFileName();}
        }
    if(rendererWorkflow)
    {
        upmix.visible=false; // Scene / bass owns named sources and arbitrary poses.
        upmix.title=juce::String::fromUTF8("입력 -> 장면");upmix.bypassAvailable=false;upmix.bypassed=false;upmix.vstActive=false;
        upmix.direct.title=juce::String::fromUTF8("렌더러 안의 음원 배치");
        const bool spatial=configuration.rendererMode==spatial::RendererMode::spatial;
        upmix.status=spatial?juce::String::fromUTF8("BED·오브젝트 음원 배치: 레벨과 방향만 조정합니다."):juce::String::fromUTF8("장면 배치를 편집하려면 청취 처리에서 공간 음향을 선택하세요. 스테레오와 다채널 직접 재생은 입력 채널을 그대로 씁니다.");
        for(auto& cell:upmix.direct.cells){cell.firEditable=false;cell.firOwner.clear();cell.firDescription.clear();cell.editable=spatial;}
        middle.visible=false;
        final.title=juce::String::fromUTF8("가상 출력 -> 장치");
        final.direct.title=juce::String::fromUTF8("렌더러 출력 연결");
        final.status=juce::String::fromUTF8("실내 보정 FIR·EQ·지연은 렌더러 다음에 적용됩니다.");
        for(int i=0;i<spatial::outputRoutingWidth;++i)final.direct.sourceLabels[(size_t)i]=i<2?juce::String(i==0?"Renderer L":"Renderer R"):i<18?"Input "+juce::String(i-1)+" aux":"Unused "+juce::String(i+1);
        // Old Projects can carry a nonidentity room transform. Do not label its
        // output as an unchanged input merely because that lane number matches.
        for(int lane=0;lane<spatial::outputRoutingWidth;++lane)
        {
            int count=0;bool identity=false;
            for(const auto& route:configuration.spatialToVirtual)if(route.output==lane)
            {++count;identity=route.input==lane&&route.gain==1.f&&route.impulseFile.isEmpty();}
            if(count>0&&!(count==1&&identity))final.direct.sourceLabels[(size_t)lane]="Imported room mix "+juce::String(lane+1);
        }
        for(auto& cell:final.direct.cells)if(cell.firOwner.isNotEmpty())cell.firOwner="Room / output";
        const auto full=final.direct;
        final.direct={};final.title=juce::String::fromUTF8("사용자 지정 믹스");final.direct.title=juce::String::fromUTF8("재생 채널 -> 사용자 지정 출력");
        final.status=juce::String::fromUTF8("칸을 클릭해 연결하고, 오른쪽 클릭으로 음량과 FIR를 설정합니다.");
        final.direct.sourceIds=spatial::activeRendererOutputLanes(configuration,&routing);
        for(auto id:final.direct.sourceIds)final.direct.sourceLabels.push_back(routing.outputChannels[(size_t)id].speakerPosition+" / "+juce::String(id+1));
        for(int o=0;o<(int)routing.outputChannels.size()&&o<32;++o)if(routing.outputChannels[(size_t)o].role==OutputRole::custom)
        {final.direct.destinationIds.push_back(o);final.direct.destinationLabels.push_back(juce::String::fromUTF8("출력 ")+juce::String(o+1)+juce::String::fromUTF8(" (사용자)"));}
        for(auto out:final.direct.destinationIds)for(auto in:final.direct.sourceIds)
        {
            auto cell=*full.cellAt(in,out);cell.connected=cell.firEditable=false;
            for(const auto& r:configuration.customOutputRoutes)if(r.input==in&&r.output==out){cell.connected=true;cell.gain=r.gain;cell.firEditable=true;cell.firDescription=juce::File(r.impulseFile).getFileName();}
            final.direct.cells.push_back(cell);
        }
        if(final.direct.destinationIds.empty())final.status+=juce::String::fromUTF8(" 재생 구성에서 사용자 지정 출력을 먼저 배정하세요.");
        if(!configuration.roleManagedOutputs)final.status+=juce::String::fromUTF8(" 이전 형식의 연결은 렌더러를 다시 생성해 적용할 때까지 유지됩니다.");
    }
    return stages;
}
} // namespace xtc
