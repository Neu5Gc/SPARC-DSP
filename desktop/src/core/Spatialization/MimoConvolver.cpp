#include "MimoConvolver.h"
#include "MimoLongTail.h"
#include "Math/PreparedFftButterflies.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <new>
#include <utility>
#include <thread>
#include <system_error>

// SSE2 is part of the x86-64 baseline; other targets retain scalar arithmetic.
#if defined(_M_X64) || defined(__x86_64__)
 #include <emmintrin.h>
#endif

namespace xtc::spatial
{
namespace
{
using Complex = std::complex<float>;
constexpr int fftSize = MimoConvolver::partitionSize * 2;
constexpr int bins = fftSize / 2 + 1;

bool finite (Complex value) noexcept
{
    return std::isfinite (value.real()) && std::isfinite (value.imag());
}

// Preserve the path/partition accumulation order. SIMD spans independent bins,
// never different paths, so neither the filter nor its partition latency changes.
inline void accumulateSpectrum (Complex* destination, const Complex* signal,
                                const Complex* filter) noexcept
{
    int k = 0;
   #if defined(_M_X64) || defined(__x86_64__)
    // The standard guarantees an interleaved real/imaginary float array view
    // for std::complex<float> arrays. The 257-bin stride is not 16-byte aligned.
    auto* accumulated = reinterpret_cast<float*> (destination);
    const auto* input = reinterpret_cast<const float*> (signal);
    const auto* coefficients = reinterpret_cast<const float*> (filter);
    const auto negateReal = _mm_castsi128_ps (_mm_set_epi32 (
        0, std::numeric_limits<int>::min(), 0, std::numeric_limits<int>::min()));
    for (; k + 1 < bins; k += 2)
    {
        const auto a = _mm_loadu_ps (input + 2 * k);        // ar ai br bi
        const auto b = _mm_loadu_ps (coefficients + 2 * k); // cr ci dr di
        const auto real = _mm_shuffle_ps (a, a, _MM_SHUFFLE (2, 2, 0, 0));
        const auto imaginary = _mm_shuffle_ps (a, a, _MM_SHUFFLE (3, 3, 1, 1));
        const auto swapped = _mm_shuffle_ps (b, b, _MM_SHUFFLE (2, 3, 0, 1));
        const auto product = _mm_add_ps (_mm_mul_ps (real, b),
            _mm_xor_ps (_mm_mul_ps (imaginary, swapped), negateReal));
        _mm_storeu_ps (accumulated + 2 * k,
            _mm_add_ps (_mm_loadu_ps (accumulated + 2 * k), product));
    }
   #endif
    // Nyquist is the odd final bin; this is also the complete portable path.
    for (; k < bins; ++k)
        destination[k] += signal[k] * filter[k];
}
// A fixed-size radix-2 transform with prepared bit reversal/twiddles. No
// backend may allocate temporary memory or lazily initialise in process().
struct Transform
{
    std::array<int, fftSize> reverse {};
    std::array<Complex, fftSize / 2> twiddle {};
    std::array<Complex, fftSize> stageTwiddle {};

    Transform()
    {
        for (int i = 0; i < fftSize; ++i)
        {
            int source = i, reversed = 0;
            for (int bit = fftSize; bit > 1; bit >>= 1)
            {
                reversed = (reversed << 1) | (source & 1);
                source >>= 1;
            }
            reverse[(std::size_t) i] = reversed;
        }
        for (int i = 0; i < fftSize / 2; ++i)
        {
            const auto angle = -2.0 * 3.14159265358979323846 * i / fftSize;
            twiddle[(std::size_t) i] = Complex ((float) std::cos (angle), (float) std::sin (angle));
        }
        for(int width=2;width<=fftSize;width<<=1)for(int k=0;k<width/2;++k)stageTwiddle[(size_t)(width/2-1+k)]=twiddle[(size_t)(k*fftSize/width)];
    }

