#include "RoomCorrectionApplyRequest.h"
#include "Measurements/RoomCorrectionPrediction.h"

#include "Measurements/OmnidirectionalMeasurementPolicy.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace xtc::measurements
{
namespace
{
// JUCE can turn a malformed number (e.g. -.5) into a valid-looking gain.
// Check the original tokens before conversion, leaving structure to JUCE.
bool isJsonNumber (std::string_view token)
{
    const auto take = [&] (char c)
    {
        if (! token.starts_with (c)) return false;
        token.remove_prefix (1);
        return true;
    };
    const auto digits = [&]
    {
        const auto before = token.size();
        while (! token.empty() && token.front() >= '0' && token.front() <= '9')
            token.remove_prefix (1);
        return token.size() != before;
    };

    take ('-');
    if (! take ('0') && ! digits()) return false;
    if (take ('.') && ! digits()) return false;
    if (take ('e') || take ('E'))
    {
        if (! take ('+')) take ('-');
        if (! digits()) return false;
    }
    return token.empty();
}

bool hasValidRequestTokens (const juce::String& json)
{
    const std::string_view text (json.toRawUTF8());
    constexpr auto whitespace = " \t\r\n";
    auto i = text.find_first_not_of (whitespace);
    if (i == text.npos || text[i] != '{') return false;

    int depth = 0;
    while (i < text.size())
    {
        const auto c = text[i++];
        if (c == '"')
        {
            while (i < text.size() && text[i] != '"')
                if (text[i++] == '\\') ++i;
            if (i >= text.size()) return false;
            ++i;
        }
        else if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']')
        {
            if (--depth == 0) return text.find_first_not_of (whitespace, i) == text.npos;
        }
        else if (c != ',' && c != ':' && c != ' ' && c != '\t' && c != '\r' && c != '\n')
        {
            const auto end = text.find_first_of (" \t\r\n,]}", i);
            if (end == text.npos) return false;
            const auto token = text.substr (i - 1, end - (i - 1));
            if (token != "true" && token != "false" && token != "null" && ! isJsonNumber (token))
                return false;
            i = end;
        }
    }
    return false;
}

bool publishJsonAtomically (const juce::File& target,
                            const juce::String& json,
                            const juce::String& description,
                            juce::String& error)
{
    if ((target.exists() && ! target.existsAsFile())
        || (! target.getParentDirectory().exists()
            && ! target.getParentDirectory().createDirectory()))
    {
        error = "Could not access the " + description + " directory.";
        return false;
    }

    const auto temporary = target
        .getSiblingFile (target.getFileName() + ".tmp")
        .getNonexistentSibling (false);
    if (! temporary.replaceWithText (json))
    {
        error = "Could not write the temporary " + description + ".";
        return false;
    }

    const auto published = target.existsAsFile()
        ? temporary.replaceFileIn (target)
        : temporary.moveFileTo (target);
    if (! published)
    {
        temporary.deleteFile();
        error = "Could not publish the " + description + " atomically.";
        return false;
    }
    return true;
}

bool isKnownOutputRole (OutputRole role) noexcept
{
    switch (role)
    {
        case OutputRole::speaker:
        case OutputRole::lfe:
        case OutputRole::tr:
        case OutputRole::headphone:
        case OutputRole::custom:
        case OutputRole::none:
            return true;
    }
    return false;
}
} // namespace

