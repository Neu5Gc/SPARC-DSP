// SPDX-License-Identifier: AGPL-3.0-only
#include "PackagedTrackingRuntime.h"
#include <juce_cryptography/juce_cryptography.h>
#include <set>
#include <array>
#if JUCE_WINDOWS
#include <windows.h>
#include <shlobj.h>
#include <winhttp.h>
#else
#include <cstdio>
#include <sys/stat.h>
#endif

namespace xtc::head_tracking
{
namespace
{
using juce::File;
using juce::String;
struct Asset { const char* name; juce::int64 bytes; const char* digest; };
constexpr Asset archive { "OpenSeeFace-v1.20.4.zip", 126379488,
    "ba399fc50ce0da25e66ee669e212162551e30ae6c3bdb3806bb6f5e0e82b519e" };
constexpr Asset files[] {
#include "OpenSeeFaceFiles.inc"
};

bool matches (const File& path, const Asset& item)
{
    if (!path.existsAsFile() || path.isSymbolicLink() || path.getSize() != item.bytes) return false;
    juce::FileInputStream stream (path);
    return stream.openedOk() && juce::SHA256 (stream, item.bytes).toHexString() == item.digest;
}

bool cleanDirectory (const File& dir, const File& root, const std::set<String>& paths)
{
#if JUCE_WINDOWS
    const auto attrs = GetFileAttributesW (dir.getFullPathName().toWideCharPointer());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#else
    if (!dir.isDirectory() || dir.isSymbolicLink()) return false;
#endif
    for (const auto& entry : dir.findChildFiles (File::findFilesAndDirectories, false))
    {
        const auto rel = entry.getRelativePathFrom (root).replaceCharacter ('\\', '/');
        if (entry.isDirectory())
        {
            auto it = paths.lower_bound (rel + "/");
            if (it == paths.end() || !it->startsWith (rel + "/") || !cleanDirectory (entry, root, paths))
                return false;
        }
        else if (!paths.count (rel)) return false;
    }
    return true;
}

bool renameDirectory (const File& from, const File& to)
{
#if JUCE_WINDOWS
    return MoveFileW (from.getFullPathName().toWideCharPointer(),
                      to.getFullPathName().toWideCharPointer()) != FALSE;
#else
    if (to.exists()) return false;
    return std::rename (from.getFullPathName().toRawUTF8(),
                        to.getFullPathName().toRawUTF8()) == 0;
#endif
}
}

File trackingRuntimeRoot()
{
    // App tests link the shipping object files. Windows known folders ignore
    // CTest's private home, so isolate these lookups before probing either
    // the current or the legacy installation. Also cover direct test runs.
    static const auto isolatedRoot = []
    {
        const auto home = juce::SystemStats::getEnvironmentVariable ("CFFIXED_USER_HOME", {});
        if (juce::JUCEApplicationBase::getInstance() != nullptr)
            return File {};
        if (File::isAbsolutePath (home))
            return File (home).getChildFile ("HeadTracking/OpenSeeFace-1.20.4");
        if (File::getSpecialLocation (File::currentExecutableFile).getFileNameWithoutExtension()
                .equalsIgnoreCase ("desktop_app_test"))
            return File::getSpecialLocation (File::tempDirectory)
                .getChildFile ("sparc-tracker-test-" + juce::Uuid().toString());
        return File {};
    }();
    if (isolatedRoot != File {}) return isolatedRoot;

#if JUCE_WINDOWS
    PWSTR raw = nullptr;
    const auto ok = SHGetKnownFolderPath (FOLDERID_LocalAppData, 0, nullptr, &raw);
    File root;
    if (SUCCEEDED (ok) && raw != nullptr)
    {
        const auto base = File (String (raw)).getChildFile ("SPARC DSP");
        const auto current = base.getChildFile ("HeadTracking/OpenSeeFace-1.20.4");
        const auto legacy = base.getChildFile ("Open/HeadTracking/OpenSeeFace-1.20.4");
        root = !current.exists() && legacy.isDirectory() ? legacy : current;
    }
    CoTaskMemFree (raw);
    return root;
#else
    return File::getSpecialLocation (File::userApplicationDataDirectory)
        .getChildFile ("SPARC DSP/Open/HeadTracking/OpenSeeFace-1.20.4");
#endif
}

bool verifyPackagedTrackingRuntime (const File& root, String& error)
{
    error = "Built-in camera tracking files are incomplete or changed.";
    if (root == File{} || !root.isDirectory()) return false;
    // Do not trust a mutable local manifest or allow unlisted DLLs next to the helper.
    std::set<String> expected;
    for (const auto& f : files) expected.insert (f.name);
    if (!cleanDirectory (root, root, expected)) return false;
    for (const auto& f : files)
        if (!matches (root.getChildFile (f.name), f)) return false;
    error.clear();
    return true;
}

namespace installer
{
#if JUCE_WINDOWS
struct Internet
{
    HINTERNET handle;
    ~Internet() { if (handle) WinHttpCloseHandle (handle); }
};

static bool fetchReleaseAsset (const String& name, const File& target, juce::int64 limit,
                               const Stop& stop, const Progress& progress)
{
    const auto path = "/emilianavt/OpenSeeFace/releases/download/v1.20.4/" + name;
    Internet session { WinHttpOpen (L"SPARC-DSP/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0) };
    if (!session.handle || !WinHttpSetTimeouts (session.handle, 5000, 6000, 6000, 8000)) return false;
    Internet server { WinHttpConnect (session.handle, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0) };
    if (!server.handle || stop()) return false;
    Internet req { WinHttpOpenRequest (server.handle, L"GET", path.toWideCharPointer(), nullptr,
                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) };
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!req.handle
        || !WinHttpSetOption (req.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect)
        || !WinHttpSetOption (req.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled)
        || !WinHttpSendRequest (req.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0)
        || !WinHttpReceiveResponse (req.handle, nullptr)) return false;
    DWORD status = 0, size = sizeof status;
    if (!WinHttpQueryHeaders (req.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                               nullptr, &status, &size, nullptr) || status != 200) return false;
    juce::FileOutputStream out (target);
    if (!out.openedOk()) return false;
    std::array<char, 65536> data;
    juce::int64 total = 0;
    int last = -1;
    while (!stop())
    {
        DWORD bytes = 0;
        if (!WinHttpReadData (req.handle, data.data(), (DWORD) data.size(), &bytes)) return false;
        if (!bytes) break;
        total += bytes;
        if (total > limit || !out.write (data.data(), bytes)) return false;
        const auto percent = int (total * 100 / limit);
        if (percent != last) progress (last = percent);
    }
    out.flush();
    return !stop() && out.getStatus().wasOk() && total == limit;
}
#endif

juce::Result install (const File& dest, const Stop& stop, const Progress& progress, const Fetch& fetch)
{
    using R = juce::Result;
    if (!fetch)
    {
#if JUCE_WINDOWS
        return install (dest, stop, progress, fetchReleaseAsset);
#else
        return R::fail (String::fromUTF8 ("이 웹캠 트래커는 Windows에서만 동작합니다. 머리 추적 입력 설정에서 OpenTrack 입력을 사용하세요."));
#endif
    }
    const auto cancelled = R::fail (String::fromUTF8 ("설치 취소됨"));
    const auto disk = R::fail (String::fromUTF8 ("트래커 저장 실패. 디스크 공간과 폴더 권한을 확인하세요."));
    const auto corrupt = R::fail (String::fromUTF8 ("트래커 파일 검증 실패. 설치하지 않았습니다."));
    const auto network = R::fail (String::fromUTF8 ("다운로드 실패. 인터넷 연결을 확인하고 다시 시도하세요."));
    if (stop()) return cancelled;
    if (dest == File{} || !dest.getParentDirectory().createDirectory().wasOk()) return disk;
    juce::InterProcessLock lock ("SPARC-DSP-OpenSeeFace-1-20-4");
    if (!lock.enter (0)) return R::fail (String::fromUTF8 ("다른 창에서 설치 중입니다. 잠시 후 다시 시도하세요."));
    struct Unlock { juce::InterProcessLock& l; ~Unlock() { l.exit(); } } unlock {lock};
    String error;
    if (verifyPackagedTrackingRuntime (dest, error)) return R::ok();

    const auto work = dest.getSiblingFile ("download-" + juce::Uuid().toString());
#if JUCE_WINDOWS
    if (!CreateDirectoryW (work.getFullPathName().toWideCharPointer(), nullptr)) return disk;
#else
    if (::mkdir (work.getFullPathName().toRawUTF8(), 0700) != 0) return disk;
#endif
    struct Cleanup { File dir; ~Cleanup() { dir.deleteRecursively(); } } cleanup {work};
    const auto runtime = work.getChildFile ("runtime");
    const auto zip = work.getChildFile (archive.name);
    if (!fetch (archive.name, zip, archive.bytes, stop, [&] (int p) { progress (p * 85 / 100); }))
        return stop() ? cancelled : network;
    if (stop()) return cancelled;
    if (!matches (zip, archive)) return corrupt;
    juce::ZipFile input (zip);
    int i = 0;
    for (const auto& f : files)
    {
        if (stop()) return cancelled;
        const auto file = runtime.getChildFile (f.name);
        if (file.getParentDirectory().createDirectory().failed()) return disk;
        if (file.getFileName() == "dshowcapture_x64.dll" || file.getFileName() == "dshowcapture_x86.dll")
        {
            if (!fetch (file.getFileName(), file, f.bytes, stop, [] (int) {}))
                return stop() ? cancelled : network;
        }
        else
        {
            // Paths and decompressed sizes come from the compiled list, never from the ZIP.
            const auto index = input.getIndexOfFileName (f.name);
            if (index < 0 || input.getEntry (index)->uncompressedSize != f.bytes) return corrupt;
            std::unique_ptr<juce::InputStream> stream (input.createStreamForEntry (index));
            juce::FileOutputStream out (file);
            if (!stream || !out.openedOk() || out.writeFromInputStream (*stream, f.bytes) != f.bytes) return disk;
            out.flush();
            if (out.getStatus().failed()) return disk;
        }
        progress (85 + 13 * ++i / (int) std::size (files));
    }
    if (stop()) return cancelled;
    if (!verifyPackagedTrackingRuntime (runtime, error)) return corrupt;
    if (stop()) return cancelled;
    // A failed repair must not destroy older or user-added files.
    const auto previous = dest.getSiblingFile ("unverified-" + juce::Uuid().toString());
    const auto repairing = dest.exists();
    if (repairing && (!dest.isDirectory() || dest.isSymbolicLink() || !renameDirectory (dest, previous)))
        return disk;
    if (!renameDirectory (runtime, dest))
    {
        if (repairing) renameDirectory (previous, dest);
        return disk;
    }
    progress (100);
    return R::ok();
}
}
}