    void perform (Complex* data, bool inverse,bool vectorized=false) const noexcept
    {
        for (int i = 0; i < fftSize; ++i)
            if (i < reverse[(std::size_t) i])
                std::swap (data[i], data[reverse[(std::size_t) i]]);
        for (int width = 2; width <= fftSize; width <<= 1)
        {
            const int half = width / 2, stride = fftSize / width;
            for (int start = 0; start < fftSize; start += width)
            {
                const int first=xtc::detail::preparedFftButterflies(data,start,half,stageTwiddle.data()+half-1,inverse,vectorized);
                for (int k = first; k < half; ++k)
                {
                    const auto w = twiddle[(std::size_t) (k * stride)];
                    const auto odd = data[start + k + half] * (inverse ? std::conj (w) : w);
                    const auto even = data[start + k];
                    data[start + k] = even + odd;
                    data[start + k + half] = even - odd;
                }
            }
        }
        if (inverse)
            for (int i = 0; i < fftSize; ++i)
                data[i] *= 1.0f / (float) fftSize;
    }
};
} // namespace

struct MimoConvolver::State
{
    struct Cell
    {
        int input = 0, output = 0, firstPartition = 0, partitions = 0;
        std::size_t spectrumOffset = 0;
    };
    struct DirectCell
    {
        int input = 0, output = 0;
        float gain = 0.0f;
    };

    int inputs = 0, outputs = 0, maximumBlock = 0, historyPartitions = 1;
    int pendingSamples = 0, historyWrite = 0, validHistoryPartitions = 0;
    bool fault = false, directOnly = false;
    Resources usage;
    Transform transform;
    std::array<Complex, fftSize> scratch {};
    std::array<bool, maxChannels> activeInputs {}, activeOutputs {};
    std::vector<Cell> cells;
    std::vector<DirectCell> directCells;
    std::vector<Complex> coefficients, history;
    // One bit per input, for this exact time partition (not its current meter).
    // Old nonzero partitions retain their bits until overwritten, so silence
    // never discards a previously excited FIR tail.
    static_assert (maxChannels <= 32);
    std::vector<std::uint32_t> historyNonzero;
    std::vector<float> inputCopy, pendingInput, pendingOutput, overlap;
    struct KnownWork{int cell=0,part=0;};
    std::vector<KnownWork> knownWork;
    std::vector<Complex> knownSpectrum;
    size_t knownProgress=0;
    bool spreadSerialWork=false;

    void advanceKnown(size_t end)noexcept
    {
        for(size_t j=knownProgress;j<end;++j)
        {
            const auto work=knownWork[j];const auto& cell=cells[(size_t)work.cell];
            const int age=cell.firstPartition+work.part;if(age>validHistoryPartitions)continue;
            int at=historyWrite-age;if(at<0)at+=historyPartitions;
            if ((historyNonzero[(size_t) at] & (std::uint32_t { 1 } << cell.input)) == 0) continue;
            accumulateSpectrum(knownSpectrum.data()+(size_t)cell.output*bins,
                history.data()+((size_t)cell.input*historyPartitions+at)*bins,
                coefficients.data()+cell.spectrumOffset+(size_t)work.part*bins);
        }
        knownProgress=end;
    }

    // Causal tail lookahead, with private worker history and owned job payloads.
    // No reference to State or its mutable callback buffers is given to run().
    struct TailWorker
    {
        static_assert (std::atomic<int>::is_always_lock_free
                       && std::atomic<std::uint64_t>::is_always_lock_free
                       && std::atomic<bool>::is_always_lock_free);
        static constexpr int lookahead = 8, queueSize = 32;
        enum Status { free, queued, ready, abandoned };
        struct Job
        {
            std::atomic<int> status { free };
            std::uint64_t generation = 0, sequence = 0;
            bool usable = false;
            std::uint32_t nonzeroInputs = 0;
            std::vector<Complex> input, result;
        };
        const int inputs, outputs, historyPartitions;
        const std::vector<Cell>& cells;
        const std::vector<Complex>& coefficients;
        std::array<Job, queueSize> jobs;
        std::array<int, lookahead> tickets;
        std::vector<Complex> history;
        std::vector<std::uint32_t> historyNonzero;
        std::atomic<bool> stopping { false };
        std::atomic<std::uint64_t> completed { 0 };
        std::thread thread;
        std::uint64_t generation = 1, sequence = 0;
        std::uint64_t submitted = 0, consumed = 0, fallback = 0;
        int write = 0;

