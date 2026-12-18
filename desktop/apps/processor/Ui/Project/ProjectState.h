#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace xtc
{
// Message-thread project policy only. Persistence and runtime installation are
// owned by ProjectController; this class neither reads nor writes files.
class ProjectState final
{
public:
    struct SaveOperation
    {
        std::uint64_t generation = 0;
        std::uint64_t revision = 0;
        std::uint64_t serial = 0;
    };

    [[nodiscard]] const std::string& path() const noexcept { return filePath; }
    [[nodiscard]] std::uint64_t revision() const noexcept { return editRevision; }
    [[nodiscard]] std::uint64_t savedRevision() const noexcept { return persistedRevision; }
    [[nodiscard]] bool dirty() const noexcept { return editRevision != persistedRevision; }
    [[nodiscard]] bool untitled() const noexcept { return filePath.empty(); }

    void markEdited() noexcept { ++editRevision; }

    [[nodiscard]] SaveOperation captureSave() noexcept
    {
        return { documentGeneration, editRevision, ++saveSerial };
    }

    // A saved snapshot may precede edits made while the worker was running.
    // Remember its file, but retain those edits as modified. Generation and
    // serial prevent stale/duplicate completions from replacing a newer file.
    bool saveSucceeded(const SaveOperation& operation, std::string savedPath)
    {
        if(!accepts(operation) || savedPath.empty())return false;
        completedSaveSerial=operation.serial;
        persistedRevision=operation.revision;
        filePath=std::move(savedPath);
        return true;
    }

    bool saveFailed(const SaveOperation& operation) noexcept
    {
        if(!accepts(operation))return false;
        completedSaveSerial=operation.serial;
        return true;
    }

    bool markLoaded(std::string loadedPath)
    {
        if(loadedPath.empty())return false;
        newUntitled();
        filePath=std::move(loadedPath);
        return true;
    }

    void newUntitled() noexcept
    {
        ++documentGeneration;
        editRevision=persistedRevision=saveSerial=completedSaveSerial=0;
        filePath.clear();
    }

private:
    [[nodiscard]] bool accepts(const SaveOperation& operation) const noexcept
    {
        return operation.generation==documentGeneration && operation.serial!=0
            && operation.serial==saveSerial && operation.serial>completedSaveSerial
            && operation.revision<=editRevision;
    }

    std::string filePath;
    std::uint64_t documentGeneration=1;
    std::uint64_t editRevision=0, persistedRevision=0;
    std::uint64_t saveSerial=0, completedSaveSerial=0;
};
} // namespace xtc