static RoomCorrectionApplyValidation validateCandidates (
    const std::vector<RoomCorrectionApplyCandidate>& candidates,
    const RoomCorrectionTargetSnapshot& topology, bool worn)
{
    RoomCorrectionApplyValidation result;
    if (candidates.empty())
    {
        result.error = juce::String::fromUTF8 ("적용할 미리 보기가 없습니다. 출력을 포함하고 미리 보기를 생성하세요.");
        return result;
    }
    if (! std::isfinite (topology.sampleRate) || topology.sampleRate <= 0.0
        || topology.outputChannelCount <= 0
        || (int) topology.outputRoles.size() != topology.outputChannelCount)
    {
        result.error = juce::String::fromUTF8 ("현재 출력 구성을 확인할 수 없습니다. 재생 구성에서 출력을 확인하세요.");
        return result;
    }

    std::vector<int> assignedOutputs;
    for (const auto& candidate : candidates)
    {
        if (! candidate.previewValid
            || candidate.measurementRevision != candidate.previewSourceRevision)
        {
            result.error =
                juce::String::fromUTF8 ("포함한 모든 응답의 미리 보기를 다시 생성하세요.");
            return result;
        }
        if (candidate.capturedOutputChannelCount != topology.outputChannelCount
            || (int) candidate.capturedOutputRoles.size()
                   != candidate.capturedOutputChannelCount
            || candidate.capturedOutputRoles != topology.outputRoles)
        {
            result.error =
                juce::String::fromUTF8 ("측정한 뒤 출력 수나 역할이 바뀌었습니다. 다시 측정하세요.");
            return result;
        }
        if (! std::isfinite (candidate.measurementSampleRate)
            || ! std::isfinite (candidate.previewSampleRate)
            || std::abs (candidate.measurementSampleRate - topology.sampleRate) > 0.5
            || std::abs (candidate.previewSampleRate - topology.sampleRate) > 0.5)
        {
            result.error =
                juce::String::fromUTF8 ("측정과 현재 출력의 표본화율이 다릅니다. 48 kHz로 맞추고 다시 측정하세요.");
            return result;
        }
        if (! isUsableAcousticTiming (candidate.acousticTiming)
            || ! hasConsistentRelativeDelay (candidate.acousticTiming, candidate.measurementSampleRate)
            || (candidate.acousticTiming.status == AcousticTimingStatus::referenceAligned
                && candidate.measuredOutputRole != OutputRole::lfe)
            || ! std::isfinite (candidate.acousticTiming.relativeDelayMs)
            || ! juce::isPositiveAndBelow (
                candidate.acousticTiming.referenceOutputIndex,
                topology.outputChannelCount))
        {
            result.error =
                juce::String::fromUTF8 ("공통 타이밍 기준이 없는 측정이 있습니다. 같은 기준으로 다시 측정하세요.");
            return result;
        }

        const auto referenceOutput =
            candidate.acousticTiming.referenceOutputIndex;
        const auto referenceRole = topology.outputRoles[(size_t) referenceOutput];
        if (worn ? candidate.measuredOutputRole != OutputRole::lfe || referenceRole != OutputRole::headphone
                 : ! omnidirectionalPolicyForRole (referenceRole).allowTimingReference)
        {
            result.error =
                juce::String::fromUTF8 ("타이밍 기준 출력의 역할을 기준으로 쓸 수 없습니다. 스피커를 기준으로 다시 측정하세요.");
            return result;
        }
        if (result.sharedTimingReferenceOutput >= 0
            && result.sharedTimingReferenceOutput != referenceOutput)
        {
            result.error =
                juce::String::fromUTF8 ("포함한 측정의 타이밍 기준이 서로 다릅니다. 같은 기준으로 다시 측정하세요.");
            return result;
        }
        result.sharedTimingReferenceOutput = referenceOutput;

        if (! juce::isPositiveAndBelow (
                candidate.outputChannel, topology.outputChannelCount))
        {
            result.error =
                "A measured output no longer exists in the active topology.";
            return result;
        }
        if (std::find (assignedOutputs.begin(), assignedOutputs.end(),
                       candidate.outputChannel) != assignedOutputs.end())
        {
            result.error =
                juce::String::fromUTF8 ("같은 출력의 응답이 둘 이상 포함되었습니다. 하나만 포함하세요.");
            return result;
        }
        assignedOutputs.push_back (candidate.outputChannel);

        const auto activeRole =
            topology.outputRoles[(size_t) candidate.outputChannel];
        if (activeRole != candidate.measuredOutputRole)
        {
            result.error =
                juce::String::fromUTF8 ("측정한 뒤 출력 역할이 바뀌었습니다. 다시 측정하세요.");
            return result;
        }
        const auto& rolePolicy = omnidirectionalPolicyForRole (activeRole);
        if (! rolePolicy.allowCorrection)
        {
            result.error =
                juce::String::fromUTF8 ("룸 보정을 적용할 수 없는 역할의 출력이 포함되었습니다. 포함을 해제하세요.");
            return result;
        }
        if (rolePolicy.requireExplicitConfirmation
            && ! candidate.restrictedRoleExplicitlyAuthorised)
        {
            result.error =
                "A restricted TR/Headphone output was not explicitly authorised.";
            return result;
        }
        if (! std::isfinite (candidate.appliedDelayMs)
            || candidate.appliedDelayMs < 0.0
            || candidate.appliedDelayMs > maximumRoomCorrectionDelayMs)
        {
            result.error = "A generated alignment delay is invalid.";
            return result;
        }
    }

    result.valid = true;
    return result;
}

RoomCorrectionApplyValidation validateRoomCorrectionApplyCandidates (
    const std::vector<RoomCorrectionApplyCandidate>& candidates, const RoomCorrectionTargetSnapshot& topology)
{
    return validateCandidates (candidates, topology, false);
}