        TailWorker (int in, int out, int partitions, const std::vector<Cell>& paths,
                    const std::vector<Complex>& filters)
            : inputs (in), outputs (out), historyPartitions (partitions),
              cells (paths), coefficients (filters), history ((std::size_t) in * partitions * bins),
              historyNonzero ((std::size_t) partitions)
        {
            tickets.fill (-1);
            for (auto& job : jobs)
            {
                job.input.resize ((std::size_t) inputs * bins);
                job.result.resize ((std::size_t) outputs * bins);
            }
            thread = std::thread ([this] { run(); });
        }
        ~TailWorker()
        {
            stopping.store (true, std::memory_order_release);
            if (thread.joinable()) thread.join();
        }
        void release (Job& job) noexcept
        {
            auto status = job.status.load (std::memory_order_acquire);
            while (status == queued || status == ready)
                if (job.status.compare_exchange_weak (status,
                        status == ready ? free : abandoned,
                        std::memory_order_acq_rel, std::memory_order_acquire))
                    break;
        }
        void reset() noexcept
        {
            for (const auto ticket : tickets)
                if (ticket >= 0) release (jobs[(std::size_t) ticket]);
            tickets.fill (-1);
            ++generation;
            sequence = 0;
        }
        Job* result() noexcept
        {
            const auto ticket = tickets[(std::size_t) (sequence % lookahead)];
            if (ticket >= 0)
            {
                auto& job = jobs[(std::size_t) ticket];
                if (job.status.load (std::memory_order_acquire) == ready && job.usable)
                {
                    ++consumed;
                    return &job; // released only after the callback finishes rendering
                }
            }
            if (sequence >= lookahead) ++fallback;
            return nullptr;
        }
        // Callback-only: snapshot pointer is copied, never retained by worker.
        void advance (const Complex* audioHistory, int audioCursor, std::uint32_t nonzeroInputs) noexcept
        {
            auto& ticket = tickets[(std::size_t) (sequence % lookahead)];
            if (ticket >= 0) release (jobs[(std::size_t) ticket]);
            ticket = -1;
            auto& job = jobs[(std::size_t) write];
            if (job.status.load (std::memory_order_acquire) == free)
            {
                for (int input = 0; input < inputs; ++input)
                {
                    if ((nonzeroInputs & (std::uint32_t { 1 } << input)) == 0) continue;
                    std::copy_n (audioHistory
                        + ((std::size_t) input * historyPartitions + audioCursor) * bins,
                        bins, job.input.data() + (std::size_t) input * bins);
                }
                job.nonzeroInputs = nonzeroInputs;
                job.generation = generation;
                job.sequence = sequence;
                job.status.store (queued, std::memory_order_release);
                ticket = write;
                write = (write + 1) % queueSize;
                ++submitted;
            }
            ++sequence;
        }
        void run() noexcept
        {
            std::uint64_t previousGeneration = 0, nextSequence = 0, validFrom = 0;
            int read = 0;
            while (! stopping.load (std::memory_order_acquire))
            {
                auto& job = jobs[(std::size_t) read];
                const auto status = job.status.load (std::memory_order_acquire);
                if (status != queued && status != abandoned)
                {
                    std::this_thread::sleep_for (std::chrono::microseconds (250));
                    continue;
                }
                if (job.generation != previousGeneration || job.sequence != nextSequence)
                {
                    // Invalid spectra are never read while their bit is clear.
                    std::fill (historyNonzero.begin(), historyNonzero.end(), 0);
                    validFrom = job.sequence == 0 ? 0 : job.sequence + historyPartitions;
                }
                previousGeneration = job.generation;
                nextSequence = job.sequence + 1;
                const auto cursor = (int) (job.sequence % historyPartitions);
                historyNonzero[(std::size_t) cursor] = job.nonzeroInputs;
                for (int input = 0; input < inputs; ++input)
                {
                    if ((job.nonzeroInputs & (std::uint32_t { 1 } << input)) == 0) continue;
                    std::copy_n (job.input.data() + (std::size_t) input * bins, bins,
                        history.data() + ((std::size_t) input * historyPartitions + cursor) * bins);
                }
                job.usable = job.sequence >= validFrom;
                // Expired jobs still advance history, without redundant tail MACs.
                if (job.usable && job.status.load (std::memory_order_acquire) == queued)
                {
                    std::fill (job.result.begin(), job.result.end(), Complex {});
                    for (const auto& cell : cells)
                        for (int p = std::max (0, lookahead - cell.firstPartition); p < cell.partitions; ++p)
                        {
                            int slot = cursor - (cell.firstPartition + p - lookahead);
                            if (slot < 0) slot += historyPartitions;
                            if ((historyNonzero[(std::size_t) slot] & (std::uint32_t { 1 } << cell.input)) == 0) continue;
                            accumulateSpectrum (job.result.data() + (std::size_t) cell.output * bins,
                                history.data() + ((std::size_t) cell.input * historyPartitions + slot) * bins,
                                coefficients.data() + cell.spectrumOffset + (std::size_t) p * bins);
                        }
                    job.usable = std::all_of (job.result.begin(), job.result.end(),
                        [] (Complex value) { return finite (value); });
                    completed.fetch_add (1, std::memory_order_relaxed);
                }
                // Final payload access precedes publication/recycling.
                int expected = queued;
                if (! job.status.compare_exchange_strong (expected, ready,
                        std::memory_order_release, std::memory_order_relaxed))
                    job.status.store (free, std::memory_order_release);
                read = (read + 1) % queueSize;
            }
        }
    };
    std::size_t workerAllocatedBytes = 0;
    std::unique_ptr<detail::MimoLongTail> longTail;
    // Last member is destroyed first: join before coefficients/history retire.
    std::unique_ptr<TailWorker> tailWorker;

