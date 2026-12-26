#include "ManagedOpenSeeFaceProcess.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cctype>
#include <cwctype>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace xtc::head_tracking
{
namespace
{
constexpr int minimumProcessTimeoutMs = 100;
constexpr int maximumProcessTimeoutMs = 30000;
constexpr std::size_t maximumCapturedOutputBytes = 1024 * 1024;
constexpr std::size_t maximumDiagnosticTailBytes = 16 * 1024;
constexpr std::size_t maximumDiagnosticMarkerBytes = 512;

juce::String modelFileName (int model)
{
    switch (model)
    {
        case -3: return "lm_modelU_opt.onnx";
        case -2: return "lm_modelV_opt.onnx";
        case -1: return "lm_modelT_opt.onnx";
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:  return "lm_model" + juce::String (model) + "_opt.onnx";
        default: return {};
    }
}

bool validateExecutable (const juce::File& executable, juce::String& error)
{
    if (! executable.existsAsFile())
    {
        error = "OpenSeeFace executable does not exist: "
              + executable.getFullPathName();
        return false;
    }

    if (! executable.getFileName().equalsIgnoreCase ("facetracker.exe"))
    {
        error = "Select the packaged OpenSeeFace Binary/facetracker.exe.";
        return false;
    }

    return true;
}

#if JUCE_WINDOWS
class ScopedHandle final
{
public:
    ScopedHandle() = default;
    explicit ScopedHandle (HANDLE valueToUse) noexcept : value (valueToUse) {}
    ~ScopedHandle() { reset(); }

    ScopedHandle (ScopedHandle&& other) noexcept : value (other.release()) {}
    ScopedHandle& operator= (ScopedHandle&& other) noexcept
    {
        if (this != &other)
            reset (other.release());
        return *this;
    }

    void reset (HANDLE replacement = nullptr) noexcept
    {
        if (value != nullptr && value != INVALID_HANDLE_VALUE)
            CloseHandle (value);
        value = replacement;
    }

    [[nodiscard]] HANDLE get() const noexcept { return value; }
    [[nodiscard]] HANDLE release() noexcept
    {
        const auto result = value;
        value = nullptr;
        return result;
    }
    [[nodiscard]] explicit operator bool() const noexcept
    {
        return value != nullptr && value != INVALID_HANDLE_VALUE;
    }

private:
    HANDLE value = nullptr;
};

juce::String windowsError (const juce::String& context, DWORD code)
{
    LPWSTR message = nullptr;
    const auto size = FormatMessageW (
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
            | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        code,
        MAKELANGID (LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR> (&message),
        0,
        nullptr);
    const auto detail = size > 0 && message != nullptr
        ? juce::String (message).trim()
        : juce::String ("Windows error ") + juce::String ((int) code);
    if (message != nullptr)
        LocalFree (message);
    return context + ": " + detail;
}

std::wstring asWide (const juce::String& text)
{
    return std::wstring (text.toWideCharPointer());
}

std::wstring quoteWindowsArgument (std::wstring_view argument)
{
    std::wstring result;
    result.push_back (L'\"');
    std::size_t backslashes = 0;
    for (const auto character : argument)
    {
        if (character == L'\\')
        {
            ++backslashes;
            continue;
        }

        if (character == L'\"')
        {
            result.append (backslashes * 2 + 1, L'\\');
            result.push_back (L'\"');
            backslashes = 0;
            continue;
        }

        result.append (backslashes, L'\\');
        backslashes = 0;
        result.push_back (character);
    }

    result.append (backslashes * 2, L'\\');
    result.push_back (L'\"');
    return result;
}

std::vector<wchar_t> makeCommandLine (const juce::File& executable,
                                      const juce::StringArray& arguments)
{
    auto command = quoteWindowsArgument (asWide (executable.getFullPathName()));
    for (const auto& argument : arguments)
    {
        command.push_back (L' ');
        command += quoteWindowsArgument (asWide (argument));
    }
    command.push_back (L'\0');
    return { command.begin(), command.end() };
}

ScopedHandle createKillOnCloseJob (juce::String& error)
{
    ScopedHandle job (CreateJobObjectW (nullptr, nullptr));
    if (! job)
    {
        error = windowsError ("Could not create the OpenSeeFace process job",
                              GetLastError());
        return {};
    }

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (! SetInformationJobObject (job.get(),
                                   JobObjectExtendedLimitInformation,
                                   &limits,
                                   sizeof (limits)))
    {
        error = windowsError ("Could not configure OpenSeeFace orphan protection",
                              GetLastError());
        return {};
    }
    return job;
}

bool assignAndResume (HANDLE job,
                      PROCESS_INFORMATION& processInformation,
                      juce::String& error)
{
    if (! AssignProcessToJobObject (job, processInformation.hProcess))
    {
        error = windowsError ("Could not assign OpenSeeFace to its process job",
                              GetLastError());
        TerminateProcess (processInformation.hProcess, 1);
        WaitForSingleObject (processInformation.hProcess, 1000);
        return false;
    }

    if (ResumeThread (processInformation.hThread) == static_cast<DWORD> (-1))
    {
        error = windowsError ("Could not resume OpenSeeFace", GetLastError());
        TerminateJobObject (job, 1);
        WaitForSingleObject (processInformation.hProcess, 1000);
        return false;
    }
    return true;
}

void appendDiagnosticTail (std::string& tail, const char* bytes, std::size_t count)
{
    if (count >= maximumDiagnosticTailBytes)
    {
        tail.assign (bytes + count - maximumDiagnosticTailBytes,
                     maximumDiagnosticTailBytes);
        return;
    }

    const auto overflow = tail.size() + count > maximumDiagnosticTailBytes
        ? tail.size() + count - maximumDiagnosticTailBytes
        : 0;
    if (overflow > 0)
        tail.erase (0, overflow);
    tail.append (bytes, count);
}

bool containsCameraOpenFailureMarker (const std::string& bytes)
{
    auto normalized = bytes;
    std::transform (normalized.begin(), normalized.end(), normalized.begin(),
                    [] (unsigned char character)
                    { return static_cast<char> (std::tolower (character)); });
    if (normalized.find ("dshowcapture exception") != std::string::npos
        || normalized.find ("failed to start capture") != std::string::npos
        || normalized.find ("there was no valid input") != std::string::npos
        || normalized.find ("could not open camera") != std::string::npos
        || normalized.find ("failed to open camera") != std::string::npos)
        return true;
    return false;
}

juce::String startupFailureForOutput (DWORD exitCode, bool cameraOpenFailure)
{
    if (cameraOpenFailure)
        return "OpenSeeFace could not open the selected camera. It may be unavailable "
               "or in use by another application.";
    return "OpenSeeFace exited with code " + juce::String ((int) exitCode) + ".";
}

struct CapturedProcessResult
{
    juce::String output;
    juce::String error;
    DWORD exitCode = 0;
    bool timedOut = false;
};

CapturedProcessResult runCapturedProcess (const juce::File& executable,
                                          const juce::StringArray& arguments,
                                          int timeoutMs)
{
    CapturedProcessResult result;
    timeoutMs = juce::jlimit (minimumProcessTimeoutMs,
                              maximumProcessTimeoutMs,
                              timeoutMs);

    auto job = createKillOnCloseJob (result.error);
    if (! job)
        return result;

    SECURITY_ATTRIBUTES attributes { sizeof (SECURITY_ATTRIBUTES), nullptr, TRUE };
    HANDLE rawRead = nullptr;
    HANDLE rawWrite = nullptr;
    if (! CreatePipe (&rawRead, &rawWrite, &attributes, 0))
    {
        result.error = windowsError ("Could not create camera-list output pipe",
                                     GetLastError());
        return result;
    }
    ScopedHandle readPipe (rawRead);
    ScopedHandle writePipe (rawWrite);
    if (! SetHandleInformation (readPipe.get(), HANDLE_FLAG_INHERIT, 0))
    {
        result.error = windowsError ("Could not protect the camera-list read pipe",
                                     GetLastError());
        return result;
    }

    ScopedHandle nullInput (CreateFileW (L"NUL", GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         &attributes, OPEN_EXISTING, 0, nullptr));
    if (! nullInput)
    {
        result.error = windowsError ("Could not open the null input device",
                                     GetLastError());
        return result;
    }

    STARTUPINFOW startup {};
    startup.cb = sizeof (startup);
    startup.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = nullInput.get();
    startup.hStdOutput = writePipe.get();
    startup.hStdError = writePipe.get();

    PROCESS_INFORMATION processInformation {};
    auto commandLine = makeCommandLine (executable, arguments);
    const auto executablePath = asWide (executable.getFullPathName());
    const auto workingDirectory = asWide (executable.getParentDirectory()
                                              .getFullPathName());
    if (! CreateProcessW (executablePath.c_str(), commandLine.data(), nullptr,
                          nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                          nullptr, workingDirectory.c_str(), &startup,
                          &processInformation))
    {
        result.error = windowsError ("Could not launch OpenSeeFace camera listing",
                                     GetLastError());
        return result;
    }

    ScopedHandle process (processInformation.hProcess);
    ScopedHandle thread (processInformation.hThread);
    if (! assignAndResume (job.get(), processInformation, result.error))
        return result;

    writePipe.reset();
    nullInput.reset();

    std::string outputBytes;
    outputBytes.reserve (4096);
    const auto startedAt = GetTickCount64();
    bool finished = false;

    while (! finished)
    {
        DWORD available = 0;
        if (PeekNamedPipe (readPipe.get(), nullptr, 0, nullptr, &available, nullptr)
            && available > 0)
        {
            std::array<char, 4096> chunk {};
            DWORD bytesRead = 0;
            const auto requested = (DWORD) juce::jmin<std::size_t> (
                chunk.size(), available);
            if (ReadFile (readPipe.get(), chunk.data(), requested, &bytesRead, nullptr)
                && bytesRead > 0)
            {
                if (outputBytes.size() + bytesRead > maximumCapturedOutputBytes)
                {
                    result.error = "OpenSeeFace camera listing exceeded 1 MiB.";
                    TerminateJobObject (job.get(), 1);
                    WaitForSingleObject (process.get(), 1000);
                    return result;
                }
                outputBytes.append (chunk.data(), bytesRead);
            }
        }

        const auto wait = WaitForSingleObject (process.get(), 10);
        finished = wait == WAIT_OBJECT_0;
        if (! finished && GetTickCount64() - startedAt >= (ULONGLONG) timeoutMs)
        {
            result.timedOut = true;
            result.error = "OpenSeeFace camera listing timed out.";
            TerminateJobObject (job.get(), 1);
            WaitForSingleObject (process.get(), 1000);
            return result;
        }
        if (! finished && wait == WAIT_FAILED)
        {
            result.error = windowsError ("Could not wait for OpenSeeFace camera listing",
                                         GetLastError());
            TerminateJobObject (job.get(), 1);
            WaitForSingleObject (process.get(), 1000);
            return result;
        }
    }

    for (;;)
    {
        DWORD available = 0;
        if (! PeekNamedPipe (readPipe.get(), nullptr, 0, nullptr, &available, nullptr)
            || available == 0)
            break;
        std::array<char, 4096> chunk {};
        DWORD bytesRead = 0;
        const auto requested = (DWORD) juce::jmin<std::size_t> (chunk.size(), available);
        if (! ReadFile (readPipe.get(), chunk.data(), requested, &bytesRead, nullptr)
            || bytesRead == 0)
            break;
        if (outputBytes.size() + bytesRead > maximumCapturedOutputBytes)
        {
            result.error = "OpenSeeFace camera listing exceeded 1 MiB.";
            return result;
        }
        outputBytes.append (chunk.data(), bytesRead);
    }

    GetExitCodeProcess (process.get(), &result.exitCode);
    result.output = juce::String::fromUTF8 (outputBytes.data(),
                                           (int) outputBytes.size());
    if (result.exitCode != 0)
        result.error = "OpenSeeFace camera listing exited with code "
                     + juce::String ((int) result.exitCode) + ".";
    return result;
}
#endif
} // namespace

struct ManagedOpenSeeFaceProcess::Impl
{
    // Serializes start/stop ownership transfers. Snapshot deliberately does
    // not take this lock; it only observes the short state lock below.
    juce::CriticalSection lifecycleLock;
    mutable juce::CriticalSection lock;
    juce::String lastError;

#if JUCE_WINDOWS
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    HANDLE diagnosticReadPipe = nullptr;
    DWORD processId = 0;
    std::optional<DWORD> lastExitCode;
    std::string diagnosticTail;
    std::string diagnosticMarkerWindow;
    bool cameraOpenFailureDetected = false;
    std::atomic<bool> diagnosticStop { false };
    std::thread diagnosticDrainer;

    void appendDiagnosticOutput (const char* bytes, std::size_t count);
    void drainDiagnosticOutput (HANDLE readPipe) noexcept;
#endif
};

#if JUCE_WINDOWS
void ManagedOpenSeeFaceProcess::Impl::appendDiagnosticOutput (const char* bytes,
                                                               std::size_t count)
{
    appendDiagnosticTail (diagnosticTail, bytes, count);
    diagnosticMarkerWindow.append (bytes, count);
    cameraOpenFailureDetected = cameraOpenFailureDetected
                             || containsCameraOpenFailureMarker (diagnosticMarkerWindow);
    if (diagnosticMarkerWindow.size() > maximumDiagnosticMarkerBytes)
        diagnosticMarkerWindow.erase (
            0, diagnosticMarkerWindow.size() - maximumDiagnosticMarkerBytes);
}

void ManagedOpenSeeFaceProcess::Impl::drainDiagnosticOutput (HANDLE readPipe) noexcept
{
    // This is the only blocking-capable lifecycle worker. A single bounded
    // chunk is consumed per turn, then it yields; snapshots merely copy state.
    while (! diagnosticStop.load (std::memory_order_acquire))
    {
        DWORD available = 0;
        if (! PeekNamedPipe (readPipe, nullptr, 0, nullptr, &available, nullptr))
            return;
        if (available == 0)
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
            continue;
        }

        std::array<char, 4096> chunk {};
        DWORD bytesRead = 0;
        const auto requested = (DWORD) juce::jmin<std::size_t> (
            chunk.size(), available);
        if (! ReadFile (readPipe, chunk.data(), requested, &bytesRead, nullptr)
            || bytesRead == 0)
            return;

        {
            const juce::ScopedLock scopedLock (lock);
            appendDiagnosticOutput (chunk.data(), bytesRead);
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
    }
}
#endif

ManagedOpenSeeFaceProcess::ManagedOpenSeeFaceProcess()
    : impl (std::make_unique<Impl>())
{
}

ManagedOpenSeeFaceProcess::~ManagedOpenSeeFaceProcess()
{
    juce::String ignored;
    ManagedOpenSeeFaceProcess::stop (1500, ignored);
}

OpenSeeFaceCameraListResult ManagedOpenSeeFaceProcess::listCameras (
    const juce::File& executable,
    int timeoutMs)
{
    OpenSeeFaceCameraListResult result;
    if (! validateExecutable (executable, result.error))
        return result;

#if JUCE_WINDOWS
    // Mode 1 includes the real DirectShow index. Mode 2, used by the original
    // launcher, emits names only and forces callers to infer sequential IDs.
    const auto process = runCapturedProcess (executable,
                                             { "--list-cameras", "1" },
                                             timeoutMs);
    result.diagnosticOutput = process.output;
    result.error = process.error;
    result.timedOut = process.timedOut;
    if (result.error.isNotEmpty())
        return result;

    const auto lines = juce::StringArray::fromLines (process.output);
    for (const auto& untrimmed : lines)
    {
        const auto line = untrimmed.trim();
        const auto colon = line.indexOfChar (':');
        if (colon <= 0)
            continue;

        const auto indexText = line.substring (0, colon).trim();
        if (indexText.isEmpty() || ! indexText.containsOnly ("0123456789"))
            continue;

        const auto name = line.substring (colon + 1).trim();
        if (name.isEmpty())
            continue;
        const auto index = indexText.getIntValue();
        const auto duplicate = std::any_of (
            result.devices.begin(), result.devices.end(),
            [index] (const auto& device) { return device.index == index; });
        if (! duplicate)
            result.devices.push_back ({ index, name });
    }

    if (result.devices.empty())
        result.error = "OpenSeeFace did not report any cameras.";
#else
    juce::ignoreUnused (timeoutMs);
    result.error = "Managed OpenSeeFace is currently supported only on Windows.";
#endif
    return result;
}

bool ManagedOpenSeeFaceProcess::validateConfig (
    const ManagedOpenSeeFaceProcessConfig& config,
    juce::String& error)
{
    error = {};
    if (! validateExecutable (config.executable, error))
        return false;
    if (! config.modelDirectory.isDirectory())
    {
        error = "OpenSeeFace model directory does not exist: "
              + config.modelDirectory.getFullPathName();
        return false;
    }

    const auto requiredModel = modelFileName (config.model);
    if (requiredModel.isEmpty())
    {
        error = "OpenSeeFace model must be one of -3, -2, -1, 0, 1, 2, 3, or 4.";
        return false;
    }
    if (! config.modelDirectory.getChildFile (requiredModel).existsAsFile())
    {
        error = "OpenSeeFace model file is missing: "
              + config.modelDirectory.getChildFile (requiredModel).getFullPathName();
        return false;
    }

    if (config.cameraIndex < 0 || config.cameraIndex > 4096
        || config.targetPort < 1 || config.targetPort > 65535
        || config.width < 160 || config.width > 7680
        || config.height < 120 || config.height > 4320
        || config.framesPerSecond < 1 || config.framesPerSecond > 240
        || config.maximumThreads < 1 || config.maximumThreads > 64)
    {
        error = "OpenSeeFace numeric configuration is outside the supported range.";
        return false;
    }
    return true;
}

bool ManagedOpenSeeFaceProcess::start (
    const ManagedOpenSeeFaceProcessConfig& config,
    juce::String& error)
{
    const juce::ScopedLock lifecycleLock (impl->lifecycleLock);
    error = {};
    if (! validateConfig (config, error))
        return false;

    juce::String stopError;
    if (! stopUnderLifecycleLock (1500, stopError))
    {
        error = "Could not replace the previous OpenSeeFace process: " + stopError;
        return false;
    }

#if JUCE_WINDOWS
    auto job = createKillOnCloseJob (error);
    if (! job)
        return false;

    SECURITY_ATTRIBUTES attributes { sizeof (SECURITY_ATTRIBUTES), nullptr, TRUE };
    ScopedHandle nullInput (CreateFileW (L"NUL", GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         &attributes, OPEN_EXISTING, 0, nullptr));
    HANDLE rawDiagnosticRead = nullptr;
    HANDLE rawDiagnosticWrite = nullptr;
    if (! CreatePipe (&rawDiagnosticRead, &rawDiagnosticWrite, &attributes, 0))
    {
        error = windowsError ("Could not create the OpenSeeFace diagnostic pipe",
                              GetLastError());
        return false;
    }
    ScopedHandle diagnosticRead (rawDiagnosticRead);
    ScopedHandle diagnosticWrite (rawDiagnosticWrite);
    if (! SetHandleInformation (diagnosticRead.get(), HANDLE_FLAG_INHERIT, 0))
    {
        error = windowsError ("Could not protect the OpenSeeFace diagnostic pipe",
                              GetLastError());
        return false;
    }
    if (! nullInput)
    {
        error = windowsError ("Could not open the OpenSeeFace null input stream",
                              GetLastError());
        return false;
    }

    const juce::StringArray arguments {
        "--ip", "127.0.0.1",
        "--port", juce::String (config.targetPort),
        "--model-dir", config.modelDirectory.getFullPathName(),
        "--capture", juce::String (config.cameraIndex),
        "--width", juce::String (config.width),
        "--height", juce::String (config.height),
        "--fps", juce::String (config.framesPerSecond),
        "--max-threads", juce::String (config.maximumThreads),
        "--model", juce::String (config.model),
        "--faces", "1",
        "-s", "1",
        "-v", "0",
        "--gaze-tracking", "0",
        "--no-3d-adapt", "1",
        "--use-dshowcapture", "1",
        "--priority", "1"
    };

    STARTUPINFOW startup {};
    startup.cb = sizeof (startup);
    startup.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = nullInput.get();
    startup.hStdOutput = diagnosticWrite.get();
    startup.hStdError = diagnosticWrite.get();

    PROCESS_INFORMATION processInformation {};
    auto commandLine = makeCommandLine (config.executable, arguments);
    const auto executablePath = asWide (config.executable.getFullPathName());
    const auto workingDirectory = asWide (config.executable.getParentDirectory()
                                              .getFullPathName());
    if (! CreateProcessW (executablePath.c_str(), commandLine.data(), nullptr,
                          nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                          nullptr, workingDirectory.c_str(), &startup,
                          &processInformation))
    {
        error = windowsError ("Could not launch OpenSeeFace", GetLastError());
        return false;
    }

    ScopedHandle process (processInformation.hProcess);
    ScopedHandle thread (processInformation.hThread);
    if (! assignAndResume (job.get(), processInformation, error))
        return false;

    // The parent's write end must be closed so a completed child produces EOF.
    diagnosticWrite.reset();

    {
        const juce::ScopedLock lock (impl->lock);
        impl->job = job.release();
        impl->process = process.release();
        impl->diagnosticReadPipe = diagnosticRead.release();
        impl->processId = processInformation.dwProcessId;
        impl->lastExitCode.reset();
        impl->lastError = {};
        impl->diagnosticTail.clear();
        impl->diagnosticMarkerWindow.clear();
        impl->cameraOpenFailureDetected = false;
        impl->diagnosticStop.store (false, std::memory_order_release);
    }
    try
    {
        const auto readPipe = impl->diagnosticReadPipe;
        impl->diagnosticDrainer = std::thread ([state = impl.get(), readPipe]
        {
            state->drainDiagnosticOutput (readPipe);
        });
    }
    catch (const std::exception& exception)
    {
        juce::String ignored;
        stopUnderLifecycleLock (1500, ignored);
        error = "Could not start the OpenSeeFace diagnostic reader: "
              + juce::String (exception.what());
        return false;
    }
    return true;
#else
    error = "Managed OpenSeeFace is currently supported only on Windows.";
    const juce::ScopedLock lock (impl->lock);
    impl->lastError = error;
    return false;
#endif
}

bool ManagedOpenSeeFaceProcess::stop (int timeoutMs, juce::String& error) noexcept
{
    const juce::ScopedLock lifecycleLock (impl->lifecycleLock);
    return stopUnderLifecycleLock (timeoutMs, error);
}

bool ManagedOpenSeeFaceProcess::stopUnderLifecycleLock (
    int timeoutMs, juce::String& error) noexcept
{
    error = {};
#if JUCE_WINDOWS
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    HANDLE diagnosticReadPipe = nullptr;
    std::thread diagnosticDrainer;
    {
        const juce::ScopedLock lock (impl->lock);
        job = impl->job;
        process = impl->process;
        diagnosticReadPipe = impl->diagnosticReadPipe;
        impl->diagnosticStop.store (true, std::memory_order_release);
        diagnosticDrainer = std::move (impl->diagnosticDrainer);
        impl->job = nullptr;
        impl->process = nullptr;
        impl->diagnosticReadPipe = nullptr;
        impl->processId = 0;
    }

    if (job == nullptr && process == nullptr && ! diagnosticDrainer.joinable())
        return true;

    bool stopped = true;
    DWORD exitCode = 0;
    if (process != nullptr
        && GetExitCodeProcess (process, &exitCode)
        && exitCode == STILL_ACTIVE)
    {
        if (job != nullptr)
            TerminateJobObject (job, 0);
        else
            TerminateProcess (process, 0);

        const auto wait = WaitForSingleObject (
            process,
            (DWORD) juce::jlimit (minimumProcessTimeoutMs,
                                  maximumProcessTimeoutMs,
                                  timeoutMs));
        stopped = wait == WAIT_OBJECT_0;
        if (! stopped)
        {
            TerminateProcess (process, 1);
            WaitForSingleObject (process, 250);
            error = "OpenSeeFace did not stop within the requested timeout; "
                    "the kill-on-close job was released.";
        }
        GetExitCodeProcess (process, &exitCode);
    }

    // Closing this handle is the final orphan guarantee even after a timeout.
    if (job != nullptr)
        CloseHandle (job);
    if (process != nullptr)
        CloseHandle (process);
    if (diagnosticDrainer.joinable())
        diagnosticDrainer.join();
    if (diagnosticReadPipe != nullptr)
        CloseHandle (diagnosticReadPipe);

    const juce::ScopedLock lock (impl->lock);
    if (exitCode != STILL_ACTIVE)
        impl->lastExitCode = exitCode;
    impl->lastError = error;
    return stopped;
#else
    juce::ignoreUnused (timeoutMs);
    return true;
#endif
}

ManagedOpenSeeFaceProcessSnapshot ManagedOpenSeeFaceProcess::snapshot() const
{
    ManagedOpenSeeFaceProcessSnapshot result;
    const juce::ScopedLock lock (impl->lock);
    result.lastError = impl->lastError;
#if JUCE_WINDOWS
    result.diagnosticTail = juce::String::fromUTF8 (impl->diagnosticTail.data(),
                                                     (int) impl->diagnosticTail.size());
    result.jobKillOnCloseActive = impl->job != nullptr;
    result.processId = impl->processId;
    result.exitCode = impl->lastExitCode;
    if (impl->process != nullptr)
    {
        DWORD exitCode = 0;
        if (GetExitCodeProcess (impl->process, &exitCode))
        {
            result.running = exitCode == STILL_ACTIVE;
            if (! result.running)
            {
                result.exitCode = exitCode;
                if (impl->cameraOpenFailureDetected
                    || impl->lastError.isEmpty())
                    impl->lastError = startupFailureForOutput (exitCode,
                                                    impl->cameraOpenFailureDetected);
                result.lastError = impl->lastError;
            }
        }
        else
        {
            result.lastError = windowsError ("Could not query OpenSeeFace process",
                                             GetLastError());
        }
    }
#endif
    return result;
}
} // namespace xtc::head_tracking
