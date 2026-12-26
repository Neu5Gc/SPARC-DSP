#include "PreparedOutputMatrices.h"
#include "RendererOutputComposition.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <new>
#include <string>
#include <vector>

namespace xtc::spatial
{
juce::String matrixFirFileError(const juce::AudioFormatReader* reader,int channel)
{
    if(!reader)return juce::String::fromUTF8("FIR 파일을 읽을 수 없습니다. 파일 위치와 형식을 확인하세요.");
    if(reader->sampleRate!=48000.0)return juce::String::fromUTF8("FIR 파일의 샘플레이트가 다릅니다. 48 kHz 파일을 선택하세요.");
    if(reader->lengthInSamples<1)return juce::String::fromUTF8("FIR 파일이 비어 있습니다. 다른 파일을 선택하세요.");
    if(reader->lengthInSamples>MimoConvolver::maxTapsPerPath)
        return juce::String::fromUTF8("FIR이 너무 깁니다. ")+juce::String(MimoConvolver::maxTapsPerPath)
            +juce::String::fromUTF8("샘플 이하인 파일을 선택하세요.");
    if(reader->numChannels<1||reader->numChannels>64)return juce::String::fromUTF8("FIR은 1~64채널 파일을 선택하세요.");
    if(channel<0||channel>=(int)reader->numChannels)
        return juce::String::fromUTF8("선택한 채널이 없습니다. 파일의 1~")+juce::String((int)reader->numChannels)
            +juce::String::fromUTF8("번 채널 중에서 선택하세요.");
    return {};
}

juce::String matrixFirStageError(const std::string& reason)
{
    if(reason.find("buffer budget")!=std::string::npos)
        return juce::String::fromUTF8("FIR 처리 메모리 한도(")
            +juce::String((int)(PreparedBusStage::maxStageBufferBytes/(1024u*1024u)))
            +juce::String::fromUTF8(" MiB)를 초과했습니다. 필터 길이나 연결 수를 줄이세요.");
    if(reason.find("could not allocate")!=std::string::npos)
        return juce::String::fromUTF8("FIR 처리 메모리가 부족합니다. 필터 길이나 연결 수를 줄이세요.");
    return juce::String(reason);
}

namespace
{
constexpr std::size_t maximumImportedTapBytes = 64u * 1024u * 1024u;

std::vector<SpatialOutputRoute> middleRoutes(const SpatialConfiguration& config)
{
    if(config.rendererMode!=RendererMode::legacy||!config.projectWorkflow||config.enabled)return config.spatialToVirtual;
    std::vector<SpatialOutputRoute> direct;
    direct.reserve(outputRoutingWidth);
    for(int lane=0;lane<outputRoutingWidth;++lane)direct.push_back({lane,lane,1.0f});
    return direct;
}

bool decodeRoutes (const std::vector<SpatialOutputRoute>& routes, int outputCount,
                   juce::AudioFormatManager& formats, std::size_t& importedBytes,
                   std::vector<MimoConvolver::Path>& paths, juce::String& error,
                   const std::function<bool()>& cancelled)
{
    if (routes.size() > (std::size_t) outputRoutingWidth * (std::size_t) outputCount)
    {
        error = "Output matrix exceeds its route capacity.";
        return false;
    }
    std::array<bool, outputRoutingWidth * outputRoutingWidth> seen {};
    paths.reserve (routes.size());
    for (const auto& route : routes)
    {
        if (cancelled && cancelled())
        {
            error = "Output matrix preparation was superseded.";
            return false;
        }
        if (route.input < 0 || route.input >= outputRoutingWidth
            || route.output < 0 || route.output >= outputCount
            || ! std::isfinite (route.gain) || std::abs (route.gain) > 4.0f
            || route.impulseChannel < 0 || route.impulseChannel > 63)
        {
            error = "Output matrix has an invalid route, gain or FIR channel.";
            return false;
        }
        const auto index = (std::size_t) route.output * outputRoutingWidth
                         + (std::size_t) route.input;
        if (seen[index])
        {
            error = "Output matrix contains a duplicate cell.";
            return false;
        }
        seen[index] = true;

        MimoConvolver::Path path;
        path.input = route.input;
        path.output = route.output;
        if (route.impulseFile.isEmpty())
        {
            path.taps.push_back (route.gain);
            paths.push_back (std::move (path));
            continue;
        }

        const juce::File file (route.impulseFile);
        if (! file.hasFileExtension ("wav"))
        {
            error = juce::String::fromUTF8("출력 FIR은 WAV 파일을 선택하세요.\n") + route.impulseFile;
            return false;
        }
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (const auto why=matrixFirFileError(reader.get(),route.impulseChannel);why.isNotEmpty())
        {
            error = why+"\n"+route.impulseFile;
            return false;
        }
        const auto bytes = (std::size_t) reader->lengthInSamples * sizeof (float);
        if (bytes > maximumImportedTapBytes - importedBytes)
        {
            error = juce::String::fromUTF8("출력 FIR 계수 메모리 한도(64 MiB)를 초과했습니다. 필터 길이나 연결 수를 줄이세요.");
            return false;
        }
        importedBytes += bytes;
        path.taps.resize ((std::size_t) reader->lengthInSamples);
        juce::AudioBuffer<float> chunk ((int) reader->numChannels, 4096);
        for (int offset = 0; offset < (int) path.taps.size(); offset += 4096)
        {
            if (cancelled && cancelled())
            {
                error = "Output matrix preparation was superseded.";
                return false;
            }
            const int count = std::min (4096, (int) path.taps.size() - offset);
            if (! reader->read (chunk.getArrayOfWritePointers(), chunk.getNumChannels(), offset, count))
            {
                error = juce::String::fromUTF8("출력 FIR을 읽지 못했습니다. WAV 파일을 확인하세요.\n") + route.impulseFile;
                return false;
            }
            const auto* selected = chunk.getReadPointer (route.impulseChannel);
            for (int n = 0; n < count; ++n)
            {
                const float value = selected[n] * route.gain;
                if (! std::isfinite (value))
                {
                    error = "Output matrix FIR contains a non-finite coefficient: " + route.impulseFile;
                    return false;
                }
                path.taps[(std::size_t) (offset + n)] = value;
            }
        }
        paths.push_back (std::move (path));
    }
    return true;
}
} // namespace

struct PreparedOutputMatrices::State
{
    PreparedBusStage c, d;
    SpatialConfiguration configuration;
    std::shared_ptr<const OutputMatrixFilters> filters;
    juce::AudioBuffer<float> intermediate, rendered;
    int outputs = 0, block = 0, latency = 0, warmup = 0;
    float bypassGain = 1.0f;
    bool composed = false;
    juce::AudioBuffer<float> alignment;
    int alignmentPosition=0, alignmentSamples=0;
};

PreparedOutputMatrices::PreparedOutputMatrices() = default;
PreparedOutputMatrices::~PreparedOutputMatrices() = default;
PreparedOutputMatrices::PreparedOutputMatrices (PreparedOutputMatrices&&) noexcept = default;
PreparedOutputMatrices& PreparedOutputMatrices::operator= (PreparedOutputMatrices&&) noexcept = default;

bool PreparedOutputMatrices::validateFilters (const SpatialConfiguration& config, int outputs,
                                              const OutputMatrixFilters& filters, juce::String& error)
{
    std::size_t bytes = 0;
    const auto validate = [&] (const auto& routes, const auto& paths, int count)
    {
        if (routes.size() != paths.size() || routes.size() > (std::size_t) outputRoutingWidth * count)
            return false;
        std::array<bool, outputRoutingWidth * outputRoutingWidth> seen {};
        for (std::size_t i = 0; i < routes.size(); ++i)
        {
            const auto& route = routes[i]; const auto& path = paths[i];
            if (path.input != route.input || path.output != route.output
                || path.input < 0 || path.input >= outputRoutingWidth || path.output < 0 || path.output >= count
                || !std::isfinite(route.gain) || std::abs(route.gain) > 4.0f
                || route.impulseChannel < 0 || route.impulseChannel > 63
                || path.taps.empty() || path.taps.size() > MimoConvolver::maxTapsPerPath)
                return false;
            const auto cell = (std::size_t) path.output * outputRoutingWidth + path.input;
            if (seen[cell]) return false;
            seen[cell] = true;
            const auto tapBytes = path.taps.size() * sizeof(float);
            if (tapBytes > maximumImportedTapBytes - bytes) return false;
            bytes += tapBytes;
            if (route.impulseFile.isEmpty() && (path.taps.size() != 1 || path.taps[0] != route.gain)) return false;
            for (auto value : path.taps) if (!std::isfinite(value)) return false;
        }
        return true;
    };
    if (!config.explicitOutputRouting || outputs < 1 || outputs > outputRoutingWidth
        || !validate(middleRoutes(config), filters.c, outputRoutingWidth)
        || !validate(config.virtualToHardware, filters.d, outputs))
    {
        error = "Exact output matrix coefficients disagree with their routes or exceed the FIR budget.";
        return false;
    }
    return true;
}

bool PreparedOutputMatrices::prepare (const SpatialConfiguration& configuration,
                                      int hardwareOutputs, int maximumBlockSize,
                                      juce::String& error,
                                      const std::function<bool()>& cancelled,
                                      std::shared_ptr<const OutputMatrixFilters> exactFilters)
{
    error.clear();
    if (!std::isfinite(configuration.spatialBypassGainDb)
        || configuration.spatialBypassGainDb < -24.0 || configuration.spatialBypassGainDb > 12.0)
    {
        error = "Bypass gain offset must be -24 to +12 dB.";
        return false;
    }
    if (! configuration.explicitOutputRouting)
    {
        error = "Explicit output routing must be migrated before preparing C/D matrices.";
        return false;
    }
    if (hardwareOutputs < 1 || hardwareOutputs > outputRoutingWidth
        || maximumBlockSize < 1 || maximumBlockSize > MimoConvolver::maxBlockSize)
    {
        error = "Output matrices require 1-32 hardware channels and a 1-8192-sample block.";
        return false;
    }
    try
    {
        auto candidate = std::make_unique<State>();
        candidate->configuration = configuration;
        candidate->bypassGain = configuration.enabled ? 1.0f
            : juce::Decibels::decibelsToGain((float)configuration.spatialBypassGainDb);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::size_t importedBytes = 0;
        PreparedBusStage::Design c, d;
        c.mode = d.mode = PreparedBusStage::Mode::routingOnly;
        c.inputChannels = c.outputChannels = outputRoutingWidth;
        d.inputChannels = outputRoutingWidth;
        d.outputChannels = hardwareOutputs;
        if (!exactFilters)
        {
            auto decoded = std::make_shared<OutputMatrixFilters>();
            if (! decodeRoutes (middleRoutes(configuration), c.outputChannels, formats,
                                importedBytes, decoded->c, error, cancelled)
                || ! decodeRoutes (configuration.virtualToHardware, d.outputChannels, formats,
                                   importedBytes, decoded->d, error, cancelled))
                return false;
            exactFilters = std::move(decoded);
        }
        if (!validateFilters(configuration, hardwareOutputs, *exactFilters, error)) return false;
        candidate->filters = std::move(exactFilters);
        candidate->composed=configuration.rendererMode!=RendererMode::legacy;
        if(candidate->composed)
        {
            if(!composeRendererOutputs(*candidate->filters,d.routes,error,cancelled))return false;
        }
        else {c.routes=candidate->filters->c;d.routes=candidate->filters->d;}

        std::string stageError;
        if (cancelled && cancelled())
        {
            error = "Output matrix preparation was superseded.";
            return false;
        }
        if (!candidate->composed && ! candidate->c.prepare (std::move (c), maximumBlockSize, nullptr, stageError))
        {
            error = juce::String::fromUTF8("BUS1 → BUS2\n") + matrixFirStageError(stageError);
            return false;
        }
        if (cancelled && cancelled())
        {
            error = "Output matrix preparation was superseded.";
            return false;
        }
        if (! candidate->d.prepare (std::move (d), maximumBlockSize, nullptr, stageError))
        {
            error = juce::String::fromUTF8("하드웨어 출력\n") + matrixFirStageError(stageError);
            return false;
        }
        if (cancelled && cancelled())
        {
            error = "Output matrix preparation was superseded.";
            return false;
        }
        if(!candidate->composed)candidate->intermediate.setSize (outputRoutingWidth, maximumBlockSize, false, true, true);
        candidate->rendered.setSize (hardwareOutputs, maximumBlockSize, false, true, true);
        candidate->outputs = hardwareOutputs;
        candidate->block = maximumBlockSize;
        candidate->latency = candidate->c.latencySamples() + candidate->d.latencySamples();
        if(candidate->composed)
        {
            const auto delay=[](const auto& paths){return std::any_of(paths.begin(),paths.end(),[](const auto& p){return p.taps.size()>1&&std::any_of(p.taps.begin()+1,p.taps.end(),[](float v){return v!=0.f;});})?MimoConvolver::partitionSize:0;};
            candidate->latency=delay(candidate->filters->c)+delay(candidate->filters->d);
            candidate->alignmentSamples=candidate->latency-candidate->d.latencySamples();
            if(candidate->alignmentSamples<0){error="Composed room/output latency exceeds its original cascade.";return false;}
            candidate->alignment.setSize(hardwareOutputs,candidate->alignmentSamples+1);
            candidate->alignment.clear();
        }
        // FFT latency alone does not fill a delayed or long-tail FIR. Both
        // stages need the whole cascade's input history before fading the old
        // output away, including pure delays at the last tap.
        candidate->warmup = candidate->latency
            + std::max(0, candidate->c.diagnostics().firstMatrix.longestImpulse - 1)
            + std::max(0, candidate->d.diagnostics().firstMatrix.longestImpulse - 1);
        state.swap (candidate);
        invalidCallFault = false;
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = juce::String::fromUTF8("출력 FIR 메모리가 부족합니다. 필터 길이나 연결 수를 줄이세요.");
        return false;
    }
}

bool PreparedOutputMatrices::process (const float* const* feeds, int samples) noexcept
{
    if (! state || samples < 0 || samples > state->block)
    {
        invalidCallFault = true;
        return false;
    }
    if (samples == 0)
        return true;
    if (invalidCallFault || state->c.hasFault() || state->d.hasFault())
    {
        state->rendered.clear (0, samples);
        return false;
    }
    if ((!state->composed && ! state->c.process (feeds, outputRoutingWidth,
                            state->intermediate.getArrayOfWritePointers(),
                            outputRoutingWidth, samples))
        || ! state->d.process (state->composed?feeds:state->intermediate.getArrayOfReadPointers(),
                               outputRoutingWidth, state->rendered.getArrayOfWritePointers(),
                               state->outputs, samples))
    {
        state->rendered.clear (0, samples);
        return false;
    }
    if(state->alignmentSamples>0)
    {
        const int ring=state->alignmentSamples+1;
        for(int n=0;n<samples;++n)
        {
            const int read=(state->alignmentPosition+1)%ring;
            for(int ch=0;ch<state->outputs;++ch)
            {
                state->alignment.setSample(ch,state->alignmentPosition,state->rendered.getSample(ch,n));
                state->rendered.setSample(ch,n,state->alignment.getSample(ch,read));
            }
            state->alignmentPosition=read;
        }
    }
    // C/D are linear. Applying the common bypass offset here is equivalent
    // to scaling BUS2 before D; final hardware DSP/protection still follows.
    // The existing version crossfade transitions gain edits without RT setup.
    if(state->bypassGain != 1.0f)state->rendered.applyGain(0,samples,state->bypassGain);
    return true;
}

const juce::AudioBuffer<float>& PreparedOutputMatrices::output() const noexcept
{ return state ? state->rendered : emptyOutput; }
int PreparedOutputMatrices::latencySamples() const noexcept { return state ? state->latency : 0; }
int PreparedOutputMatrices::warmupSamples() const noexcept { return state ? state->warmup : 0; }
std::shared_ptr<const OutputMatrixFilters> PreparedOutputMatrices::filters() const noexcept
{ return state ? state->filters : nullptr; }
const SpatialConfiguration& PreparedOutputMatrices::configuration() const noexcept
{
    static const SpatialConfiguration empty;
    return state ? state->configuration : empty;
}
int PreparedOutputMatrices::outputCount() const noexcept { return state ? state->outputs : 0; }
int PreparedOutputMatrices::maximumBlockSize() const noexcept { return state ? state->block : 0; }
bool PreparedOutputMatrices::hasFault() const noexcept
{ return invalidCallFault || (state && (state->c.hasFault() || state->d.hasFault())); }
bool PreparedOutputMatrices::isPrepared() const noexcept { return state != nullptr; }
void PreparedOutputMatrices::reset() noexcept
{
    invalidCallFault = false;
    if (! state) return;
    state->c.reset();
    state->d.reset();
    state->intermediate.clear();
    state->rendered.clear();
    state->alignment.clear();state->alignmentPosition=0;
}
} // namespace xtc::spatial