    void clearHistory() noexcept
    {
        if (tailWorker) tailWorker->reset();
        if (longTail) longTail->reset();
        // Old spectra become logically invalid. Each new partition overwrites
        // its complete input before transform; reset cost must not scale with
        // a potentially 128 MiB prepared FIR/history allocation.
        validHistoryPartitions = 0;
        std::fill (pendingOutput.begin(), pendingOutput.end(), 0.0f);
        std::fill (overlap.begin(), overlap.end(), 0.0f);
        pendingSamples = historyWrite = 0;knownProgress=0;std::fill(knownSpectrum.begin(),knownSpectrum.end(),Complex{});
        fault = false;
    }

    bool renderPartition() noexcept
    {
        std::uint32_t nonzeroInputs = 0;
        for (int input = 0; input < inputs; ++input)
        {
            if (! activeInputs[(std::size_t) input])
                continue;
            const auto* samples = pendingInput.data() + input * partitionSize;
            // process() already validated every supplied lane, including lanes
            // without paths. Only exact +/-zero may skip a transform/product.
            if (std::all_of (samples, samples + partitionSize, [] (float value) { return value == 0.0f; }))
                continue;
            nonzeroInputs |= std::uint32_t { 1 } << input;
            for (int n = 0; n < partitionSize; ++n)
                scratch[(std::size_t) n] = Complex (samples[n], 0.0f);
            std::fill (scratch.begin() + partitionSize, scratch.end(), Complex {});
            transform.perform (scratch.data(), false,spreadSerialWork);
            auto* destination = history.data()
                + ((std::size_t) input * historyPartitions + historyWrite) * bins;
            for (int k = 0; k < bins; ++k)
            {
                if (! finite (scratch[(std::size_t) k]))
                    return false;
                destination[k] = scratch[(std::size_t) k];
            }
        }

        historyNonzero[(std::size_t) historyWrite] = nonzeroInputs;
        validHistoryPartitions = std::min(historyPartitions, validHistoryPartitions + 1);
        auto* tailResult = tailWorker ? tailWorker->result() : nullptr;
        for (int output = 0; output < outputs; ++output)
        {
            // These lanes have no coefficient paths. Their prepared/reset
            // pending-output and overlap buffers stay exactly zero.
            if (! activeOutputs[(std::size_t) output])
                continue;
            auto* ready = pendingOutput.data() + output * partitionSize;
            auto* tail = overlap.data() + output * partitionSize;
            const auto calculate = [&] (bool useWorker,bool fullSerial=false) noexcept
            {
                std::fill (scratch.begin(), scratch.end(), Complex {});
                if(spreadSerialWork&&!fullSerial)std::copy_n(knownSpectrum.data()+(size_t)output*bins,bins,scratch.data());
                for (const auto& cell : cells)
                {
                    if (cell.output != output) continue;
                    for (int p = 0; p < cell.partitions; ++p)
                    {
                        if (cell.firstPartition + p >= validHistoryPartitions) break;
                        if(spreadSerialWork&&!fullSerial&&cell.firstPartition+p>0)continue;
                        if (useWorker && cell.firstPartition + p >= TailWorker::lookahead) break;
                        // Preserve original indices for omitted exact-zero prefixes.
                        int slot = historyWrite - (cell.firstPartition + p);
                        if (slot < 0) slot += historyPartitions;
                        if ((historyNonzero[(std::size_t) slot] & (std::uint32_t { 1 } << cell.input)) == 0) continue;
                        accumulateSpectrum (scratch.data(), history.data()
                            + ((std::size_t) cell.input * historyPartitions + slot) * bins,
                            coefficients.data() + cell.spectrumOffset + (std::size_t) p * bins);
                    }
                }
                if (useWorker)
                    for (int k = 0; k < bins; ++k)
                        scratch[(std::size_t) k] += tailResult->result[(std::size_t) output * bins + k];
                scratch[0].imag (0.0f);
                scratch[fftSize / 2].imag (0.0f);
                for (int k = 1; k < fftSize / 2; ++k)
                    scratch[(std::size_t) (fftSize - k)] = std::conj (scratch[(std::size_t) k]);
                transform.perform (scratch.data(), true,spreadSerialWork);
                for (int n = 0; n < partitionSize; ++n)
                    if (! std::isfinite (scratch[(std::size_t) n].real() + tail[n])
                        || ! std::isfinite (scratch[(std::size_t) (partitionSize + n)].real()))
                        return false;
                return true;
            };
            // Regrouping head/tail may overflow at pathological float magnitudes
            // even when serial interleaved cancellation is finite. Retry the
            // original order before latching a fault; overlap is still untouched.
            if (! calculate (tailResult != nullptr) && ! calculate (false,true))
                return false;
            for (int n = 0; n < partitionSize; ++n)
            {
                ready[n] = scratch[(std::size_t) n].real() + tail[n];
                tail[n] = scratch[(std::size_t) (partitionSize + n)].real();
            }
        }
        if (tailWorker) tailWorker->advance (history.data(), historyWrite, nonzeroInputs);
        if (++historyWrite == historyPartitions)
            historyWrite = 0;
        knownProgress=0;std::fill(knownSpectrum.begin(),knownSpectrum.end(),Complex{});
        return true;
    }
};

MimoConvolver::MimoConvolver() = default;
MimoConvolver::~MimoConvolver() = default;
MimoConvolver::MimoConvolver (MimoConvolver&&) noexcept = default;
MimoConvolver& MimoConvolver::operator= (MimoConvolver&&) noexcept = default;

bool MimoConvolver::prepare (int inputChannels, int outputChannels, int blockSize,
                             const std::vector<Path>& paths, std::string& error, bool enableMulticore,bool spreadSerialWork,TailPolicy tailPolicy)
{
    error.clear();
    const auto reject = [&error] (const char* reason) { error = reason; return false; };
    if (inputChannels < 1 || inputChannels > maxChannels || outputChannels < 1 || outputChannels > maxChannels)
        return reject ("MIMO convolution requires 1 to 32 input and output channels.");
    if (blockSize < 1 || blockSize > maxBlockSize)
        return reject ("MIMO convolution block capacity must be between 1 and 8192 samples.");
    if (paths.size() > (std::size_t) inputChannels * outputChannels)
        return reject ("MIMO convolution has more paths than matrix cells.");
    if(tailPolicy!=TailPolicy::automatic&&tailPolicy!=TailPolicy::uniform&&tailPolicy!=TailPolicy::medium)
        return reject("Invalid MIMO tail scheduling policy.");

    std::array<bool, maxChannels * maxChannels> occupied {};
    std::array<bool, maxChannels> activeInputs {}, activeOutputs {};
    std::size_t totalPartitions = 0;
    int longest = 0, active = 0;
    for (const auto& path : paths)
    {
        if (path.input < 0 || path.input >= inputChannels || path.output < 0 || path.output >= outputChannels)
            return reject ("MIMO convolution path index lies outside the configured matrix.");
        const auto cell = (std::size_t) (path.output * maxChannels + path.input);
        if (occupied[cell])
            return reject ("MIMO convolution contains duplicate matrix cells.");
        occupied[cell] = true;
        if (path.taps.size() > maxTapsPerPath)
            return reject ("MIMO convolution impulse exceeds the 524288-tap path limit.");
        int used = 0, first = -1;
        for (std::size_t n = 0; n < path.taps.size(); ++n)
        {
            if (! std::isfinite (path.taps[n]))
                return reject ("MIMO convolution coefficients must be finite.");
            if (path.taps[n] != 0.0f)
            {
                if (first < 0) first = (int) n;
                used = (int) n + 1;
            }
        }
        if (used != 0)
        {
            ++active;
            activeInputs[(std::size_t) path.input] = true;
            activeOutputs[(std::size_t) path.output] = true;
            longest = std::max (longest, used);
            totalPartitions += (std::size_t) ((used + partitionSize - 1) / partitionSize - first / partitionSize);
        }
    }

    const bool directOnly = longest <= 1;
    const int historyPartitions = std::max (1, (longest + partitionSize - 1) / partitionSize);
    const std::size_t coefficientCount = directOnly ? 0 : totalPartitions * bins;
    const std::size_t historyCount = directOnly ? 0 : (std::size_t) inputChannels * historyPartitions * bins;
    const std::size_t floatCount = (std::size_t) inputChannels * blockSize
        + (directOnly ? 0 : ((std::size_t) inputChannels + 2 * (std::size_t) outputChannels) * partitionSize);
    const std::size_t bytes = sizeof (State) + (std::size_t) active
        * (directOnly ? sizeof (State::DirectCell) : sizeof (State::Cell))
        + (coefficientCount + historyCount) * sizeof (Complex) + floatCount * sizeof (float)
        + (directOnly ? 0 : (std::size_t) historyPartitions * sizeof (std::uint32_t))
        + (spreadSerialWork&&!directOnly?(totalPartitions*sizeof(State::KnownWork)+(size_t)outputChannels*bins*sizeof(Complex)):0);
    if (bytes > maxBufferBytes)
        return reject ("MIMO convolution exceeds the 128 MiB buffer budget.");
    if (coefficientCount > maxComplexMultiplyAddsPerPartition)
        return reject ("MIMO convolution exceeds the per-partition multiply-add budget.");

    try
    {
        // Keep the explicit uniform serial/spread paths as exact fallback and
        // comparison oracles. For the longest automatic matrices, spend the
        // tail's existing causal delay on a cooperative nonuniform calendar.
        // Optional preparation failure/budget pressure retains that baseline.
        const int tailPartition=tailPolicy==TailPolicy::medium&&longest>2048?1024
            :tailPolicy==TailPolicy::automatic&&enableMulticore&&!spreadSerialWork
                &&longest>=131072&&coefficientCount>=131072?4096:0;
        if(tailPartition)
        {
            try
            {
                std::vector<Path> headPaths;headPaths.reserve(paths.size());
                for(const auto& path:paths)
                    headPaths.push_back({path.input,path.output,{path.taps.begin(),
                        path.taps.begin()+std::min(path.taps.size(),(size_t)(2*tailPartition))}});
                MimoConvolver head;std::string why;
                if(head.prepare(inputChannels,outputChannels,blockSize,headPaths,why,false,true,TailPolicy::uniform)
                    &&head.latencySamples()==partitionSize&&head.resources().allocatedBytes<maxBufferBytes)
                {
                    auto tail=detail::MimoLongTail::create(inputChannels,outputChannels,paths,
                        maxBufferBytes-head.resources().allocatedBytes,tailPartition);
                    if(tail)
                    {
                        auto& usage=head.state->usage;
                        usage.allocatedBytes+=tail->bytes();usage.activePaths=active;usage.longestImpulse=longest;
                        usage.longTailPartitionSize=tail->partitionSize();
                        usage.longTailComplexMacsPerCycle=tail->complexMacsPerCycle();
                        usage.longTailMaximumWorkUnitsPerCheckpoint=tail->maximumWorkUnitsPerCheckpoint();
                        head.state->longTail=std::move(tail);state.swap(head.state);return true;
                    }
                }
            }
            catch(const std::bad_alloc&) {} // Optional path; baseline remains transactional.
        }
        auto prepared = std::make_unique<State>();
        prepared->inputs = inputChannels;
        prepared->outputs = outputChannels;
        prepared->maximumBlock = blockSize;
        prepared->historyPartitions = historyPartitions;
        prepared->directOnly = directOnly;
        prepared->spreadSerialWork=spreadSerialWork&&!directOnly;
        if(prepared->spreadSerialWork){prepared->knownSpectrum.resize((size_t)outputChannels*bins);prepared->knownWork.reserve(totalPartitions);}
        prepared->activeInputs = activeInputs;
        prepared->activeOutputs = activeOutputs;
        prepared->usage = { bytes, coefficientCount, active, longest,
                            directOnly ? 0 : (int) std::count (activeInputs.begin(), activeInputs.end(), true),
                            directOnly ? 0 : (int) std::count (activeOutputs.begin(), activeOutputs.end(), true) };
        if (directOnly)
            prepared->directCells.reserve ((std::size_t) active);
        else
            prepared->cells.reserve ((std::size_t) active);
        prepared->coefficients.resize (coefficientCount);
        prepared->history.resize (historyCount);
        if (! directOnly) prepared->historyNonzero.resize ((std::size_t) historyPartitions);
        prepared->inputCopy.resize ((std::size_t) inputChannels * blockSize);
        if (! directOnly)
        {
            prepared->pendingInput.resize ((std::size_t) inputChannels * partitionSize);
            prepared->pendingOutput.resize ((std::size_t) outputChannels * partitionSize);
            prepared->overlap.resize ((std::size_t) outputChannels * partitionSize);
        }
        std::size_t offset = 0;
        for (const auto& path : paths)
        {
            int used = (int) path.taps.size();
            while (used > 0 && path.taps[(std::size_t) (used - 1)] == 0.0f)
                --used;
            if (used == 0)
                continue;
            if (directOnly)
            {
                prepared->directCells.push_back ({ path.input, path.output, path.taps.front() });
                continue;
            }
            int first = 0;
            while (first < used && path.taps[(std::size_t) first] == 0.0f) ++first;
            const int firstPartition = first / partitionSize;
            const int partitions = (used + partitionSize - 1) / partitionSize - firstPartition;
            prepared->cells.push_back ({ path.input, path.output, firstPartition, partitions, offset });
            for (int p = 0; p < partitions; ++p)
            {
                std::fill (prepared->scratch.begin(), prepared->scratch.end(), Complex {});
                const int sourceOffset = (firstPartition + p) * partitionSize;
                for (int n = 0; n < partitionSize && sourceOffset + n < used; ++n)
                    prepared->scratch[(std::size_t) n] = Complex (path.taps[(std::size_t) (sourceOffset + n)], 0.0f);
                prepared->transform.perform (prepared->scratch.data(), false);
                for (int k = 0; k < bins; ++k)
                {
                    if (! finite (prepared->scratch[(std::size_t) k]))
                        return reject ("MIMO convolution coefficient transform overflows float32.");
                    prepared->coefficients[offset++] = prepared->scratch[(std::size_t) k];
                }
            }
        }
        const auto workerBytes = sizeof (State::TailWorker) + historyCount * sizeof (Complex)
            + (std::size_t) historyPartitions * sizeof (std::uint32_t)
            + State::TailWorker::queueSize * (std::size_t) (inputChannels + outputChannels) * bins * sizeof (Complex);
        if(prepared->spreadSerialWork)for(int c=0;c<(int)prepared->cells.size();++c)
            for(int p=0;p<prepared->cells[(size_t)c].partitions;++p)
                if(prepared->cells[(size_t)c].firstPartition+p>0)prepared->knownWork.push_back({c,p});
        if (enableMulticore && !spreadSerialWork && ! directOnly && historyPartitions > State::TailWorker::lookahead
            && coefficientCount >= 131072 && bytes + workerBytes <= maxBufferBytes
            && std::thread::hardware_concurrency() > 1)
        {
            try
            {
                prepared->tailWorker = std::make_unique<State::TailWorker> (
                    inputChannels, outputChannels, historyPartitions, prepared->cells, prepared->coefficients);
                prepared->usage.allocatedBytes += workerBytes;
                prepared->workerAllocatedBytes = workerBytes;
            }
            catch (const std::system_error&) {} // Optional acceleration: retain valid serial FIR.
            catch (const std::bad_alloc&) {}
        }
        state.swap (prepared);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        return reject ("MIMO convolution could not allocate its prepared buffers.");
    }
}

void MimoConvolver::reset() noexcept
{
    if (state)
        state->clearHistory();
}

bool MimoConvolver::process (const float* const* inputs, int inputChannels,
                            float* const* outputs, int outputChannels, int numSamples) noexcept
{
    if (! state || inputChannels != state->inputs || outputChannels != state->outputs
        || numSamples < 0 || numSamples > state->maximumBlock)
        return false;
    if (numSamples == 0)
        return true;
    if (outputs == nullptr)
        return false;
    for (int output = 0; output < outputChannels; ++output)
    {
        if (outputs[output] == nullptr)
            return false;
        const auto begin = reinterpret_cast<std::uintptr_t> (outputs[output]);
        const auto length = (std::size_t) numSamples * sizeof (float);
        if (begin > std::numeric_limits<std::uintptr_t>::max() - length)
            return false;
        for (int other = 0; other < output; ++other)
        {
            const auto otherBegin = reinterpret_cast<std::uintptr_t> (outputs[other]);
            if (begin < otherBegin + length && otherBegin < begin + length)
                return false;
        }
    }
    auto& s = *state;
    const auto silence = [&] {
        for (int output = 0; output < outputChannels; ++output)
            std::fill_n (outputs[output], numSamples, 0.0f);
    };
    if (s.fault)
    {
        silence();
        return false;
    }
    // Snapshot all input lanes before writing any output lane, including when
    // input/output channel pointers alias in a rectangular graph.
    for (int input = 0; input < inputChannels; ++input)
    {
        auto* copied = s.inputCopy.data() + input * s.maximumBlock;
        const auto* source = inputs == nullptr ? nullptr : inputs[input];
        for (int n = 0; n < numSamples; ++n)
        {
            const float value = source == nullptr ? 0.0f : source[n];
            if (! std::isfinite (value))
            {
                s.fault = true;
                silence();
                return false;
            }
            copied[n] = value;
        }
    }
    if (s.directOnly)
    {
        for (int output = 0; output < outputChannels; ++output)
            std::fill_n (outputs[output], numSamples, 0.0f);
        for (const auto& cell : s.directCells)
        {
            const auto* source = s.inputCopy.data() + cell.input * s.maximumBlock;
            auto* destination = outputs[cell.output];
            for (int n = 0; n < numSamples; ++n)
                destination[n] += source[n] * cell.gain;
        }
        for (int output = 0; output < outputChannels; ++output)
            for (int n = 0; n < numSamples; ++n)
                if (! std::isfinite (outputs[output][n]))
                {
                    s.fault = true;
                    silence();
                    return false;
                }
        return true;
    }
    int consumed = 0;
    while (consumed < numSamples)
    {
        const int count = std::min (s.spreadSerialWork?64-s.pendingSamples%64:partitionSize - s.pendingSamples, numSamples - consumed);
        for (int output = 0; output < outputChannels; ++output)
            std::copy_n (s.pendingOutput.data() + output * partitionSize + s.pendingSamples,
                         count, outputs[output] + consumed);
        for (int input = 0; input < inputChannels; ++input)
            std::copy_n (s.inputCopy.data() + input * s.maximumBlock + consumed, count,
                         s.pendingInput.data() + input * partitionSize + s.pendingSamples);
        consumed += count;
        s.pendingSamples += count;
        if(s.spreadSerialWork&&s.pendingSamples%64==0)s.advanceKnown((s.knownWork.size()*(size_t)s.pendingSamples+partitionSize-1)/partitionSize);
        if (s.pendingSamples == partitionSize)
        {
            s.pendingSamples = 0;
            if (! s.renderPartition())
            {
                s.fault = true;
                silence();
                return false;
            }
        }
    }
    if(s.longTail&&!s.longTail->process(s.inputCopy.data(),s.maximumBlock,outputs,numSamples))
    {
        s.fault=true;silence();return false;
    }
    return true;
}

bool MimoConvolver::isPrepared() const noexcept { return state != nullptr; }
bool MimoConvolver::hasFault() const noexcept { return state && state->fault; }
int MimoConvolver::inputCount() const noexcept { return state ? state->inputs : 0; }
int MimoConvolver::outputCount() const noexcept { return state ? state->outputs : 0; }
int MimoConvolver::maximumBlockSize() const noexcept { return state ? state->maximumBlock : 0; }
int MimoConvolver::latencySamples() const noexcept { return state ? (state->directOnly ? 0 : partitionSize) : 0; }
MimoConvolver::Resources MimoConvolver::resources() const noexcept { return state ? state->usage : Resources {}; }
MimoConvolver::ExecutionStats MimoConvolver::executionStats() const noexcept
{
    if (! state) return {};
    if(state->longTail)
    {
        ExecutionStats result;result.longTailPartitionSize=state->longTail->partitionSize();
        result.longTailAllocatedBytes=state->longTail->bytes();return result;
    }
    if(!state->tailWorker)return {};
    const auto& worker = *state->tailWorker;
    return { worker.submitted, worker.completed.load (std::memory_order_relaxed),
             worker.consumed, worker.fallback, 1 };
}
void MimoConvolver::disableMulticore() noexcept
{
    if (! state || ! state->tailWorker) return;
    state->tailWorker.reset();
    state->usage.allocatedBytes -= state->workerAllocatedBytes;
    state->workerAllocatedBytes = 0;
}
} // namespace xtc::spatial
