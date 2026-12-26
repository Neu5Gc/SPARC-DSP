#pragma once

#include "HeadTracking/HeadTrackingService.h"

#include <atomic>
#include <functional>
#include <memory>
#include <utility>

namespace xtc::head_tracking
{
// Owned by the window on the message thread. The service must outlive startup.
class HeadTrackingStartup final
{
    enum class Checkpoint
    {
        beforeApply,
        cancelled,
        shutdownJoinRequired,
        shutdownComplete
    };

    using CheckpointCallback = std::function<void (Checkpoint)>;

    class Job final : public juce::ThreadPoolJob
    {
    public:
        Job (HeadTrackingService& serviceToConfigure,
             HeadTrackingConfigRequestToken requestToApply,
             HeadTrackingConfig configToApply,
             std::shared_ptr<std::atomic<bool>> cancellationToCheck,
             CheckpointCallback checkpointToCall)
            : juce::ThreadPoolJob ("head-tracking-startup"),
              service (serviceToConfigure),
              request (requestToApply),
              config (std::move (configToApply)),
              cancellation (std::move (cancellationToCheck)),
              checkpoint (std::move (checkpointToCall))
        {
        }

        JobStatus runJob() override
        {
            if (checkpoint)
                checkpoint (Checkpoint::beforeApply);

            if (shouldExit() || cancellation->load())
            {
                if (checkpoint)
                    checkpoint (Checkpoint::cancelled);
                return jobHasFinished;
            }

            juce::ignoreUnused (service.applyConfigRequest (request, std::move (config)));
            return jobHasFinished;
        }

    private:
        HeadTrackingService& service;
        HeadTrackingConfigRequestToken request;
        HeadTrackingConfig config;
        std::shared_ptr<std::atomic<bool>> cancellation;
        CheckpointCallback checkpoint;
    };

public:
    explicit HeadTrackingStartup (HeadTrackingService& serviceToConfigure)
        : service (serviceToConfigure)
    {
    }

    ~HeadTrackingStartup() { shutdown(); }

    void start (HeadTrackingConfig config)
    {
        if (cancellation->load())
            return;

        const auto request = service.reserveConfigRequest();
        service.announceStartup (config);
        pool.addJob (new Job (service, request, std::move (config), cancellation, checkpoint), true);
    }

    void shutdown()
    {
        if (cancellation->exchange (true))
            return;

        if (! pool.removeAllJobs (true, shutdownGraceMilliseconds))
        {
            if (checkpoint)
                checkpoint (Checkpoint::shutdownJoinRequired);

            // Package verification and helper I/O can outlast the grace period.
            // The worker can finish without dispatching messages. Join it here
            // so JUCE cannot force-stop it while it owns service or process state.
            pool.removeAllJobs (true, -1);
        }

        if (checkpoint)
            checkpoint (Checkpoint::shutdownComplete);
    }

private:
    friend struct HeadTrackingStartupChecks;

    HeadTrackingService& service;
    std::shared_ptr<std::atomic<bool>> cancellation = std::make_shared<std::atomic<bool>> (false);
    int shutdownGraceMilliseconds = 5000;
    CheckpointCallback checkpoint;
    juce::ThreadPool pool { 1 };
};
} // namespace xtc::head_tracking