RoomCorrectionApplyValidation validateWornSubApplyCandidates (
    const std::vector<RoomCorrectionApplyCandidate>& candidates, const RoomCorrectionTargetSnapshot& topology)
{
    return validateCandidates (candidates, topology, true);
}

bool roomCorrectionApplyRequestMatchesTopology (
    const RoomCorrectionApplyRequest& request,
    const RoomCorrectionTargetSnapshot& topology,
    juce::String& error)
{
    if (! std::isfinite (request.sampleRate) || request.sampleRate <= 0.0
        || ! std::isfinite (topology.sampleRate) || topology.sampleRate <= 0.0
        || std::abs (request.sampleRate - topology.sampleRate) > 0.5
        || request.expectedOutputChannelCount <= 0
        || topology.outputChannelCount <= 0
        || (int) request.expectedOutputRoles.size()
               != request.expectedOutputChannelCount
        || (int) topology.outputRoles.size() != topology.outputChannelCount
        || request.expectedOutputChannelCount != topology.outputChannelCount
        || request.expectedOutputRoles != topology.outputRoles
        || request.expectedTopologyIdentifier.isEmpty()
        || topology.topologyIdentifier.isEmpty()
        || request.expectedTopologyIdentifier != topology.topologyIdentifier)
    {
        error = juce::String::fromUTF8 ("적용하기 전에 출력 구성이 바뀌었습니다. 보정을 다시 생성하세요.");
        return false;
    }

    error.clear();
    return true;
}

juce::File pendingRoomCorrectionRequestFile (const juce::File& sharedFilterDirectory)
{
    return sharedFilterDirectory.getChildFile ("pending-measurement-room-correction.json");
}

bool claimPendingRoomCorrectionApplyRequest (const juce::File& sharedFilterDirectory,
                                             juce::File& claimedRequestFile,
                                             juce::String& error)
{
    claimedRequestFile = juce::File{};
    error.clear();

    juce::Array<juce::File> inFlightFiles;
    sharedFilterDirectory.findChildFiles (
        inFlightFiles,
        juce::File::findFiles,
        false,
        "inflight-measurement-room-correction-*.json");
    juce::File oldestInFlight;
    for (const auto& candidate : inFlightFiles)
    {
        const auto candidateTime = candidate.getLastModificationTime().toMilliseconds();
        const auto oldestTime = oldestInFlight.getLastModificationTime().toMilliseconds();
        if (! oldestInFlight.existsAsFile()
            || candidateTime < oldestTime
            || (candidateTime == oldestTime
                && candidate.getFileName().compare (oldestInFlight.getFileName()) < 0))
            oldestInFlight = candidate;
    }
    if (oldestInFlight.existsAsFile())
    {
        claimedRequestFile = oldestInFlight;
        return true;
    }

    const auto pending = pendingRoomCorrectionRequestFile (sharedFilterDirectory);
    if (! pending.existsAsFile())
        return false;

    const auto claimed = sharedFilterDirectory.getChildFile (
        "inflight-measurement-room-correction-" + juce::Uuid().toString() + ".json");
    if (! pending.moveFileTo (claimed))
    {
        error = "Could not claim the pending room-correction apply request.";
        return false;
    }

    claimedRequestFile = claimed;
    return true;
}

juce::File roomCorrectionTargetSnapshotFile (const juce::File& sharedFilterDirectory)
{
    return sharedFilterDirectory.getChildFile ("active-room-correction-targets.json");
}

juce::File roomCorrectionApplyStateFile (const juce::File& sharedFilterDirectory)
{
    return sharedFilterDirectory.getChildFile ("room-correction-apply-state.json");
}

juce::String roomCorrectionApplyPhaseToPersistentString (RoomCorrectionApplyPhase phase)
{
    switch (phase)
    {
        case RoomCorrectionApplyPhase::none:     return "none";
        case RoomCorrectionApplyPhase::pending:  return "pending";
        case RoomCorrectionApplyPhase::applied:  return "applied";
        case RoomCorrectionApplyPhase::rejected: return "rejected";
    }
    return {};
}

juce::String roomCorrectionApplyPhaseToDisplayString (RoomCorrectionApplyPhase phase)
{
    switch (phase)
    {
        case RoomCorrectionApplyPhase::none:     return "No correction request";
        case RoomCorrectionApplyPhase::pending:  return "Request pending";
        case RoomCorrectionApplyPhase::applied:  return "Applied";
        case RoomCorrectionApplyPhase::rejected: return "Rejected";
    }
    return "Unknown";
}

