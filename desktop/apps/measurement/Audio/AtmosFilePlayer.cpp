#include "AtmosFilePlayer.h"

#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <stdexcept>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace xtc
{
namespace
{
using State = AtmosFilePlayer::State;
using Snapshot = AtmosFilePlayer::Snapshot;
constexpr size_t maximumMessageBytes = 128 * 1024;

bool explicitWasapiDevice (const juce::String& id)
{
    return id.startsWith ("wasapi/") && id.length() > 7
        && ! id.substring (7).equalsIgnoreCase ("default")
        && ! id.containsAnyOf ("\r\n");
}

bool finiteNumber (const juce::var& value, double& number)
{
    if (! (value.isDouble() || value.isInt() || value.isInt64())) return false;
    number = static_cast<double> (value);
    return std::isfinite (number);
}

// Protocol policy is independent of processes, devices and the UI. In particular,
// a codec name never establishes Atmos, and requesting passthrough never proves
// that mpv did not fall back to PCM.
struct Protocol
{
    Snapshot value;
    int expectedTrack = 1;
    bool discovering = false, devicesReceived = false, versionReceived = false;
    bool pauseKnown = false, paused = true, playArmed = false, hadVerifiedPlayback = false, selectedTrackPresent = false;
    bool ended = false, failed = false;
    juce::String ao, activeFormat, problem;

    explicit Protocol (bool discovery, int track) : expectedTrack (track), discovering (discovery)
    { value.state = State::preparing; }

    void fail (const juce::String& reason)
    {
        if (failed) return;
        failed = true; problem = reason; value.state = State::failed;
        value.message = reason; value.bitstreamVerified = false;
    }

    void property (const juce::String& name, const juce::var& data)
    {
        if (name == "mpv-version")
        {
            if (data.isString()) { value.playerVersion = data.toString(); versionReceived = true; }
        }
        else if (name == "audio-device-list")
        {
            if (! data.isArray()) { fail (juce::String::fromUTF8 ("mpv에서 오디오 장치 목록을 읽지 못했습니다.")); return; }
            value.devices.clear();
            for (const auto& device : *data.getArray())
            {
                const auto id = device["name"].toString();
                if (explicitWasapiDevice (id))
                {
                    if (value.devices.size() >= 256) { fail (juce::String::fromUTF8 ("재생 장치가 너무 많습니다.")); return; }
                    const auto duplicate = std::find_if (value.devices.begin(), value.devices.end(),
                        [&] (const auto& item) { return item.id == id; });
                    if (duplicate == value.devices.end())
                        value.devices.push_back ({ id, device["description"].toString() });
                }
            }
            devicesReceived = true;
        }
        else if (name == "track-list")
        {
            selectedTrackPresent = false;
            if (! data.isArray()) return;
            bool found = false;
            for (const auto& track : *data.getArray())
            {
                if (track["type"].toString() != "audio" || ! static_cast<bool> (track["selected"])) continue;
                if (static_cast<int> (track["id"]) != expectedTrack)
                { fail (juce::String::fromUTF8 ("mpv가 다른 오디오 트랙을 골랐습니다.")); return; }
                found = true;
                selectedTrackPresent = true;
                value.codec = track["codec"].toString();
                value.codecProfile = track["codec-profile"].toString();
                value.atmosSignalled = AtmosFilePlayer::isAtmosProfile (value.codecProfile);
                if (value.codec != "eac3" && value.codec != "truehd")
                { fail (juce::String::fromUTF8 ("E-AC-3 또는 TrueHD 오디오 트랙을 선택하세요. PCM과 다른 코덱은 Atmos 비트스트림으로 재생되지 않습니다.")); return; }
                break;
            }
            // Retain the last verified identity for provenance when mpv clears
            // active track properties as part of normal EOF teardown.
            selectedTrackPresent = found;
        }
        else if (name == "current-ao")
        {
            ao = data.toString();
            if (ao.isNotEmpty() && ao != "wasapi") fail (juce::String::fromUTF8 ("Windows WASAPI 출력을 열지 못했습니다."));
        }
        else if (name == "audio-out-params")
        {
            activeFormat = data["format"].toString();
            if (activeFormat.isNotEmpty()) value.outputFormat = activeFormat;
            if (activeFormat.isNotEmpty() && ! AtmosFilePlayer::isBitstreamFormat (activeFormat))
                fail (juce::String::fromUTF8 ("mpv가 비트스트림이 아닌 PCM으로 재생해 리시버 측정을 중지했습니다."));
        }
        else if (name == "pause")
        {
            if (data.isBool())
            {
                pauseKnown = true; paused = static_cast<bool> (data);
                if (! paused && ! playArmed && ! discovering)
                    fail (juce::String::fromUTF8 ("녹음 준비 전에 재생이 시작됐습니다."));
            }
        }
        else if (name == "duration" || name == "time-pos")
        {
            double number = 0;
            if (finiteNumber (data, number) && number >= 0)
            {
                if (name == "duration") value.durationSeconds = number;
                else value.positionSeconds = number;
            }
        }
    }

    void message (const juce::var& json)
    {
        if (! json.isObject()) { fail (juce::String::fromUTF8 ("mpv의 응답을 읽지 못했습니다.")); return; }
        const auto event = json["event"].toString();
        if (event == "property-change") property (json["name"].toString(), json["data"]);
        else if (event == "end-file")
        {
            ended = true;
            if (json["reason"].toString() != "eof" || ! hadVerifiedPlayback)
                fail (juce::String::fromUTF8 ("파일이 끝까지 재생되지 않았습니다: ") + json["reason"].toString());
        }
        else if (event == "shutdown")
        {
            if (! ended) fail (juce::String::fromUTF8 ("재생 프로그램이 예기치 않게 종료됐습니다."));
        }
        else if (event == "seek" && hadVerifiedPlayback)
            fail (juce::String::fromUTF8 ("측정 중 재생 위치가 바뀌었습니다."));
        else if (json.hasProperty ("request_id"))
        {
            const int id = static_cast<int> (json["request_id"]);
            const auto error = json["error"].toString();
            if (error != "success")
            {
                // Missing properties while the file is loading are normal. All
                // required properties still have to pass the readiness deadline.
                if (id == 1 || id == 2 || id == 50)
                    fail (juce::String::fromUTF8 ("mpv 명령 실패: ") + error);
                return;
            }
            if (id == 1) property ("audio-device-list", json["data"]);
            else if (id == 2) property ("mpv-version", json["data"]);
        }
    }

    bool verified() const
    {
        return selectedTrackPresent && ao == "wasapi"
            && ((value.codec == "eac3" && activeFormat == "spdif-eac3")
                || (value.codec == "truehd" && activeFormat == "spdif-truehd"));
    }

    void update()
    {
        if (failed) return;
        if (discovering)
        {
            if (devicesReceived && versionReceived)
            {
                value.state = State::finished;
                value.message = value.devices.empty() ? juce::String::fromUTF8 ("사용할 WASAPI 재생 장치가 없습니다.")
                    : juce::String::fromUTF8 ("리시버에 연결된 HDMI 출력을 선택하세요.");
            }
            return;
        }
        if (ended)
        {
            value.state = State::finished; value.bitstreamVerified = hadVerifiedPlayback;
            value.message = juce::String::fromUTF8 ("파일 재생이 끝났습니다. 리시버의 수신 상태와 스피커 연결은 직접 확인하세요.");
            return;
        }
        value.bitstreamVerified = verified();
        if (value.bitstreamVerified && pauseKnown && versionReceived)
        {
            if (paused && ! playArmed)
            {
                value.state = State::ready;
                value.message = value.atmosSignalled ? juce::String::fromUTF8 ("Atmos 정보를 확인했습니다. 비트스트림 출력이 준비됐고 재생은 일시 정지 상태입니다.")
                    : juce::String::fromUTF8 ("비트스트림 출력이 준비됐고 재생은 일시 정지 상태입니다. Atmos 정보는 확인하지 못했습니다.");
            }
            else if (! paused && playArmed)
            {
                hadVerifiedPlayback = true; value.state = State::playing;
                value.message = value.atmosSignalled ? juce::String::fromUTF8 ("Atmos 비트스트림 재생 중입니다. 리시버의 수신 상태는 확인하지 못했습니다.")
                    : juce::String::fromUTF8 ("비트스트림 재생 중입니다. Atmos 정보와 리시버의 수신 상태는 확인하지 못했습니다.");
            }
        }
    }
};

bool consumeLines (std::string& buffer, Protocol& protocol)
{
    if (buffer.size() > maximumMessageBytes)
    { protocol.fail (juce::String::fromUTF8 ("mpv의 응답이 너무 깁니다.")); return false; }
    for (;;)
    {
        const auto end = buffer.find ('\n');
        if (end == std::string::npos) break;
        auto line = juce::String::fromUTF8 (buffer.data(), static_cast<int> (end)).trim();
        buffer.erase (0, end + 1);
        if (line.isEmpty()) continue;
        juce::var parsed;
        if (juce::JSON::parse (line, parsed).failed())
        { protocol.fail (juce::String::fromUTF8 ("mpv의 응답을 읽지 못했습니다.")); return false; }
        protocol.message (parsed);
    }
    protocol.update();
    return ! protocol.failed;
}

class CancellableInput final : public juce::InputStream
{
public:
    CancellableInput (const juce::File& file, std::function<bool()> cancel)
        : stream (file), cancelled (std::move (cancel)) {}
    juce::int64 getTotalLength() override { return stream.getTotalLength(); }
    juce::int64 getPosition() override { return stream.getPosition(); }
    bool setPosition (juce::int64 position) override { return stream.setPosition (position); }
    bool isExhausted() override { return cancelled() || stream.isExhausted(); }
    int read (void* data, int bytes) override
    { return cancelled() ? 0 : stream.read (data, std::min (bytes, 64 * 1024)); }
    bool opened() const { return stream.openedOk(); }
private:
    juce::FileInputStream stream;
    std::function<bool()> cancelled;
};

#if JUCE_WINDOWS
struct Handle
{
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle (HANDLE handle) : value (handle) {}
    ~Handle() { if (valid()) CloseHandle (value); }
    bool valid() const { return value != nullptr && value != INVALID_HANDLE_VALUE; }
    Handle (const Handle&) = delete;
    Handle& operator= (const Handle&) = delete;
};

std::wstring quoteArgument (const juce::String& argument)
{
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const auto c : std::wstring (argument.toWideCharPointer()))
    {
        if (c == L'\\') { ++slashes; continue; }
        if (c == L'\"') result.append (slashes * 2 + 1, L'\\');
        else result.append (slashes, L'\\');
        slashes = 0; result += c;
    }
    result.append (slashes * 2, L'\\'); result += L'\"';
    return result;
}

struct Child
{
    Handle process;
    bool launch (const juce::StringArray& arguments)
    {
        std::wstring command;
        for (const auto& arg : arguments)
        { if (! command.empty()) command += L' '; command += quoteArgument (arg); }
        command.push_back (L'\0');
        STARTUPINFOW startup{}; startup.cb = sizeof (startup);
        startup.dwFlags = STARTF_USESHOWWINDOW; startup.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION info{};
        if (! CreateProcessW (arguments[0].toWideCharPointer(), command.data(), nullptr, nullptr,
                              FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) return false;
        process.value = info.hProcess; CloseHandle (info.hThread); return true;
    }
    bool running() const { return process.valid() && WaitForSingleObject (process.value, 0) == WAIT_TIMEOUT; }
    ~Child()
    {
        if (running()) { TerminateProcess (process.value, 1); WaitForSingleObject (process.value, 1000); }
    }
};

// One outstanding operation at a time, owned entirely by the control worker.
// Cancellation is completed before OVERLAPPED storage can leave scope.
bool pipeTransfer (HANDLE pipe, bool write, void* bytes, DWORD count, DWORD& transferred,
                   const std::function<bool()>& cancelled, int timeoutMs = 400)
{
    transferred = 0;
    Handle event (CreateEventW (nullptr, TRUE, FALSE, nullptr));
    if (! event.valid()) return false;
    OVERLAPPED op{}; op.hEvent = event.value;
    const BOOL immediate = write ? WriteFile (pipe, bytes, count, &transferred, &op)
                                 : ReadFile (pipe, bytes, count, &transferred, &op);
    if (immediate) return true;
    if (GetLastError() != ERROR_IO_PENDING) return false;
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;
    for (;;)
    {
        if (WaitForSingleObject (event.value, 10) == WAIT_OBJECT_0)
            return GetOverlappedResult (pipe, &op, &transferred, FALSE) != FALSE;
        if (cancelled() || juce::Time::getMillisecondCounterHiRes() >= deadline)
        {
            CancelIoEx (pipe, &op);
            // A local named-pipe cancellation must finish before reusing memory.
            GetOverlappedResult (pipe, &op, &transferred, TRUE);
            return false;
        }
    }
}

bool sendCommand (HANDLE pipe, juce::Array<juce::var> command, int request,
                  const std::function<bool()>& cancelled)
{
    auto object = std::make_unique<juce::DynamicObject>();
    object->setProperty ("command", juce::var (std::move (command)));
    object->setProperty ("request_id", request);
    auto text = juce::JSON::toString (juce::var (object.release()), true) + "\n";
    const auto bytes = text.toRawUTF8();
    DWORD done = 0;
    return pipeTransfer (pipe, true, const_cast<char*> (bytes), static_cast<DWORD> (text.getNumBytesAsUTF8()), done, cancelled)
        && done == text.getNumBytesAsUTF8();
}
#endif
}

AtmosFilePlayer::AtmosFilePlayer() : juce::Thread ("SPARC receiver playback") {}

AtmosFilePlayer::~AtmosFilePlayer()
{
    stop();
    // This is teardown only; no ordinary UI action joins the process worker.
    // Never force-kill a worker while it owns a pipe, process or mutex. Each
    // IPC operation is cancellable; teardown waits for its RAII cleanup. A slow
    // filesystem hash read may finish its current bounded chunk before exiting.
    stopThread (-1);
}

bool AtmosFilePlayer::isBitstreamFormat (const juce::String& format)
{ return format == "spdif-eac3" || format == "spdif-truehd"; }

bool AtmosFilePlayer::isAtmosProfile (const juce::String& profile)
{
    const auto normalized = profile.trim().toLowerCase();
    return normalized == "dolby digital plus + dolby atmos" || normalized == "dolby truehd + dolby atmos"
        || normalized == "dolby atmos";
}

void AtmosFilePlayer::publish (Snapshot state)
{ std::lock_guard<std::mutex> lock (mutex); current = std::move (state); }

AtmosFilePlayer::Snapshot AtmosFilePlayer::snapshot() const
{ std::lock_guard<std::mutex> lock (mutex); return current; }

bool AtmosFilePlayer::discover (const juce::File& executable)
{
    if (isThreadRunning()) return false;
    {
        std::lock_guard<std::mutex> lock (mutex);
        config = {}; config.executable = executable; discovery = true;
        current = {}; current.state = State::preparing; current.message = juce::String::fromUTF8 ("리시버 재생 장치를 찾는 중입니다...");
    }
    stopRequested.store (false); playRequested.store (false);
    if (startThread()) return true;
    auto failed = snapshot(); failed.state = State::failed; failed.message = juce::String::fromUTF8 ("재생 작업을 시작하지 못했습니다."); publish (failed);
    return false;
}

bool AtmosFilePlayer::prepare (Configuration settings)
{
    if (isThreadRunning()) return false;
    {
        std::lock_guard<std::mutex> lock (mutex);
        config = std::move (settings); discovery = false;
        current = {}; current.state = State::preparing; current.message = juce::String::fromUTF8 ("파일과 리시버 출력을 확인하는 중입니다...");
    }
    stopRequested.store (false); playRequested.store (false);
    if (startThread()) return true;
    auto failed = snapshot(); failed.state = State::failed; failed.message = juce::String::fromUTF8 ("재생 작업을 시작하지 못했습니다."); publish (failed);
    return false;
}

void AtmosFilePlayer::play()
{
    const auto state = snapshot();
    if (state.state == State::ready && state.bitstreamVerified) { playRequested.store (true); notify(); }
}

void AtmosFilePlayer::stop()
{ stopRequested.store (true); signalThreadShouldExit(); notify(); }

void AtmosFilePlayer::run()
{
    Configuration settings;
    bool scanning = false;
    { std::lock_guard<std::mutex> lock (mutex); settings = config; scanning = discovery; }
    const auto cancelled = [this] { return stopRequested.load() || threadShouldExit(); };
    Protocol protocol (scanning, settings.audioTrack);
    const auto fail = [&] (const juce::String& message) { protocol.fail (message); publish (protocol.value); };
    const auto stopped = [&]
    { protocol.value.state = State::stopped; protocol.value.message = juce::String::fromUTF8 ("재생을 중지했습니다."); protocol.value.bitstreamVerified = false; publish (protocol.value); };
    try
    {
        juce::int64 mediaSize = 0;
        juce::Time mediaModified;
        if (cancelled()) { stopped(); return; }
        if (! settings.executable.existsAsFile() || ! settings.executable.hasFileExtension ("exe"))
        { fail (juce::String::fromUTF8 ("설치된 mpv.exe를 선택하세요.")); return; }
        if (! scanning)
        {
            if (! explicitWasapiDevice (settings.deviceId))
            { fail (juce::String::fromUTF8 ("리시버가 연결된 WASAPI 출력을 직접 선택하세요. 기본 출력은 쓸 수 없습니다.")); return; }
            if (settings.audioTrack < 1 || settings.audioTrack > 1024)
            { fail (juce::String::fromUTF8 ("오디오 트랙 번호를 1~1024에서 고르세요.")); return; }
            if (! settings.media.existsAsFile() || settings.media.getSize() <= 0 || settings.media.getSize() > 8LL * 1024 * 1024 * 1024)
            { fail (juce::String::fromUTF8 ("8 GiB 이하의 파일을 선택하세요. 빈 파일은 쓸 수 없습니다.")); return; }
            mediaSize = settings.media.getSize();
            mediaModified = settings.media.getLastModificationTime();
            CancellableInput stream (settings.media, cancelled);
            if (! stream.opened()) { fail (juce::String::fromUTF8 ("재생할 파일을 읽지 못했습니다.")); return; }
            protocol.value.mediaSha256 = juce::SHA256 (stream, mediaSize).toHexString();
            if (cancelled()) { stopped(); return; }
            if (stream.getPosition() != mediaSize || settings.media.getSize() != mediaSize
                || settings.media.getLastModificationTime() != mediaModified)
            { fail (juce::String::fromUTF8 ("확인하는 동안 파일이 바뀌었거나 끝까지 읽지 못했습니다.")); return; }
        }
#if JUCE_WINDOWS
        const auto pipeName = "\\\\.\\pipe\\sparc-atmos-" + juce::Uuid().toString();
        juce::StringArray arguments { settings.executable.getFullPathName(), "--no-config", "--load-scripts=no",
            "--idle=yes", "--pause=yes", "--vid=no", "--terminal=no", "--input-terminal=no",
            "--input-default-bindings=no", "--input-media-keys=no", "--osc=no", "--ytdl=no",
            "--access-references=no", "--autoload-files=no",
            "--ordered-chapters=no", "--keep-open=no", "--input-ipc-server=" + pipeName };
        if (! scanning)
        {
            arguments.addArray ({ "--audio-device=" + settings.deviceId, "--audio-exclusive=yes",
                "--audio-spdif=eac3,truehd", "--audio-fallback-to-null=no", "--speed=1", "--volume=100",
                "--replaygain=no", "--audio-delay=0", "--aid=" + juce::String (settings.audioTrack),
                "--", settings.media.getFullPathName() });
        }
        Child child;
        if (! child.launch (arguments)) { fail (juce::String::fromUTF8 ("선택한 mpv.exe를 실행하지 못했습니다.")); return; }
        Handle pipe;
        const auto connectDeadline = juce::Time::getMillisecondCounterHiRes() + 8000;
        while (! cancelled() && child.running() && juce::Time::getMillisecondCounterHiRes() < connectDeadline)
        {
            pipe.value = CreateFileW (pipeName.toWideCharPointer(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (pipe.valid()) break;
            wait (20);
        }
        if (cancelled()) { stopped(); return; }
        if (! pipe.valid()) { fail (juce::String::fromUTF8 ("mpv와 연결하지 못했습니다. 선택한 실행 파일이 JSON IPC를 지원하는지 확인하세요.")); return; }
        if (! sendCommand (pipe.value, { "get_property", "mpv-version" }, 2, cancelled)
            || (scanning && ! sendCommand (pipe.value, { "get_property", "audio-device-list" }, 1, cancelled)))
        { if (cancelled()) stopped(); else fail (juce::String::fromUTF8 ("재생 정보를 요청하지 못했습니다.")); return; }
        if (! scanning)
        {
            int observer = 10;
            for (const auto* property : { "track-list", "current-ao", "audio-out-params", "pause", "duration", "time-pos" })
            {
                if (! sendCommand (pipe.value, { "observe_property", observer, property }, observer, cancelled))
                { if (cancelled()) stopped(); else fail (juce::String::fromUTF8 ("재생 상태를 확인하지 못했습니다.")); return; }
                ++observer;
            }
        }
        const auto prepareDeadline = juce::Time::getMillisecondCounterHiRes() + 15000;
        auto lastData = juce::Time::getMillisecondCounterHiRes();
        double lostTransportSince = 0, playDeadline = 0, lastPublished = 0, nextPoll = 0;
        double lastProgress = 0, lastPosition = 0;
        const auto unchangedFile = [&]
        { return scanning || (settings.media.getSize() == mediaSize && settings.media.getLastModificationTime() == mediaModified); };
        std::string input;
        std::array<char, 16384> bytes{};
        while (! cancelled())
        {
            DWORD available = 0;
            if (! PeekNamedPipe (pipe.value, nullptr, 0, nullptr, &available, nullptr))
            { fail (juce::String::fromUTF8 ("mpv와의 연결이 끊겼습니다.")); return; }
            int drained = 0;
            while (available > 0 && drained < 32)
            {
                DWORD got = 0;
                if (! pipeTransfer (pipe.value, false, bytes.data(), std::min<DWORD> (available, static_cast<DWORD> (bytes.size())), got, cancelled))
                { if (cancelled()) stopped(); else fail (juce::String::fromUTF8 ("재생 상태를 읽지 못했습니다.")); return; }
                input.append (bytes.data(), got);
                if (! consumeLines (input, protocol)) { publish (protocol.value); return; }
                lastData = juce::Time::getMillisecondCounterHiRes();
                ++drained;
                if (! PeekNamedPipe (pipe.value, nullptr, 0, nullptr, &available, nullptr)) break;
            }
            protocol.update();
            if (protocol.failed) { publish (protocol.value); return; }
            if (protocol.value.state == State::finished)
            {
                if (! unchangedFile()) { fail (juce::String::fromUTF8 ("재생 중 파일이 바뀌어 이 측정은 쓸 수 없습니다.")); return; }
                publish (protocol.value); return;
            }
            const auto now = juce::Time::getMillisecondCounterHiRes();
            if (! child.running()) { fail (juce::String::fromUTF8 ("재생이 끝나기 전에 mpv가 종료됐습니다.")); return; }
            if (protocol.value.state == State::preparing && now > prepareDeadline)
            { fail (juce::String::fromUTF8 ("비트스트림 확인 시간이 지났습니다. 리시버의 HDMI 출력과 오디오 트랙을 확인하세요.")); return; }
            if (protocol.value.state == State::ready && protocol.verified() && protocol.pauseKnown && protocol.paused
                && playRequested.exchange (false))
            {
                protocol.playArmed = true; playDeadline = now + 5000;
                if (! sendCommand (pipe.value, { "set_property", "pause", false }, 50, cancelled))
                { if (cancelled()) stopped(); else fail (juce::String::fromUTF8 ("파일 재생을 시작하지 못했습니다.")); return; }
            }
            if (protocol.playArmed && ! protocol.hadVerifiedPlayback && now > playDeadline)
            { fail (juce::String::fromUTF8 ("녹음을 준비했지만 재생이 시작되지 않았습니다.")); return; }
            if ((protocol.value.state == State::ready || protocol.hadVerifiedPlayback) && ! protocol.verified())
            {
                if (lostTransportSince == 0) lostTransportSince = now;
                if (now - lostTransportSince > 250)
                { fail (juce::String::fromUTF8 ("재생 중 비트스트림 출력이 끊겼습니다.")); return; }
            }
            else lostTransportSince = 0;
            if (protocol.hadVerifiedPlayback && protocol.pauseKnown && protocol.paused)
            { fail (juce::String::fromUTF8 ("리시버 측정 중 재생이 일시 정지됐습니다.")); return; }
            if (protocol.hadVerifiedPlayback)
            {
                if (lastProgress == 0 || protocol.value.positionSeconds > lastPosition + 0.01)
                { lastProgress = now; lastPosition = protocol.value.positionSeconds; }
                if (now - lastProgress > 5000)
                { fail (juce::String::fromUTF8 ("재생이 진행되지 않습니다. mpv와 리시버 연결을 확인하세요.")); return; }
            }
            // A bounded heartbeat detects a stuck/disconnected player even when
            // position notifications cease. The version command touches no device.
            if (now >= nextPoll)
            {
                if (! unchangedFile()) { fail (juce::String::fromUTF8 ("확인한 뒤 파일이 바뀌어 재생을 중지했습니다.")); return; }
                if (! sendCommand (pipe.value, { "get_property", "mpv-version" }, 2, cancelled))
                { if (cancelled()) stopped(); else fail (juce::String::fromUTF8 ("mpv와의 연결을 확인하지 못했습니다.")); return; }
                nextPoll = now + 1000;
            }
            if (now - lastData > 5000) { fail (juce::String::fromUTF8 ("mpv가 응답하지 않습니다.")); return; }
            if (now - lastPublished > 100)
            { publish (protocol.value); lastPublished = now; }
            wait (10);
        }
        // Closing the scoped process terminates only the player launched here.
        stopped();
#else
        fail (juce::String::fromUTF8 ("리시버로 파일을 재생하는 기능은 Windows에서만 쓸 수 있습니다."));
#endif
    }
    catch (const std::exception& error) { fail (juce::String::fromUTF8 ("재생 오류: ") + juce::String (error.what())); }
    catch (...) { fail (juce::String::fromUTF8 ("예기치 않은 재생 오류입니다.")); }
}

// Non-public test seam: exercises the same protocol policy used by the worker,
// without starting a process or opening an audio device.
bool runAtmosPlayerProtocolChecks (juce::String& failure)
{
    auto require = [&] (bool condition, const char* message)
    { if (! condition && failure.isEmpty()) failure = message; };
    auto send = [&] (Protocol& protocol, const char* json)
    { std::string buffer (json); buffer += '\n'; consumeLines (buffer, protocol); };
    const auto ready = [&] (Protocol& p)
    {
        send (p, R"({"request_id":2,"error":"success","data":"mpv test"})");
        send (p, R"({"event":"property-change","name":"track-list","data":[{"type":"audio","selected":true,"id":1,"codec":"eac3","codec-profile":"Dolby Digital Plus + Dolby Atmos"}]})");
        send (p, R"({"event":"property-change","name":"current-ao","data":"wasapi"})");
        send (p, R"({"event":"property-change","name":"audio-out-params","data":{"format":"spdif-eac3"}})");
        send (p, R"({"event":"property-change","name":"pause","data":true})");
    };
    Protocol normal (false, 1); ready (normal);
    require (normal.value.state == State::ready && normal.value.atmosSignalled && normal.value.bitstreamVerified,
             "Paused Atmos bitstream must become ready.");
    normal.playArmed = true;
    send (normal, R"({"event":"property-change","name":"pause","data":false})");
    require (normal.value.state == State::playing, "Only armed unpause starts verified playback.");
    send (normal, R"({"event":"property-change","name":"track-list","data":[]})");
    send (normal, R"({"event":"property-change","name":"audio-out-params","data":null})");
    require (! normal.verified(), "Cleared active transport cannot remain verified.");
    send (normal, R"({"event":"end-file","reason":"eof"})");
    require (normal.value.state == State::finished && normal.value.codec == "eac3"
             && normal.value.outputFormat == "spdif-eac3", "Normal EOF teardown preserves verified identity and completes playback.");
    Protocol fallback (false, 1); ready (fallback);
    send (fallback, R"({"event":"property-change","name":"audio-out-params","data":{"format":"float"}})");
    require (fallback.failed && ! fallback.value.bitstreamVerified, "PCM fallback must latch failure.");
    send (fallback, R"({"event":"end-file","reason":"eof"})");
    require (fallback.value.state == State::failed, "EOF cannot overwrite fallback failure.");
    Protocol unknown (false, 1); ready (unknown);
    send (unknown, R"({"event":"property-change","name":"track-list","data":[{"type":"audio","selected":true,"id":1,"codec":"eac3"}]})");
    require (unknown.value.state == State::ready && ! unknown.value.atmosSignalled,
             "Ordinary EAC3 is playable but not proof of Atmos.");
    Protocol trueHd (false, 1);
    send (trueHd, R"({"request_id":2,"error":"success","data":"mpv test"})");
    send (trueHd, R"({"event":"property-change","name":"track-list","data":[{"type":"audio","selected":true,"id":1,"codec":"truehd","codec-profile":"Dolby TrueHD + Dolby Atmos"}]})");
    send (trueHd, R"({"event":"property-change","name":"current-ao","data":"wasapi"})");
    send (trueHd, R"({"event":"property-change","name":"audio-out-params","data":{"format":"spdif-truehd","samplerate":192000,"channel-count":8}})");
    send (trueHd, R"({"event":"property-change","name":"pause","data":true})");
    require (trueHd.value.state == State::ready && trueHd.value.atmosSignalled,
             "TrueHD transport rate and channel count must not be mistaken for decoded layout.");
    Protocol mismatch (false, 1); ready (mismatch);
    send (mismatch, R"({"event":"property-change","name":"audio-out-params","data":{"format":"spdif-truehd"}})");
    require (! mismatch.verified() && ! mismatch.value.bitstreamVerified,
             "Transport must correspond to the selected codec.");
    Protocol noVersion (false, 1); ready (noVersion);
    noVersion.versionReceived = false; noVersion.value.state = State::preparing; noVersion.update();
    require (noVersion.value.state == State::preparing, "Readiness requires backend version provenance.");
    Protocol noCodec (false, 1); ready (noCodec);
    send (noCodec, R"({"event":"property-change","name":"track-list","data":[{"type":"audio","selected":true,"id":1}]})");
    require (noCodec.failed, "Missing selected codec cannot pass readiness.");
    Protocol lostTrack (false, 1); ready (lostTrack);
    send (lostTrack, R"({"event":"property-change","name":"track-list","data":[]})");
    require (! lostTrack.verified() && ! lostTrack.value.bitstreamVerified,
             "Disappearing selected track revokes transport verification.");
    Protocol badTrack (false, 2); ready (badTrack);
    require (badTrack.failed, "Different audio track selection must fail.");
    Protocol early (false, 1); ready (early);
    send (early, R"({"event":"end-file","reason":"eof"})");
    require (early.failed, "EOF before armed playback must fail.");
    Protocol unarmed (false, 1); ready (unarmed);
    send (unarmed, R"({"event":"property-change","name":"pause","data":false})");
    require (unarmed.failed, "Unarmed autoplay must fail.");
    Protocol wrongAo (false, 1); ready (wrongAo);
    send (wrongAo, R"({"event":"property-change","name":"current-ao","data":"null"})");
    require (wrongAo.failed, "Null output cannot establish playback.");
    Protocol scan (true, 1);
    send (scan, R"({"request_id":1,"error":"success","data":[{"name":"auto"},{"name":"wasapi/default"},{"name":"wasapi/{123}","description":"Receiver"},{"name":"wasapi/{123}","description":"duplicate"}]})");
    send (scan, R"({"request_id":2,"error":"success","data":"mpv test"})");
    require (scan.value.state == State::finished && scan.value.devices.size() == 1,
             "Discovery requires version and unique explicit WASAPI endpoints.");
    Protocol malformed (false, 1);
    std::string invalid = "{broken}\n"; consumeLines (invalid, malformed);
    require (malformed.failed, "Malformed JSON must fail closed.");
    Protocol tooLarge (false, 1);
    std::string oversized (maximumMessageBytes + 1, ' '); consumeLines (oversized, tooLarge);
    require (tooLarge.failed, "IPC input must be bounded.");
    Protocol fragmented (true, 1);
    std::string fragment = R"({"request_id":2,"error":"success","data":)";
    require (consumeLines (fragment, fragmented) && ! fragmented.versionReceived,
             "Incomplete IPC line must wait for its remaining bytes.");
    fragment += "\"mpv fragmented\"}\n";
    require (consumeLines (fragment, fragmented) && fragmented.value.playerVersion == "mpv fragmented",
             "Fragmented messages must reassemble without loss.");
    require (! explicitWasapiDevice ("wasapi/default") && ! explicitWasapiDevice ("auto")
             && explicitWasapiDevice ("wasapi/{receiver}"), "Default endpoints must be rejected.");
#if JUCE_WINDOWS
    require (quoteArgument ("C:\\folder name\\mpv.exe") == L"\"C:\\folder name\\mpv.exe\""
             && quoteArgument ("a\"b\\") == L"\"a\\\"b\\\\\"", "Windows argument quoting must preserve spaces, quotes and trailing slashes.");
#endif
    return failure.isEmpty();
}
}
