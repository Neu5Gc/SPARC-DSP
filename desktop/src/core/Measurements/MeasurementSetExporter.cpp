#include "MeasurementSetExporter.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

namespace xtc::measurements
{
namespace
{
bool writeUint16Le (juce::OutputStream& stream, std::uint16_t value)
{
    const std::uint8_t bytes[] { (std::uint8_t) (value & 0xffu), (std::uint8_t) ((value >> 8u) & 0xffu) };
    return stream.write (bytes, sizeof (bytes));
}

bool writeUint32Le (juce::OutputStream& stream, std::uint32_t value)
{
    const std::uint8_t bytes[] {
        (std::uint8_t) (value & 0xffu), (std::uint8_t) ((value >> 8u) & 0xffu),
        (std::uint8_t) ((value >> 16u) & 0xffu), (std::uint8_t) ((value >> 24u) & 0xffu)
    };
    return stream.write (bytes, sizeof (bytes));
}

bool writeFloat32Le (juce::OutputStream& stream, float value)
{
    static_assert (sizeof (float) == sizeof (std::uint32_t));
    std::uint32_t bits = 0;
    std::memcpy (&bits, &value, sizeof (bits));
    return writeUint32Le (stream, bits);
}

const char* domainName (MeasurementTargetDomain domain) noexcept
{
    return domain == MeasurementTargetDomain::processorInput ? "processorInput" : "hardwareOutput";
}

const char* receiverName (MeasurementReceiverRole receiver) noexcept
{
    switch (receiver)
    {
        case MeasurementReceiverRole::leftEar: return "leftEar";
        case MeasurementReceiverRole::rightEar: return "rightEar";
        case MeasurementReceiverRole::omnidirectionalMicrophone: return "omnidirectionalMicrophone";
    }
    return "unknown";
}

const char* timingStatusName (AcousticTimingStatus status) noexcept
{
    switch (status)
    {
        case AcousticTimingStatus::legacyUnknown: return "legacyUnknown";
        case AcousticTimingStatus::valid: return "valid";
        case AcousticTimingStatus::referenceAligned: return "referenceAligned";
        case AcousticTimingStatus::invalid: return "invalid";
        case AcousticTimingStatus::unavailable: return "unavailable";
    }
    return "unknown";
}

const char* impulseWindowTypeName (ImpulseWindowType type) noexcept
{
    switch (type)
    {
        case ImpulseWindowType::off: return "off";
        case ImpulseWindowType::tukey025: return "tukey025";
    }
    return "unknown";
}

const char* impulseWindowReferenceModeName (ImpulseReferenceMode mode) noexcept
{
    switch (mode)
    {
        case ImpulseReferenceMode::irStart: return "irStart";
        case ImpulseReferenceMode::directPeak: return "directPeak";
        case ImpulseReferenceMode::manual: return "manual";
    }
    return "unknown";
}

juce::File uniqueSibling (const juce::File& target, const juce::String& suffix)
{
    return target.getSiblingFile (target.getFileName() + suffix).getNonexistentSibling (false);
}

bool moveExistingToBackup (const juce::File& target,
                           const juce::File& backup,
                           bool& hadExisting,
                           juce::String& error)
{
    hadExisting = target.existsAsFile();
    if (! hadExisting)
        return true;
    if (! target.moveFileTo (backup))
    {
        error = juce::String::fromUTF8 ("기존 파일을 백업하지 못했습니다: ") + target.getFullPathName();
        if (! target.existsAsFile() && backup.existsAsFile())
        {
            if (! backup.moveFileTo (target))
                error += juce::String::fromUTF8 (". 원본이 남아 있는 위치: ") + backup.getFullPathName();
        }
        return false;
    }
    return true;
}

bool restoreBackup (const juce::File& backup,
                    const juce::File& target,
                    bool hadExisting,
                    juce::String& recoveryError)
{
    if (target.exists() && (! target.existsAsFile() || ! target.deleteFile()))
    {
        recoveryError = juce::String::fromUTF8 ("저장하다 만 파일을 지우지 못했습니다: ") + target.getFullPathName();
        return false;
    }

    if (hadExisting)
    {
        if (! backup.existsAsFile() || ! backup.moveFileTo (target) || ! target.existsAsFile())
        {
            recoveryError = juce::String::fromUTF8 ("이전 파일을 되돌리지 못했습니다. 백업 위치: ") + backup.getFullPathName();
            return false;
        }
    }

    return ! target.exists() || hadExisting;
}
}

bool MeasurementSetExporter::exportSelected (const MeasurementResultSet& results,
                                              const juce::File& requestedTarget,
                                              juce::String& error,
                                              MeasurementSetExportMetadata metadata)
{
    const auto selected = results.selectedPathsInExportOrder();
    if (selected.empty())
    {
        error = juce::String::fromUTF8 ("내보낼 응답을 선택하세요.");
        return false;
    }

    const auto sampleRate = selected.front().sampleRate;
    int sampleCount = 0;
    for (const auto& path : selected)
    {
        if (! std::isfinite (path.sampleRate) || path.sampleRate <= 0.0
            || std::abs (path.sampleRate - sampleRate) > 0.5)
        {
            error = juce::String::fromUTF8 ("선택한 응답의 샘플레이트가 서로 다르거나 올바르지 않습니다.");
            return false;
        }
        if (path.impulseSamples.empty() || path.stableLabel.isEmpty())
        {
            error = juce::String::fromUTF8 ("선택한 응답 중에 임펄스가 없는 것이 있습니다.");
            return false;
        }
        for (const auto sample : path.impulseSamples)
            if (! std::isfinite (sample))
            {
                error = juce::String::fromUTF8 ("선택한 응답에 잘못된 샘플 값이 있습니다. 다시 측정하세요.");
                return false;
            }
        sampleCount = std::max (sampleCount, (int) path.impulseSamples.size());
    }

    const auto roundedSampleRate = std::llround (sampleRate);
    if (roundedSampleRate <= 0 || (double) roundedSampleRate != sampleRate
        || (std::uint64_t) roundedSampleRate > std::numeric_limits<std::uint32_t>::max())
    {
        error = juce::String::fromUTF8 ("선택한 응답의 샘플레이트를 WAV로 저장할 수 없습니다.");
        return false;
    }

    auto wavTarget = requestedTarget;
    if (! wavTarget.hasFileExtension (".wav"))
        wavTarget = wavTarget.withFileExtension (".wav");
    if (! wavTarget.getParentDirectory().exists() && ! wavTarget.getParentDirectory().createDirectory())
    {
        error = juce::String::fromUTF8 ("저장할 폴더를 만들 수 없습니다. 다른 위치에 저장하세요.");
        return false;
    }

    const auto sidecarTarget = wavTarget.getSiblingFile (wavTarget.getFileNameWithoutExtension() + ".json");
    if ((wavTarget.exists() && ! wavTarget.existsAsFile())
        || (sidecarTarget.exists() && ! sidecarTarget.existsAsFile()))
    {
        error = juce::String::fromUTF8 ("같은 이름의 폴더가 있습니다. 다른 이름으로 저장하세요.");
        return false;
    }
    const auto temporaryWav = uniqueSibling (wavTarget, ".tmp");
    const auto temporaryJson = uniqueSibling (sidecarTarget, ".tmp");

    const auto channelCount = (int) selected.size();
    const auto bytesPerFrame = (std::uint64_t) channelCount * sizeof (float);
    const auto dataBytes = (std::uint64_t) sampleCount * bytesPerFrame;
    if (dataBytes > std::numeric_limits<std::uint32_t>::max() - 36u)
    {
        error = juce::String::fromUTF8 ("선택한 응답이 WAV 한 개에 담기에 너무 큽니다. 나누어 저장하세요.");
        return false;
    }
    const auto byteRate = (std::uint64_t) roundedSampleRate * bytesPerFrame;
    if (bytesPerFrame > std::numeric_limits<std::uint16_t>::max()
        || byteRate > std::numeric_limits<std::uint32_t>::max())
    {
        error = juce::String::fromUTF8 ("선택한 응답이 WAV 한 개에 담기에 너무 많습니다. 나누어 저장하세요.");
        return false;
    }
    auto stream = temporaryWav.createOutputStream();
    if (stream == nullptr)
    {
        error = juce::String::fromUTF8 ("파일을 만들 수 없습니다. 저장 위치의 쓰기 권한을 확인하세요.");
        return false;
    }
    auto writeSucceeded = stream->write ("RIFF", 4);
    writeSucceeded = writeUint32Le (*stream, (std::uint32_t) (36u + dataBytes)) && writeSucceeded;
    writeSucceeded = stream->write ("WAVEfmt ", 8) && writeSucceeded;
    writeSucceeded = writeUint32Le (*stream, 16u) && writeSucceeded;
    writeSucceeded = writeUint16Le (*stream, 3u) && writeSucceeded; // IEEE float
    writeSucceeded = writeUint16Le (*stream, (std::uint16_t) channelCount) && writeSucceeded;
    writeSucceeded = writeUint32Le (*stream, (std::uint32_t) roundedSampleRate) && writeSucceeded;
    writeSucceeded = writeUint32Le (*stream, (std::uint32_t) byteRate) && writeSucceeded;
    writeSucceeded = writeUint16Le (*stream, (std::uint16_t) bytesPerFrame) && writeSucceeded;
    writeSucceeded = writeUint16Le (*stream, 32u) && writeSucceeded;
    writeSucceeded = stream->write ("data", 4) && writeSucceeded;
    writeSucceeded = writeUint32Le (*stream, (std::uint32_t) dataBytes) && writeSucceeded;
    for (int sample = 0; sample < sampleCount; ++sample)
        for (const auto& path : selected)
            writeSucceeded = writeFloat32Le (*stream,
                                             sample < (int) path.impulseSamples.size()
                                                 ? path.impulseSamples[(size_t) sample] : 0.0f)
                          && writeSucceeded;
    stream->flush();
    const auto streamStatus = stream->getStatus();
    const auto streamPosition = stream->getPosition();
    stream.reset();
    const auto expectedWavBytes = (juce::int64) (44u + dataBytes);
    if (! writeSucceeded || streamStatus.failed()
        || streamPosition != expectedWavBytes
        || ! temporaryWav.existsAsFile()
        || temporaryWav.getSize() != expectedWavBytes)
    {
        temporaryWav.deleteFile();
        error = juce::String::fromUTF8 ("WAV를 쓰지 못했습니다. 디스크의 남은 공간을 확인하세요.");
        return false;
    }

    auto root = std::make_unique<juce::DynamicObject>();
    root->setProperty ("schema", "sparc-dsp-measurement-set-v2");
    root->setProperty ("sampleRate", sampleRate);
    root->setProperty ("sampleCount", sampleCount);
    root->setProperty ("wavFormat", "32-bit-ieee-float");
    const auto firstDomain = selected.front().key.target.domain;
    const auto mixedDomains = std::any_of (selected.begin(), selected.end(), [firstDomain] (const auto& path)
    {
        return path.key.target.domain != firstDomain;
    });
    root->setProperty ("injectionStage", mixedDomains ? "mixed" : domainName (firstDomain));
    if (metadata.timingReferenceOutputIndex >= 0)
        root->setProperty ("timingReferenceOutput", metadata.timingReferenceOutputIndex + 1);
    const auto hasReferenceDistance = metadata.timingReferenceDistanceMetres.has_value()
                                   && std::isfinite (*metadata.timingReferenceDistanceMetres)
                                   && *metadata.timingReferenceDistanceMetres >= 0.0;
    if (hasReferenceDistance)
        root->setProperty ("timingReferenceDistanceMetres", *metadata.timingReferenceDistanceMetres);
    juce::Array<juce::var> channels;
    for (int index = 0; index < channelCount; ++index)
    {
        const auto& path = selected[(size_t) index];
        auto channel = std::make_unique<juce::DynamicObject>();
        channel->setProperty ("wavChannel", index + 1);
        channel->setProperty ("targetDomain", domainName (path.key.target.domain));
        channel->setProperty ("targetLogicalIndex", path.key.target.logicalIndex);
        channel->setProperty ("receiverRole", receiverName (path.key.receiver));
        channel->setProperty ("physicalMicChannel", path.physicalMicChannel);
        channel->setProperty ("playbackOutputChannel", path.playbackOutputChannel);
        channel->setProperty ("routingOutputIndex", path.routingOutputIndex);
        channel->setProperty ("outputRole", toPersistentString (path.outputRole));
        channel->setProperty ("trOutput", isTrOutput (path.outputRole));
        channel->setProperty ("label", path.stableLabel);
        if (path.responseCalibrationIdentity.isNotEmpty())
            channel->setProperty ("responseCalibrationIdentity", path.responseCalibrationIdentity);
        if (path.validatedDirectPeakSample >= 0)
            channel->setProperty ("validatedDirectPeakSample", path.validatedDirectPeakSample);
        if (path.sweepRangeHz)
        {
            channel->setProperty ("sweepStartHz", (*path.sweepRangeHz)[0]);
            channel->setProperty ("sweepEndHz", (*path.sweepRangeHz)[1]);
        }
        const auto& timing = path.acousticTiming;
        if (timing.status != AcousticTimingStatus::legacyUnknown)
        {
            channel->setProperty ("timingStatus", timingStatusName (timing.status));
            if (timing.referenceOutputIndex >= 0)
                channel->setProperty ("timingReferenceOutput", timing.referenceOutputIndex + 1);
            if (timing.status == AcousticTimingStatus::referenceAligned)
                channel->setProperty ("timingReferenceOriginSample", timing.referenceOriginSample);
            else
            {
                channel->setProperty ("timingRelativeDelaySamples", timing.relativeDelaySamples);
                channel->setProperty ("timingRelativeDelayMs", timing.relativeDelayMs);
            }
            channel->setProperty ("timingConfidence", timing.confidence);
            channel->setProperty ("timingSnrDb", timing.snrDb);
            if (timing.clockDriftAvailable)
                channel->setProperty ("timingClockDriftPpm", timing.clockDriftPpm);
            if (timing.message.isNotEmpty())
                channel->setProperty ("timingMessage", timing.message);

            if (const auto relativeDistance = estimateSignedRelativeAcousticDistanceMetres (timing))
                channel->setProperty ("timingRelativeDistanceMetres", *relativeDistance);
            if (hasReferenceDistance)
                if (const auto targetDistance = estimateTargetAcousticDistanceMetres (
                        timing, metadata.timingReferenceOutputIndex, *metadata.timingReferenceDistanceMetres))
                    channel->setProperty ("timingEstimatedTargetDistanceMetres", *targetDistance);
        }
        if (path.impulseWindow.type != ImpulseWindowType::off)
        {
            channel->setProperty ("impulseWindowType", impulseWindowTypeName (path.impulseWindow.type));
            channel->setProperty ("impulseWindowReferenceMode",
                                  impulseWindowReferenceModeName (path.impulseWindow.referenceMode));
            channel->setProperty ("impulseWindowReferenceSample", path.impulseWindow.referenceSample);
            channel->setProperty ("impulseWindowLeftMs", path.impulseWindow.leftMs);
            channel->setProperty ("impulseWindowRightMs", path.impulseWindow.rightMs);

            auto irStart = ImpulseIrStartEstimate {};
            if (path.impulseWindow.referenceMode == ImpulseReferenceMode::irStart)
                irStart = findRewStyleIrStart (
                    path.impulseSamples, path.validatedDirectPeakSample, path.sampleRate);
            auto resolvedSettings = path.impulseWindow;
            resolvedSettings.referenceSample = resolveImpulseWindowReference (
                resolvedSettings, irStart.reliable ? irStart.sample : -1, path.validatedDirectPeakSample);
            const auto resolvedWindow = buildImpulseWindow (
                (int) path.impulseSamples.size(), path.sampleRate, resolvedSettings);
            if (resolvedWindow.isEnabled())
            {
                channel->setProperty ("impulseWindowResolvedReferenceSample",
                                      resolvedWindow.referenceSample);
                channel->setProperty ("impulseWindowLeftBoundarySample",
                                      resolvedWindow.leftBoundarySample);
                channel->setProperty ("impulseWindowRightBoundarySample",
                                      resolvedWindow.rightBoundarySample);
                channel->setProperty ("impulseWindowMinimumValidFrequencyHz",
                                      resolvedWindow.minimumValidFrequencyHz);
            }
            else
            {
                const auto warning = irStart.warning.isNotEmpty()
                    ? irStart.warning
                    : juce::String ("Impulse window could not be resolved from the stored path metadata.");
                channel->setProperty ("impulseWindowResolutionWarning", warning);
            }
        }
        channels.add (juce::var (channel.release()));
    }
    root->setProperty ("channels", juce::var (channels));
    if (! temporaryJson.replaceWithText (juce::JSON::toString (juce::var (root.release()), true)))
    {
        temporaryWav.deleteFile();
        error = juce::String::fromUTF8 ("JSON을 쓰지 못했습니다. 디스크의 남은 공간을 확인하세요.");
        return false;
    }

    const auto wavBackup = uniqueSibling (wavTarget, ".backup");
    const auto jsonBackup = uniqueSibling (sidecarTarget, ".backup");
    auto hadWav = false;
    auto hadJson = false;
    if (! moveExistingToBackup (wavTarget, wavBackup, hadWav, error))
    {
        temporaryWav.deleteFile();
        temporaryJson.deleteFile();
        return false;
    }
    if (! moveExistingToBackup (sidecarTarget, jsonBackup, hadJson, error))
    {
        const auto backupError = error;
        juce::String recoveryError;
        if (restoreBackup (wavBackup, wavTarget, hadWav, recoveryError))
        {
            temporaryWav.deleteFile();
            temporaryJson.deleteFile();
        }
        else
        {
            error = backupError + ". " + recoveryError
                  + juce::String::fromUTF8 (". 임시 파일 위치: ") + temporaryWav.getFullPathName()
                  + " and " + temporaryJson.getFullPathName();
        }
        return false;
    }

    const auto wavPublished = temporaryWav.moveFileTo (wavTarget);
    const auto jsonPublished = wavPublished && temporaryJson.moveFileTo (sidecarTarget);
    if (! wavPublished || ! jsonPublished)
    {
        juce::String wavRecoveryError;
        juce::String jsonRecoveryError;
        const auto wavRestored = restoreBackup (wavBackup, wavTarget, hadWav, wavRecoveryError);
        const auto jsonRestored = restoreBackup (jsonBackup, sidecarTarget, hadJson, jsonRecoveryError);
        error = juce::String::fromUTF8 ("WAV와 JSON을 함께 저장하지 못했습니다.");
        if (wavRestored && jsonRestored)
        {
            temporaryWav.deleteFile();
            temporaryJson.deleteFile();
        }
        else
        {
            if (wavRecoveryError.isNotEmpty())
                error += " " + wavRecoveryError;
            if (jsonRecoveryError.isNotEmpty())
                error += " " + jsonRecoveryError;
            error += juce::String::fromUTF8 (" 백업 파일은 지우지 않았습니다.");
        }
        return false;
    }

    wavBackup.deleteFile();
    jsonBackup.deleteFile();
    error.clear();
    return true;
}
} // namespace xtc::measurements
