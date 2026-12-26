// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "Audio/Engine/AudioEngine.h"
#include "Measurements/RoomCorrectionStages.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Ui/Routing/RoutingComponent.h"
#include <algorithm>
#include <chrono>
#include <functional>
#include <vector>

namespace xtc::room_ui
{
inline measurements::RoomCorrectionFeedSettings playbackFeeds (AudioEngine& engine)
{
    using Mode = measurements::RoomCorrectionFeedSettings::Mode;
    const auto accepted = engine.getAcceptedSpatialState();
    if (! accepted.graph) return {};
    if (! accepted.spatialEnabled || ! accepted.graph->design().sceneGraph) return { Mode::legacy };
    const auto c = accepted.graph->playbackConfiguration();
    return { c.spatialBypassed ? Mode::bypass
           : c.stereoListening || spatial::rendererUsesXtc (c) ? Mode::stereo : Mode::directional,
             c.scene.redirectBass, c.directPcmSideSurround };
}

inline juce::String review (const measurements::RoomCorrectionWorkspace& workspace, bool staged, bool* comparable = nullptr)
{
    using namespace measurements;
    std::vector<const MeasurementPath*> paths;
    juce::StringArray windows;
    for (const auto& entry : workspace.designEntriesForUi())
    {
        const auto* p = workspace.measurementResults().findPath (entry.key);
        if (! p || p->key.target.domain != MeasurementTargetDomain::hardwareOutput
            || (staged ? p->key.receiver != MeasurementReceiverRole::omnidirectionalMicrophone : !entry.included)) continue;
        paths.push_back (p);
        if (p->impulseWindow.type != ImpulseWindowType::off)
            windows.add (juce::String (p->routingOutputIndex + 1));
    }
    auto message = windows.isEmpty() ? juce::String()
        : juce::String::fromUTF8 ("IR 창 설정 출력 ") + windows.joinIntoString (", ")
            + juce::String::fromUTF8 (". 보정 설계에 반영되므로 측정 화면에서 확인하세요.\n");
    bool mismatch = false;
    const auto sweep = roomCorrectionSweepReview (paths, &mismatch);
    if (comparable) *comparable = ! mismatch;
    if (sweep.isNotEmpty()) message += sweep + "\n";
    else if (paths.size() > 1) message += juce::String::fromUTF8 ("모든 측정의 재생·마이크 게인이 같은지 확인하세요.\n");
    return message;
}

// A project session does not persist or broadcast a rejected request.
// Poll only during a pending installation. Success requires the exact request ID.
class ApplyFeedback final : private juce::Timer
{
public:
    void watch (const measurements::RoomCorrectionApplyRequest& request, RoutingComponent& routing,
                measurements::RoomCorrectionWorkspace& workspace, std::function<void(juce::String)> done,
                std::chrono::milliseconds timeout = std::chrono::seconds (30))
    {
        // A FIR that failed to restore earlier also reads as rejected until this request replaces it.
        std::vector<int> failedBefore;
        for (const auto& channel : request.channels)
            if (routing.getHardwareOutputFirStatus (channel.outputChannel).phase == measurements::RoomCorrectionApplyPhase::rejected)
                failedBefore.push_back (channel.outputChannel);
        poll = [&routing, &workspace, request, done = std::move (done), failedBefore = std::move (failedBefore),
                deadline = std::chrono::steady_clock::now() + timeout, polls = 0, epoch = workspace.replacementGeneration()] (bool timer) mutable
        {
            if (epoch != workspace.replacementGeneration()) return true;
            if (workspace.appliedRevision() == request.requestId)
            {
                done (juce::String::fromUTF8 ("출력 보정 세트를 적용했습니다."));
                return true;
            }
            // A malformed file can be retired before routing recovers its ID.
            // Both owners check the ID again in case another request took over.
            if (std::chrono::steady_clock::now() >= deadline)
            {
                routing.expireRoomCorrectionApply (request.requestId);
                workspace.discardPendingApply (request.requestId);
                done (juce::String::fromUTF8 ("보정 적용 확인 시간이 초과되었습니다. 출력 상태를 확인한 뒤 다시 시도하세요."));
                return true;
            }
            if (!timer) return false;
            ++polls;
            for (const auto& channel : request.channels)
            {
                if (polls < 70 && std::find (failedBefore.begin(), failedBefore.end(), channel.outputChannel) != failedBefore.end())
                    continue;
                const auto state = routing.getHardwareOutputFirStatus (channel.outputChannel);
                if (state.phase == measurements::RoomCorrectionApplyPhase::rejected)
                {
                    workspace.discardPendingApply (request.requestId);
                    const auto message = state.stateText.containsIgnoreCase ("matrix")
                        ? juce::String::fromUTF8 ("행렬 보정을 해제하고 다시 적용하세요.")
                        : state.stateText.containsIgnoreCase ("changed") || state.stateText.contains (juce::String::fromUTF8 ("바뀌"))
                            ? juce::String::fromUTF8 ("출력 설정이 바뀌었습니다. 다시 생성하세요.")
                            : juce::String::fromUTF8 ("출력 상태를 확인하고 다시 적용하세요. ") + state.stateText;
                    done (juce::String::fromUTF8 ("출력 ") + juce::String (channel.outputChannel + 1)
                        + juce::String::fromUTF8 (" 보정 적용 실패. ") + message);
                    return true;
                }
            }
            return false;
        };
        startTimer (150);
    }
    bool pending() const { return isTimerRunning(); }
    void refresh (bool timer = false)
    {
        if (poll && poll (timer)) { stopTimer(); poll = {}; }
    }
private:
    void timerCallback() override { refresh (true); }
    std::function<bool(bool)> poll;
};
}
