#pragma once

#include "JuceIncludes.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace xtc
{
/**
    Tracks the newest cache-file request for each automatic Measurement handoff.
    State mutation and UI installation are message-thread operations. A worker
    owns a Token, so it can abandon superseded work without accessing the owner.
*/
class MeasurementCacheLoadCoordinator
{
public:
    MeasurementCacheLoadCoordinator() = default;
    MeasurementCacheLoadCoordinator (const MeasurementCacheLoadCoordinator&) = delete;
    MeasurementCacheLoadCoordinator& operator= (const MeasurementCacheLoadCoordinator&) = delete;
    MeasurementCacheLoadCoordinator (MeasurementCacheLoadCoordinator&&) = delete;
    MeasurementCacheLoadCoordinator& operator= (MeasurementCacheLoadCoordinator&&) = delete;

    ~MeasurementCacheLoadCoordinator() { supersedeAll(); }

    enum class Source : std::size_t
    {
        brir = 0,
        headTrackedBundle,
        count
    };

    struct FileIdentity
    {
        juce::String path;
        juce::Time modificationTime;
        juce::int64 sizeBytes = -1;

        static std::optional<FileIdentity> fromFile (const juce::File& file)
        {
            if (! file.existsAsFile())
                return std::nullopt;

            return FileIdentity { file.getFullPathName(),
                                  file.getLastModificationTime(),
                                  file.getSize() };
        }

        bool operator== (const FileIdentity& other) const noexcept
        {
            return path == other.path
                && modificationTime == other.modificationTime
                && sizeBytes == other.sizeBytes;
        }
    };

    struct Token
    {
        Source source = Source::brir;
        std::uint64_t generation = 0;
        FileIdentity identity;
        std::shared_ptr<const std::atomic<std::uint64_t>> generationGate;

        bool isSuperseded() const noexcept
        {
            return generationGate == nullptr
                || generationGate->load (std::memory_order_acquire) != generation;
        }
    };

    std::optional<Token> requestIfChanged (Source source, const FileIdentity& identity)
    {
        auto& state = states[indexFor (source)];
        if (state.hasIdentity && state.identity == identity)
            return std::nullopt;

        state.hasIdentity = true;
        state.identity = identity;
        const auto generation = state.generation->fetch_add (1, std::memory_order_acq_rel) + 1;
        return Token { source, generation, identity, state.generation };
    }

    void markHandled (Source source, const FileIdentity& identity)
    {
        auto& state = states[indexFor (source)];
        state.hasIdentity = true;
        state.identity = identity;
        state.generation->fetch_add (1, std::memory_order_acq_rel);
    }

    void supersede (Source source)
    {
        states[indexFor (source)].generation->fetch_add (1, std::memory_order_acq_rel);
    }

    void supersedeAll()
    {
        for (auto& state : states)
            state.generation->fetch_add (1, std::memory_order_acq_rel);
    }

    bool isCurrent (const Token& token) const noexcept
    {
        const auto& state = states[indexFor (token.source)];
        return state.hasIdentity
            && state.generation->load (std::memory_order_acquire) == token.generation
            && state.identity == token.identity;
    }

private:
    struct State
    {
        std::shared_ptr<std::atomic<std::uint64_t>> generation =
            std::make_shared<std::atomic<std::uint64_t>> (0);
        bool hasIdentity = false;
        FileIdentity identity;
    };

    static constexpr std::size_t indexFor (Source source) noexcept
    {
        return static_cast<std::size_t> (source);
    }

    std::array<State, static_cast<std::size_t> (Source::count)> states;
};

/**
    A reusable asynchronous cache job. The loader runs only while its Token is
    current. The completion is posted only for a current result; completion
    ownership is supplied by the caller (normally a Component::SafePointer).
*/
class MeasurementCacheLoadJob final : public juce::ThreadPoolJob
{
public:
    struct Result
    {
        std::shared_ptr<void> payload;
    };

    using Cancelled = std::function<bool()>;
    using Loader = std::function<Result (const Cancelled&)>;
    using Completion = std::function<void (MeasurementCacheLoadCoordinator::Token, Result)>;

    MeasurementCacheLoadJob (juce::String nameToUse,
                             MeasurementCacheLoadCoordinator::Token tokenToUse,
                             Loader loaderToUse,
                             Completion completionToUse)
        : juce::ThreadPoolJob (std::move (nameToUse)),
          token (std::move (tokenToUse)),
          loader (std::move (loaderToUse)),
          completion (std::move (completionToUse))
    {
    }

    JobStatus runJob() override
    {
        const auto cancelled = [this] { return shouldExit() || token.isSuperseded(); };
        if (cancelled())
            return jobHasFinished;

        auto result = loader (cancelled);
        if (cancelled())
            return jobHasFinished;

        juce::MessageManager::callAsync (
            [token = token, completion = std::move (completion), result = std::move (result)] () mutable
            {
                // The owner can disappear after this completion was queued. Its
                // coordinator has then superseded the Token, so release any large
                // stale payload on the dedicated worker rather than the UI thread.
                if (token.isSuperseded())
                {
                    retirePayload (std::move (result.payload));
                    return;
                }
                completion (std::move (token), std::move (result));
            });
        return jobHasFinished;
    }

private:
    class RetiredPayloadJob final : public juce::ThreadPoolJob
    {
    public:
        explicit RetiredPayloadJob (std::shared_ptr<void> payloadToRelease)
            : juce::ThreadPoolJob ("retire-measurement-cache-payload"),
              payload (std::move (payloadToRelease)) {}

        JobStatus runJob() override
        {
            payload.reset();
            return jobHasFinished;
        }

    private:
        std::shared_ptr<void> payload;
    };

    static void retirePayload (std::shared_ptr<void> payload)
    {
        if (payload == nullptr)
            return;

        static juce::ThreadPool retirementPool { 1 };
        retirementPool.addJob (new RetiredPayloadJob (std::move (payload)), true);
    }

    MeasurementCacheLoadCoordinator::Token token;
    Loader loader;
    Completion completion;
};
} // namespace xtc