bool roomCorrectionApplyPhaseFromPersistentString (const juce::String& value,
                                                   RoomCorrectionApplyPhase& phase)
{
    if (value == "none")     { phase = RoomCorrectionApplyPhase::none; return true; }
    if (value == "pending")  { phase = RoomCorrectionApplyPhase::pending; return true; }
    if (value == "applied")  { phase = RoomCorrectionApplyPhase::applied; return true; }
    if (value == "rejected") { phase = RoomCorrectionApplyPhase::rejected; return true; }
    return false;
}

bool writeRoomCorrectionApplyRequest (const juce::File& target,
                                      const RoomCorrectionApplyRequest& request,
                                      juce::String& error)
{
    if (! std::isfinite (request.sampleRate) || request.sampleRate <= 0.0
        || request.expectedOutputChannelCount <= 0
        || (int) request.expectedOutputRoles.size()
               != request.expectedOutputChannelCount
        || request.expectedTopologyIdentifier.isEmpty()
        || request.requestId.isEmpty()
        || request.channels.empty()
        || std::any_of (request.expectedOutputRoles.begin(),
                        request.expectedOutputRoles.end(),
                        [] (auto role) { return ! isKnownOutputRole (role); }))
    {
        error = "Room-correction apply request is empty or has an invalid output topology.";
        return false;
    }

    auto root = std::make_unique<juce::DynamicObject>();
    root->setProperty ("schema", "sparc-room-correction-apply-v3");
    root->setProperty ("sampleRate", request.sampleRate);
    root->setProperty ("expectedOutputChannelCount",
                       request.expectedOutputChannelCount);
    root->setProperty ("expectedTopologyIdentifier",
                       request.expectedTopologyIdentifier);
    juce::Array<juce::var> expectedOutputRoles;
    for (const auto role : request.expectedOutputRoles)
        expectedOutputRoles.add (toPersistentString (role));
    root->setProperty ("expectedOutputRoles",
                       juce::var (expectedOutputRoles));
    root->setProperty ("createdUtc", request.createdUtc);
    root->setProperty ("requestId", request.requestId);
    root->setProperty ("expectedOutputPlantIdentifier", request.expectedOutputPlantIdentifier);
    juce::Array<juce::var> channels;
    for (const auto& channel : request.channels)
    {
        if (! juce::isPositiveAndBelow (
                channel.outputChannel, request.expectedOutputChannelCount)
            || channel.expectedOutputRole
                   != request.expectedOutputRoles[(size_t) channel.outputChannel]
            || channel.filterFilePath.isEmpty()
            || channel.measurementStableId.isEmpty()
            || channel.measurementDisplayName.isEmpty()
            || channel.measurementRevision == 0
            || channel.previewSourceRevision == 0
            || channel.measurementRevision != channel.previewSourceRevision
            || ! std::isfinite (channel.delayMs) || channel.delayMs < 0.0
            || channel.delayMs > maximumRoomCorrectionDelayMs
            || ! std::isfinite(channel.gainDb) || channel.gainDb < -120.0 || channel.gainDb > 24.0)
        {
            error = "Room-correction apply request contains an invalid channel entry.";
            return false;
        }

        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("outputChannel", channel.outputChannel);
        object->setProperty ("filterFilePath", channel.filterFilePath);
        object->setProperty ("delayMs", channel.delayMs);
        object->setProperty ("gainDb", channel.gainDb);
        object->setProperty ("description", channel.description);
        object->setProperty ("expectedOutputRole", toPersistentString (channel.expectedOutputRole));
        object->setProperty ("restrictedRoleExplicitlyAuthorised",
                             channel.restrictedRoleExplicitlyAuthorised);
        object->setProperty ("allowTrOutput",
                             channel.allowTrOutput
                                 || (channel.expectedOutputRole == OutputRole::tr
                                     && channel.restrictedRoleExplicitlyAuthorised));
        object->setProperty ("measurementStableId", channel.measurementStableId);
        object->setProperty ("measurementDisplayName", channel.measurementDisplayName);
        object->setProperty ("measurementRevision", (juce::int64) channel.measurementRevision);
        object->setProperty ("previewSourceRevision", (juce::int64) channel.previewSourceRevision);
        channels.add (juce::var (object.release()));
    }
    root->setProperty ("channels", juce::var (channels));

    if (! publishJsonAtomically (
            target,
            juce::JSON::toString (juce::var (root.release()), true),
            "room-correction apply request",
            error))
        return false;
    error.clear();
    return true;
}

