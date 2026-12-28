// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <thread>
#include <mutex>

namespace xtc
{
class BuiltinMultichannelPlayer
{
public:
    enum class State { idle, loading, playing, buffering, ended, failed };
    BuiltinMultichannelPlayer();
    ~BuiltinMultichannelPlayer();
    // Control thread only. A pair contains consecutive halves in WAVE order.
    static juce::File decoder();
    void open(juce::File first, juce::File second = {});
    void seek(int64_t frame);
    void stop();
    int channels() const noexcept { return width.load(); }
    State state() const noexcept;
    int64_t position() const noexcept { return cursor.load(); }
    unsigned underruns() const noexcept { return starved.load(); }
    // Single audio consumer. The caller supplies a cleared block.
    void read(float* const*, int channels, int samples) noexcept;

private:
    friend struct AudioEngineTestAccess;
    friend class AudioEngine;
    // Device callback lock is held and the decoder has already stopped.
    void discardTail() noexcept { gain=tail=0; }
    static_assert(std::atomic<unsigned>::is_always_lock_free
        && std::atomic<int>::is_always_lock_free && std::atomic<int64_t>::is_always_lock_free
        && std::atomic<bool>::is_always_lock_free);
    using Frame = std::array<float,12>;
    static constexpr int capacity=16384, fade=960;
    void launchWorker(int64_t frame);
    void decode(unsigned generation, int64_t frame);
    juce::File files[2];
    juce::ChildProcess pipes[2];
    std::mutex processLock;
    std::thread worker;
    std::unique_ptr<Frame[]> ring;
    std::array<float,fade+1> envelope;
    std::atomic<unsigned> epoch{0}, start{0}, written{0}, consumed{0}, starved{0};
    std::atomic<int64_t> cursor{0}, origin{0};
    std::atomic<int> width{0};
    std::atomic<bool> done{false}, failed{false}, running{false};
    // Consumer-owned envelope and position.
    unsigned current=0;
    int gain=0, tail=0;
    Frame last{};
};
}
