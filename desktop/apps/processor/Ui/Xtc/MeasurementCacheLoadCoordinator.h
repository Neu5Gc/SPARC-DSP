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
        // Both writers publish by replacement. A new file can have the same
        // size and timestamp on a file system with a coarse clock.
        juce::uint64 fileId = 0;

        static std::optional<FileIdentity> fromFile (const juce::File& file)
        {
            if (! file.existsAsFile())
                return std::nullopt;

            return FileIdentity { file.getFullPathName(),
                                  file.getLastModificationTime(),
                                  file.getSize(),
                                  file.getFileIdentifier() };
        }

        bool operator== (const FileIdentity& other) const noexcept
        {
            return path == other.path
                && modificationTime == other.modificationTime
                && sizeBytes == other.sizeBytes
                && fileId == other.fileId;
        }
    };

    struct Token
    {
        Source source = Source::brir;
        std::uint64_t generation = 0;
        FileIdentity identity;
        std::shared_ptr<const std::atomic<std::uint64_t>> generationGate;
        std::uint64_t roomRevision = 0;

        bool isSuperseded() const noexcept
        {
            return generationGate == nullptr
                || generationGate->load (std::memory_order_acquire) != generation;
        }
    };

    // A file can be published before the timer ever requests it. Record both
    // identities at the change without marking either handled or cancelling jobs.
    void roomCorrectionChanged (const juce::File& brir, const juce::File& bundle)
    {
        rememberBeforeChange (Source::brir, brir);
        rememberBeforeChange (Source::headTrackedBundle, bundle);
        ++roomRevision;
    }
    bool isForCurrentRoom (const Token& token) const noexcept { return token.roomRevision == roomRevision; }

    std::optional<Token> requestIfChanged (Source source, const FileIdentity& identity)
    {
        auto& state = states[indexFor (source)];
        if (state.hasIdentity && state.identity == identity)
            return std::nullopt;

        state.hasIdentity = true;
        state.identity = identity;
        const auto generation = state.generation->fetch_add (1, std::memory_order_acq_rel) + 1;
        const auto measuredRevision = state.beforeChange == identity ? state.beforeChangeRevision : roomRevision;
        return Token { source, generation, identity, state.generation, measuredRevision };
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
        std::optional<FileIdentity> beforeChange;
        std::uint64_t beforeChangeRevision = 0;
    };

    void rememberBeforeChange (Source source, const juce::File& file)
    {
        auto& state = states[indexFor (source)];
        const auto identity = FileIdentity::fromFile (file);
        if (state.beforeChange == identity)
            return; // Repeated changes must not redate an unchanged measurement.
        state.beforeChange = identity;
        state.beforeChangeRevision = roomRevision;
    }

    static constexpr std::size_t indexFor (Source source) noexcept
    {
        return static_cast<std::size_t> (source);
    }

    std::uint64_t roomRevision = 0;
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