bool readRoomCorrectionApplyRequest (const juce::File& source,
                                     RoomCorrectionApplyRequest& request,
                                     juce::String& error)
{
    request = {};
    if (! source.existsAsFile())
    {
        error = "Room-correction apply request does not exist.";
        return false;
    }

    const auto text = source.loadFileAsString();
    if (! hasValidRequestTokens (text))
    {
        error = "Room-correction apply request contains invalid JSON.";
        return false;
    }
    const auto parsed = juce::JSON::parse (text);
    const auto* root = parsed.getDynamicObject();
    const auto schema = root != nullptr ? root->getProperty ("schema").toString() : juce::String();
    const auto isV3 = schema == "sparc-room-correction-apply-v3";
    if (root == nullptr || (! isV3 && schema != "sparc-room-correction-apply-v2"))
    {
        error = "Room-correction apply request has an unsupported schema.";
        return false;
    }

    request.expectedOutputPlantIdentifier = root->getProperty("expectedOutputPlantIdentifier").toString();
    request.sampleRate = (double) root->getProperty ("sampleRate");
    request.expectedOutputChannelCount =
        (int) root->getProperty ("expectedOutputChannelCount");
    request.expectedTopologyIdentifier =
        root->getProperty ("expectedTopologyIdentifier").toString();
    request.createdUtc = root->getProperty ("createdUtc").toString();
    request.requestId = root->getProperty ("requestId").toString();
    const auto* expectedOutputRoles =
        root->getProperty ("expectedOutputRoles").getArray();
    const auto* channels = root->getProperty ("channels").getArray();
    if (! std::isfinite (request.sampleRate) || request.sampleRate <= 0.0
        || request.expectedOutputChannelCount <= 0
        || request.expectedTopologyIdentifier.isEmpty()
        || expectedOutputRoles == nullptr
        || expectedOutputRoles->size() != request.expectedOutputChannelCount
        || channels == nullptr || channels->isEmpty())
    {
        error = "Room-correction apply request is empty or invalid.";
        return false;
    }
    if (isV3 && request.requestId.isEmpty())
    {
        error = "Room-correction apply request is missing its request identity.";
        request = {};
        return false;
    }
    request.expectedOutputRoles.reserve (
        (size_t) request.expectedOutputChannelCount);
    for (const auto& value : *expectedOutputRoles)
    {
        const auto role = outputRoleFromPersistentString (value.toString());
        if (! role)
        {
            error = "Room-correction apply request contains an unknown topology role.";
            request = {};
            return false;
        }
        request.expectedOutputRoles.push_back (*role);
    }

    for (const auto& value : *channels)
    {
        const auto* object = value.getDynamicObject();
        if (object == nullptr)
        {
            error = "Room-correction apply request contains a malformed channel entry.";
            request = {};
            return false;
        }
        RoomCorrectionChannelRequest channel;
        const auto& index = object->getProperty ("outputChannel");
        if ((! index.isInt() && ! index.isInt64()) || (juce::int64) index < 0
            || (juce::int64) index >= request.expectedOutputChannelCount)
        {
            error = juce::String::fromUTF8 ("보정 요청의 출력 번호가 잘못되었습니다. 다시 적용하세요.");
            request = {};
            return false;
        }
        channel.outputChannel = (int) index;
        channel.filterFilePath = object->getProperty ("filterFilePath").toString();
        channel.delayMs = (double) object->getProperty ("delayMs");
        const auto& gain = object->getProperty ("gainDb");
        if (! object->hasProperty ("gainDb") || ! (gain.isInt() || gain.isInt64() || gain.isDouble())
            || ! std::isfinite ((double) gain))
        {
            error = "Room-correction apply request requires a finite numeric gainDb for every channel.";
            request = {};
            return false;
        }
        channel.gainDb = (double) gain;
        channel.description = object->getProperty ("description").toString();
        channel.measurementStableId = object->getProperty ("measurementStableId").toString();
        channel.measurementDisplayName = object->getProperty ("measurementDisplayName").toString();
        const auto measurementRevision =
            (juce::int64) object->getProperty ("measurementRevision");
        const auto previewSourceRevision =
            (juce::int64) object->getProperty ("previewSourceRevision");
        channel.measurementRevision = (std::uint64_t) measurementRevision;
        channel.previewSourceRevision = (std::uint64_t) previewSourceRevision;
        if (object->hasProperty ("expectedOutputRole"))
        {
            const auto role = outputRoleFromPersistentString (
                object->getProperty ("expectedOutputRole").toString());
            if (! role)
            {
                error =
                    "Room-correction apply request contains an unknown output role.";
                request = {};
                return false;
            }
            channel.expectedOutputRole = *role;
        }
        else
        {
            error = "Room-correction apply request is missing an expected output role.";
            request = {};
            return false;
        }
        const auto& authorised = object->getProperty ("restrictedRoleExplicitlyAuthorised");
        const auto& allowTr = object->getProperty ("allowTrOutput");
        if (! authorised.isBool() || (object->hasProperty ("allowTrOutput") && ! allowTr.isBool()))
        {
            error = "Room-correction apply request requires boolean output authorization metadata.";
            request = {};
            return false;
        }
        channel.restrictedRoleExplicitlyAuthorised = (bool) authorised;
        channel.allowTrOutput = allowTr.isBool() && (bool) allowTr;
        if (! juce::isPositiveAndBelow (
                channel.outputChannel, request.expectedOutputChannelCount)
            || channel.expectedOutputRole
                   != request.expectedOutputRoles[(size_t) channel.outputChannel]
            || channel.filterFilePath.isEmpty()
            || (isV3 && (channel.measurementStableId.isEmpty()
                          || channel.measurementDisplayName.isEmpty()
                          || measurementRevision <= 0
                          || previewSourceRevision <= 0
                          || channel.measurementRevision == 0
                          || channel.previewSourceRevision == 0
                          || channel.measurementRevision != channel.previewSourceRevision))
            || ! std::isfinite (channel.delayMs) || channel.delayMs < 0.0
            || channel.delayMs > maximumRoomCorrectionDelayMs
            || ! std::isfinite(channel.gainDb) || channel.gainDb < -120.0 || channel.gainDb > 24.0)
        {
            error = "Room-correction apply request contains an invalid channel entry.";
            request = {};
            return false;
        }
        request.channels.push_back (std::move (channel));
    }

    error.clear();
    return true;
}

