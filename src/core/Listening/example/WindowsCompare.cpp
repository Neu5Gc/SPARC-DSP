#define NOMINMAX
#include "Compare.h"
#include <iterator>
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

namespace
{
namespace fs = std::filesystem;
constexpr wchar_t title[] = L"SPARC DSP · 청취 비교";

// Keep cancellation separate from a failed dialog. Never let the picker
// change the working directory, create a test file or add a recent item.
fs::path choose(bool save)
{
    std::array<wchar_t, 32768> name{};
    if (save)
    {
        constexpr wchar_t suggestion[] = L"SPARC 비교.html";
        std::copy_n(suggestion, std::size(suggestion), name.begin());
    }
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.lpstrFile = name.data();
    dialog.nMaxFile = static_cast<DWORD>(name.size());
    dialog.lpstrTitle = save ? L"비교 페이지 저장 · 처음 30초까지 음원이 포함됩니다"
                             : L"SPARC DSP · 헤드폰으로 비교할 스테레오 WAV 선택";
    dialog.lpstrFilter = save ? L"비교 페이지 (*.html)\0*.html\0"
                              : L"스테레오 WAV (*.wav)\0*.wav\0";
    dialog.lpstrDefExt = save ? L"html" : L"wav";
    dialog.Flags = OFN_EXPLORER | OFN_DONTADDTORECENT | OFN_NOCHANGEDIR
                 | OFN_HIDEREADONLY | OFN_PATHMUSTEXIST
                 | (save ? OFN_NOTESTFILECREATE : OFN_FILEMUSTEXIST);
    if (save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog))
        return fs::path(name.data());
    if (CommDlgExtendedError()) throw std::runtime_error("File picker failed");
    return {};
}

// The shell owns the progress window. Only count completed render paths.
struct Progress
{
    IProgressDialog* dialog = nullptr;
    Progress(const Progress&) = delete;
    Progress& operator=(const Progress&) = delete;
    Progress()
    {
        if (SUCCEEDED(CoCreateInstance(CLSID_ProgressDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dialog))))
        {
            dialog->SetTitle(title);
            dialog->SetLine(1, L"스테레오 WAV를 읽고 있습니다.", FALSE, nullptr);
            dialog->StartProgressDialog(nullptr, nullptr, PROGDLG_NOCANCEL | PROGDLG_NOTIME, nullptr);
        }
    }
    ~Progress()
    {
        if (dialog)
        {
            dialog->StopProgressDialog();
            dialog->Release();
        }
    }
    void update(unsigned done) const
    {
        if (!dialog) return;
        dialog->SetLine(1, done < 4 ? L"네 가지 청취 방식을 준비하고 있습니다."
                                    : L"비교 페이지를 저장하고 있습니다.", FALSE, nullptr);
        dialog->SetProgress(done, 5);
    }
};

int run()
{
    const auto input = choose(false);
    if (input.empty()) return 0;
    fs::path page;
    for (;;)
    {
        page = choose(true);
        if (page.empty()) return 0;
        // Only open our completed HTML document through its file association.
        // Never invoke a command interpreter or pass through another extension.
        if (_wcsicmp(page.extension().c_str(), L".html") != 0
            || page.relative_path().native().find(L':') != std::wstring::npos)
        {
            MessageBoxW(nullptr, L"파일 이름을 .html로 끝내 주세요.", title, MB_ICONINFORMATION);
            continue;
        }
        if (!fs::exists(page)) break;
        MessageBoxW(nullptr, L"같은 이름의 파일이 있습니다. 다른 이름을 선택하세요.", title, MB_ICONINFORMATION);
    }

    bool writing = false;
    try
    {
        Progress progress;
        audition::compare(input, page, [&](unsigned done)
        {
            writing = done == 4;
            progress.update(done);
        });
    }
    catch (const std::exception&)
    {
        MessageBoxW(nullptr, writing
            ? L"페이지를 저장하지 못했습니다. 쓰기 가능한 폴더에 새 이름으로 저장해 주세요."
            : L"음원을 처리하지 못했습니다. 32~96 kHz 스테레오 WAV를 확인해 주세요.\n"
              L"PCM 16·24·32비트와 32비트 부동소수점을 지원합니다. 긴 파일은 짧게 잘라 보세요.",
            title, MB_ICONERROR);
        return 1;
    }
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", page.c_str(),
                                               nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
    {
        const auto message = L"저장했습니다. 브라우저에서 다음 파일을 열어 주세요.\n\n" + page.wstring();
        MessageBoxW(nullptr, message.c_str(), title, MB_ICONINFORMATION);
    }
    return 0;
}
}

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    const auto result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int status = 1;
    try { status = run(); }
    catch (const std::exception&)
    {
        MessageBoxW(nullptr, L"파일 경로를 확인할 수 없습니다. 다른 폴더를 선택해 주세요.", title, MB_ICONERROR);
    }
    if (SUCCEEDED(result)) CoUninitialize();
    return status;
}
