#pragma once

#include <atomic>

namespace xtc::audio_device
{
// Driver callbacks publish intent only. The control thread consumes it before
// closing the stream; an explicit close cancels any older deferred request.
class AsioBufferResetPolicy
{
public:
    void request (bool followDriver) noexcept
    {
        if (followDriver) pending.store (true, std::memory_order_release);
    }
    bool consume() noexcept { return pending.exchange (false, std::memory_order_acq_rel); }
    void cancel() noexcept { pending.store (false, std::memory_order_release); }

private:
    std::atomic<bool> pending { false };
};
}