bool writeRoomCorrectionTargetSnapshot (const juce::File& target,
                                        const RoomCorrectionTargetSnapshot& snapshot,
                                        juce::String& error)
{
    if (! std::isfinite (snapshot.sampleRate) || snapshot.sampleRate <= 0.0
        || snapshot.outputChannelCount <= 0)
    {
        error = "Room-correction target snapshot is invalid.";
        return false;
    }
    auto root = std::make_unique<juce::DynamicObject>();
    root->setProperty ("schema", "sparc-room-correction-targets-v1");
    root->setProperty ("sampleRate", snapshot.sampleRate);
    root->setProperty ("outputChannelCount", snapshot.outputChannelCount);
    root->setProperty ("topologyIdentifier", snapshot.topologyIdentifier);
    root->setProperty ("responseCalibrationIdentity", snapshot.responseCalibrationIdentity);
    juce::Array<juce::var> outputRoles;
    if (! snapshot.outputRoles.empty()
        && (int) snapshot.outputRoles.size() != snapshot.outputChannelCount)
    {
        error = "Room-correction target snapshot role count does not match its output count.";
        return false;
    }
    for (int output = 0; output < snapshot.outputChannelCount; ++output)
    {
        auto role = snapshot.outputRoles.empty() ? OutputRole::speaker
                                                 : snapshot.outputRoles[(size_t) output];
        if (snapshot.outputRoles.empty()
            && std::find (snapshot.trOutputChannels.begin(),
                          snapshot.trOutputChannels.end(),
                          output) != snapshot.trOutputChannels.end())
            role = OutputRole::tr;
        outputRoles.add (toPersistentString (role));
    }
    root->setProperty ("outputRoles", juce::var (outputRoles));
    juce::Array<juce::var> trOutputs;
    for (int output = 0; output < snapshot.outputChannelCount; ++output)
    {
        const auto role = snapshot.outputRoles.empty()
            ? (std::find (snapshot.trOutputChannels.begin(),
                          snapshot.trOutputChannels.end(),
                          output) != snapshot.trOutputChannels.end()
                   ? OutputRole::tr : OutputRole::speaker)
            : snapshot.outputRoles[(size_t) output];
        if (! isTrOutput (role))
            continue;
        if (! juce::isPositiveAndBelow (output, snapshot.outputChannelCount))
        {
            error = "Room-correction target snapshot contains an invalid TR output.";
            return false;
        }
        if (trOutputs.contains (output))
        {
            error = "Room-correction target snapshot contains duplicate TR outputs.";
            return false;
        }
        trOutputs.add (output);
    }
    root->setProperty ("trOutputs", juce::var (trOutputs));
    root->setProperty ("createdUtc", snapshot.createdUtc);
    if (! publishJsonAtomically (
            target,
            juce::JSON::toString (juce::var (root.release()), true),
            "room-correction target snapshot",
            error))
        return false;
    error.clear();
    return true;
}

