#pragma once

#include <juce_core/juce_core.h>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string>

// Private publication boundary shared only with its deterministic smoke checks.
// This is not a cross-process writer protocol or a power-loss durability promise.
namespace xtc::persistence::project_file_publication
{
inline bool moveNew (const juce::File& candidate, const juce::File& target)
{
    return ::MoveFileW (candidate.getFullPathName().toWideCharPointer(),
                        target.getFullPathName().toWideCharPointer()) != FALSE;
}

struct Result
{
    bool published = false;
    bool replacing = false;
    bool recoveryAttempted = false;
    bool restored = false;
    DWORD primaryError = ERROR_SUCCESS;
    DWORD recoveryError = ERROR_SUCCESS;
    DWORD targetProbeError = ERROR_SUCCESS;
    DWORD backupProbeError = ERROR_SUCCESS;
};

struct NativeOps
{
    bool replace (const wchar_t* target, const wchar_t* candidate, const wchar_t* backup)
    {
        // Preserve JUCE's existing best-effort metadata/ACL merge policy.
        return ::ReplaceFileW (target, candidate, backup,
                               REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS,
                               nullptr, nullptr) != FALSE;
    }
    bool move (const wchar_t* source, const wchar_t* target) { return ::MoveFileW (source, target) != FALSE; }
    DWORD attributes (const wchar_t* path) { return ::GetFileAttributesW (path); }
    DWORD lastError() { return ::GetLastError(); }
};

inline bool absent (DWORD attributes, DWORD error)
{
    return attributes == INVALID_FILE_ATTRIBUTES && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
}

template <typename Ops>
Result publish (const juce::File& candidate, const juce::File& target, const juce::File& ownedBackup,
                bool replacing, bool& retainStaging, Ops& ops)
{
    // Allocate/convert every path before any potentially partial publication.
    const std::wstring candidatePath (candidate.getFullPathName().toWideCharPointer());
    const std::wstring targetPath (target.getFullPathName().toWideCharPointer());
    const std::wstring backupPath (ownedBackup.getFullPathName().toWideCharPointer());
    Result result;
    result.replacing = replacing;
    retainStaging = true;
    if (replacing)
    {
        // The caller owns this unique staging path; never overwrite an existing
        // or inaccessible backup, even in the unlikely event of a name collision.
        const auto attributes = ops.attributes (backupPath.c_str());
        const auto error = attributes == INVALID_FILE_ATTRIBUTES ? ops.lastError() : ERROR_SUCCESS;
        if (!absent (attributes, error))
        {
            result.primaryError = attributes == INVALID_FILE_ATTRIBUTES ? error : ERROR_ALREADY_EXISTS;
            result.backupProbeError = error;
            return result;
        }
        const bool published = ops.replace (targetPath.c_str(), candidatePath.c_str(), backupPath.c_str());
        const auto errorCode = published ? ERROR_SUCCESS : ops.lastError();
        result.published = published;
        result.primaryError = errorCode;
    }
    else
    {
        // MoveFileW refuses a racing destination. No unlink/overwrite fallback.
        const bool published = ops.move (candidatePath.c_str(), targetPath.c_str());
        const auto errorCode = published ? ERROR_SUCCESS : ops.lastError();
        result.published = published;
        result.primaryError = errorCode;
    }
    if (result.published)
    {
        retainStaging = false;
        return result;
    }
    if (!replacing) return result;

    const auto targetAttributes = ops.attributes (targetPath.c_str());
    result.targetProbeError = targetAttributes == INVALID_FILE_ATTRIBUTES ? ops.lastError() : ERROR_SUCCESS;
    if (!absent (targetAttributes, result.targetProbeError)) return result;
    const auto backupAttributes = ops.attributes (backupPath.c_str());
    result.backupProbeError = backupAttributes == INVALID_FILE_ATTRIBUTES ? ops.lastError() : ERROR_SUCCESS;
    if (backupAttributes == INVALID_FILE_ATTRIBUTES
        || (backupAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) != 0)
        return result;

    // At most one old-file restore. A newly appeared destination always wins.
    result.recoveryAttempted = true;
    const bool restored = ops.move (backupPath.c_str(), targetPath.c_str());
    const auto recoveryError = restored ? ERROR_SUCCESS : ops.lastError();
    result.restored = restored;
    result.recoveryError = recoveryError;
    // Recovery does not publish the candidate or turn this failed save green.
    // A partial ReplaceFileW may have changed the candidate: do not reuse it
    // without a new validation, and retain every surviving staging artifact.
    return result;
}

inline bool cleanupAfterSuccess (const juce::File& staging, const Result& result, bool& retainStaging)
{
    if (!result.published)
    {
        retainStaging = true;
        return false;
    }
    const bool cleaned = staging.deleteRecursively();
    retainStaging = !cleaned;
    return cleaned;
}
}
#else
#include <cerrno>
#include <cstdio>
#include <unistd.h>

namespace xtc::persistence::project_file_publication
{
// link creates the destination exclusively. Unsupported volumes must fail
// closed: a check followed by File::moveFileTo can delete a competing file.
inline bool linkNew (const juce::File& candidate, const juce::File& target)
{
    if (::link (candidate.getFullPathName().toRawUTF8(), target.getFullPathName().toRawUTF8()) != 0)
        return false;
    // Publication has committed. Staging cleanup can retry a failed unlink.
    (void) ::unlink (candidate.getFullPathName().toRawUTF8());
    return true;
}

inline bool moveNew (const juce::File& candidate, const juce::File& target)
{
   #if JUCE_MAC
    if (::renamex_np (candidate.getFullPathName().toRawUTF8(), target.getFullPathName().toRawUTF8(), RENAME_EXCL) == 0)
        return true;
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOSYS)
        return false;
   #endif
    return linkNew (candidate, target);
}
}
#endif