bool readRoomCorrectionTargetSnapshot (const juce::File& source,
                                       RoomCorrectionTargetSnapshot& snapshot,
                                       juce::String& error)
{
    snapshot = {};
    const auto parsed = juce::JSON::parse (source.loadFileAsString());
    const auto* root = parsed.getDynamicObject();
    if (root == nullptr || root->getProperty ("schema").toString() != "sparc-room-correction-targets-v1")
    {
        error = "SPARC DSP output targets are unavailable.";
        return false;
    }
    snapshot.sampleRate = (double) root->getProperty ("sampleRate");
    const auto& count = root->getProperty ("outputChannelCount");
    if ((! count.isInt() && ! count.isInt64()) || (juce::int64) count <= 0 || (juce::int64) count > 65536)
    {
        snapshot = {};
        error = juce::String::fromUTF8 ("출력 개수가 잘못되었습니다. 장치 구성을 확인하세요.");
        return false;
    }
    snapshot.outputChannelCount = (int) count;
    snapshot.responseCalibrationIdentity = root->getProperty ("responseCalibrationIdentity").toString();
    snapshot.topologyIdentifier =
        root->getProperty ("topologyIdentifier").toString();
    if (const auto* roles = root->getProperty ("outputRoles").getArray())
    {
        if (roles->size() != snapshot.outputChannelCount)
        {
            snapshot = {};
            error = "SPARC DSP output target snapshot contains invalid role metadata.";
            return false;
        }
        for (const auto& value : *roles)
        {
            const auto role = outputRoleFromPersistentString (value.toString());
            if (! role)
            {
                snapshot = {};
                error = "SPARC DSP output target snapshot contains an unknown output role.";
                return false;
            }
            snapshot.outputRoles.push_back (*role);
        }
    }
    if (const auto* trOutputs = root->getProperty ("trOutputs").getArray())
    {
        for (const auto& value : *trOutputs)
        {
            const auto output = (int) value;
            if (! juce::isPositiveAndBelow (output, snapshot.outputChannelCount)
                || std::find (snapshot.trOutputChannels.begin(), snapshot.trOutputChannels.end(), output)
                       != snapshot.trOutputChannels.end())
            {
                snapshot = {};
                error = "SPARC DSP output target snapshot contains invalid TR metadata.";
                return false;
            }
            snapshot.trOutputChannels.push_back (output);
        }
    }
    if (snapshot.outputRoles.empty() && snapshot.outputChannelCount > 0)
    {
        snapshot.outputRoles.assign ((size_t) snapshot.outputChannelCount, OutputRole::speaker);
        for (const auto output : snapshot.trOutputChannels)
            snapshot.outputRoles[(size_t) output] = OutputRole::tr;
    }
    else if (! snapshot.outputRoles.empty())
    {
        snapshot.trOutputChannels.clear();
        for (int output = 0; output < snapshot.outputChannelCount; ++output)
            if (isTrOutput (snapshot.outputRoles[(size_t) output]))
                snapshot.trOutputChannels.push_back (output);
    }
    snapshot.createdUtc = root->getProperty ("createdUtc").toString();
    if (! std::isfinite (snapshot.sampleRate) || snapshot.sampleRate <= 0.0
        || snapshot.outputChannelCount <= 0)
    {
        snapshot = {};
        error = "SPARC DSP output target snapshot is invalid.";
        return false;
    }
    error.clear();
    return true;
}

bool writeRoomCorrectionApplyState (const juce::File& target,
                                    const RoomCorrectionApplyState& state,
                                    juce::String& error)
{
    std::vector<int> assignedOutputs;
    juce::Array<juce::var> outputs;
    for (const auto& output : state.outputs)
    {
        const auto latestRequiresIdentity = output.latestPhase != RoomCorrectionApplyPhase::none;
        if (output.outputChannel < 0
            || roomCorrectionApplyPhaseToPersistentString (output.latestPhase).isEmpty()
            || std::find (assignedOutputs.begin(), assignedOutputs.end(), output.outputChannel)
                   != assignedOutputs.end()
            || (latestRequiresIdentity && (output.latestRequestId.isEmpty()
                                            || output.latestMeasurementStableId.isEmpty()
                                            || output.latestMeasurementDisplayName.isEmpty()))
            || (output.latestPhase == RoomCorrectionApplyPhase::applied
                && (output.installedFilterFilePath.isEmpty()
                    || output.installedMeasurementStableId.isEmpty()
                    || output.installedMeasurementDisplayName.isEmpty()
                    || output.installedRequestId.isEmpty())))
        {
            error = "Room-correction apply state contains an invalid output entry.";
            return false;
        }
        assignedOutputs.push_back (output.outputChannel);

        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("outputChannel", output.outputChannel);
        object->setProperty ("installedFilterFilePath", output.installedFilterFilePath);
        object->setProperty ("installedMeasurementStableId", output.installedMeasurementStableId);
        object->setProperty ("installedMeasurementDisplayName", output.installedMeasurementDisplayName);
        object->setProperty ("installedRequestId", output.installedRequestId);
        object->setProperty ("latestRequestId", output.latestRequestId);
        object->setProperty ("latestMeasurementStableId", output.latestMeasurementStableId);
        object->setProperty ("latestMeasurementDisplayName", output.latestMeasurementDisplayName);
        object->setProperty ("latestPhase", roomCorrectionApplyPhaseToPersistentString (output.latestPhase));
        object->setProperty ("latestReason", output.latestReason);
        outputs.add (juce::var (object.release()));
    }

    auto root = std::make_unique<juce::DynamicObject>();
    root->setProperty ("schema", "sparc-room-correction-apply-state-v1");
    root->setProperty ("updatedUtc", state.updatedUtc);
    root->setProperty ("outputs", juce::var (outputs));
    if (! publishJsonAtomically (target,
                                 juce::JSON::toString (juce::var (root.release()), true),
                                 "room-correction apply state",
                                 error))
        return false;
    error.clear();
    return true;
}

bool readRoomCorrectionApplyState (const juce::File& source,
                                   RoomCorrectionApplyState& state,
                                   juce::String& error)
{
    state = {};
    if (! source.existsAsFile())
    {
        error = "Room-correction apply state does not exist.";
        return false;
    }

    const auto parsed = juce::JSON::parse (source.loadFileAsString());
    const auto* root = parsed.getDynamicObject();
    const auto* outputs = root != nullptr ? root->getProperty ("outputs").getArray() : nullptr;
    if (root == nullptr
        || root->getProperty ("schema").toString() != "sparc-room-correction-apply-state-v1"
        || outputs == nullptr)
    {
        error = "Room-correction apply state has an unsupported schema.";
        return false;
    }

    state.updatedUtc = root->getProperty ("updatedUtc").toString();
    std::vector<int> assignedOutputs;
    for (const auto& value : *outputs)
    {
        const auto* object = value.getDynamicObject();
        if (object == nullptr)
        {
            error = "Room-correction apply state contains a malformed output entry.";
            state = {};
            return false;
        }

        RoomCorrectionApplyOutputState output;
        output.outputChannel = (int) object->getProperty ("outputChannel");
        output.installedFilterFilePath = object->getProperty ("installedFilterFilePath").toString();
        output.installedMeasurementStableId = object->getProperty ("installedMeasurementStableId").toString();
        output.installedMeasurementDisplayName = object->getProperty ("installedMeasurementDisplayName").toString();
        output.installedRequestId = object->getProperty ("installedRequestId").toString();
        output.latestRequestId = object->getProperty ("latestRequestId").toString();
        output.latestMeasurementStableId = object->getProperty ("latestMeasurementStableId").toString();
        output.latestMeasurementDisplayName = object->getProperty ("latestMeasurementDisplayName").toString();
        output.latestReason = object->getProperty ("latestReason").toString();
        if (! roomCorrectionApplyPhaseFromPersistentString (
                 object->getProperty ("latestPhase").toString(), output.latestPhase))
        {
            error = "Room-correction apply state contains an unknown phase.";
            state = {};
            return false;
        }

        const auto latestRequiresIdentity = output.latestPhase != RoomCorrectionApplyPhase::none;
        if (output.outputChannel < 0
            || std::find (assignedOutputs.begin(), assignedOutputs.end(), output.outputChannel)
                   != assignedOutputs.end()
            || (latestRequiresIdentity && (output.latestRequestId.isEmpty()
                                            || output.latestMeasurementStableId.isEmpty()
                                            || output.latestMeasurementDisplayName.isEmpty()))
            || (output.latestPhase == RoomCorrectionApplyPhase::applied
                && (output.installedFilterFilePath.isEmpty()
                    || output.installedMeasurementStableId.isEmpty()
                    || output.installedMeasurementDisplayName.isEmpty()
                    || output.installedRequestId.isEmpty())))
        {
            error = "Room-correction apply state contains an invalid output entry.";
            state = {};
            return false;
        }
        assignedOutputs.push_back (output.outputChannel);
        state.outputs.push_back (std::move (output));
    }

    error.clear();
    return true;
}
} // namespace xtc::measurements
