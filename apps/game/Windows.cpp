// SPDX-License-Identifier: Apache-2.0
#include "Avr.h"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <commctrl.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace
{
using namespace game;
using Microsoft::WRL::ComPtr;
using Text=std::wstring;
struct Error { Text message; };
void require(HRESULT hr, const wchar_t* what=L"장치 연결이 끊겼습니다. 장치 목록을 새로 고친 뒤 다시 시작하세요.")
{
    if (FAILED(hr))
    {
        wchar_t code[20]{};
        swprintf_s(code,L" (0x%08X)",unsigned(hr));
        throw Error{Text(what)+code};
    }
}
struct Apartment
{
    HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    ~Apartment() { if(SUCCEEDED(hr)) CoUninitialize(); }
};
struct Endpoint { Text name,id; };
ComPtr<IMMDeviceEnumerator> manager()
{
    ComPtr<IMMDeviceEnumerator> devices;
    require(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&devices)));
    return devices;
}
std::vector<Endpoint> endpoints()
{
    ComPtr<IMMDeviceCollection> list;
    require(manager()->EnumAudioEndpoints(eRender,DEVICE_STATE_ACTIVE,&list));
    UINT size{};
    require(list->GetCount(&size));
    std::vector<Endpoint> all;
    for(UINT i=0;i<size;++i)
    {
        ComPtr<IMMDevice> d;
        ComPtr<IPropertyStore> props;
        if(FAILED(list->Item(i,&d)) || FAILED(d->OpenPropertyStore(STGM_READ,&props))) continue;
        PROPVARIANT v{};
        LPWSTR id=nullptr;
        if(SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName,&v)) && v.vt==VT_LPWSTR &&
           v.pwszVal && SUCCEEDED(d->GetId(&id))) all.push_back({v.pwszVal,id});
        CoTaskMemFree(id);
        PropVariantClear(&v);
    }
    return all;
}
struct Stream
{
    ComPtr<IAudioClient> audio;
    ComPtr<IAudioCaptureClient> capture;
    ComPtr<IAudioRenderClient> render;
    unsigned channels{}, capacity{};
    bool started{};
    void open(const Text& id, bool input)
    {
        ComPtr<IMMDevice> device;
        require(manager()->GetDevice(id.c_str(),&device));
        require(device->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,
                                 reinterpret_cast<void**>(audio.GetAddressOf())));
        if(input)
        {
            struct Mix { WAVEFORMATEX* f{}; ~Mix(){ CoTaskMemFree(f); } } mix;
            require(audio->GetMixFormat(&mix.f));
            auto f=mix.f;
            channels=f->nChannels;
            DWORD mask{};
            bool floating=f->wFormatTag==WAVE_FORMAT_IEEE_FLOAT;
            if(f->wFormatTag==WAVE_FORMAT_EXTENSIBLE && f->cbSize>=22)
            {
                const auto* ext=reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
                constexpr GUID ieee{3,0,16,{128,0,0,170,0,56,155,113}};
                floating=ext->SubFormat==ieee && ext->Samples.wValidBitsPerSample==32;
                mask=ext->dwChannelMask;
            }
            if(!floating || f->nSamplesPerSec!=48000 || f->wBitsPerSample!=32 ||
               f->nBlockAlign!=channels*4 || !supported(channels,mask))
                throw Error{L"게임용 장치를 Windows에서 48 kHz 스테레오, 5.1 또는 7.1로 설정하세요."};
            require(audio->Initialize(AUDCLNT_SHAREMODE_SHARED,AUDCLNT_STREAMFLAGS_LOOPBACK,
                                     500000,0,f,nullptr),L"입력 장치를 공유 모드로 열 수 없습니다.");
            require(audio->GetService(IID_PPV_ARGS(&capture)));
        }
        else
        {
            WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT,2,48000,384000,8,32,0};
            require(audio->Initialize(AUDCLNT_SHAREMODE_SHARED,AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,300000,0,&f,nullptr),
                L"헤드폰을 열 수 없습니다. Windows에서 공유 모드와 출력 형식을 확인하세요.");
            require(audio->GetService(IID_PPV_ARGS(&render)));
        }
        require(audio->GetBufferSize(&capacity));
    }
    void start() { require(audio->Start()); started=true; }
    void flush()
    {
        if(started) { require(audio->Stop()); started=false; }
        require(audio->Reset());
    }
    ~Stream(){ if(started) audio->Stop(); }

    bool read(Queue& q,bool spatial,Stream& sink)
    {
        UINT n{};
        require(capture->GetNextPacketSize(&n));
        if(!n) return false;
        BYTE* bytes{};
        DWORD flags{};
        require(capture->GetBuffer(&bytes,&n,&flags,nullptr,nullptr));
        const bool gap=(flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)!=0;
        if(gap) q.reset();
        const float* f=reinterpret_cast<float*>(bytes);
        const bool silent=(flags&AUDCLNT_BUFFERFLAGS_SILENT)!=0;
        bool ok=n<=capacity && (silent || f);
        for(UINT i=0;i<n && ok;++i)
            ok=q.add(unpack(silent ? nullptr : f+i*channels,channels),spatial);
        require(capture->ReleaseBuffer(n));
        if(gap && sink.started) sink.flush();
        if(!ok) throw Error{L"게임 소리가 밀려 재생을 멈췄습니다. 다른 장치를 선택하거나 다시 시작하세요."};
        return true;
    }
    float play(Queue& q,float volume)
    {
        UINT padding{};
        require(audio->GetCurrentPadding(&padding));
        if(padding>capacity) throw Error{L"출력 버퍼 오류입니다."};
        const auto n=std::min(capacity,960u);
        if(padding>=n) return 0;
        BYTE* data{};
        require(render->GetBuffer(n-padding,&data));
        float peak=0;
        auto* f=reinterpret_cast<float*>(data);
        for(UINT i=padding;i<n;++i)
        {
            auto frame=q.pop(volume);
            *f++=frame.l; *f++=frame.r;
            peak=std::max({peak,std::abs(frame.l),std::abs(frame.r)});
        }
        require(render->ReleaseBuffer(n-padding,0));
        if(!started) start();
        return peak;
    }
};

struct Session
{
    std::atomic<bool> stop{},done{},spatial{true};
    std::atomic<int> volume{35},level{};
    std::atomic<const wchar_t*> message{L"장치를 여는 중입니다."};
    Text failure;
    std::thread thread;
    ~Session(){ stop=true; if(thread.joinable()) thread.join(); }
    void run(Text input,Text output)
    {
        try
        {
            Apartment com;
            require(com.hr);
            if(output.empty() || input==output) throw Error{L"게임용 장치와 다른 헤드폰 출력을 선택하세요."};
            Stream source,sink;
            Avr avr;
            Queue q;
            Receiver receiver;
            LARGE_INTEGER floor{},frequency{};
            bool mat=input.empty();
            if(mat)
            {
                if(!avr.open()) throw Error{L"SPARC Virtual AVR에 연결할 수 없습니다. 수신 장치가 없다면 일반 게임 PCM을 선택하세요."};
                QueryPerformanceFrequency(&frequency);
                QueryPerformanceCounter(&floor);
            }
            else source.open(input,true);
            sink.open(output,false);
            if(!mat) source.start();
            const auto waiting=mat ? L"MAT 2.1 대기 중  ·  게임 출력을 SPARC Virtual AVR로 보내세요."
                                   : L"PCM 대기 중  ·  게임 출력을 선택한 입력 장치로 보내세요.";
            message=waiting;
            auto last=GetTickCount64();
            bool live=false;
            auto clear=[&]{
                receiver.reset(q);
                if(sink.started) sink.flush();
                live=false;
                level=0;
            };
            while(!stop)
            {
                const bool space=spatial.load();
                for(unsigned pass=0;pass<8 && !stop;++pass)
                {
                    if(mat)
                    {
                        auto code=avr.poll();
                        if(code==Result::playing && !avr.count) break;
                        if(code==Result::playing)
                            code=receiver.receive(avr.state,Bytes(avr.data).first(avr.count),
                                                  floor.QuadPart,frequency.QuadPart,q,space);
                        if(code==Result::invalid) throw Error{L"가상 AVR 연결 또는 입력 형식을 확인하고 다시 시작하세요."};
                        if(code==Result::blocked) throw Error{L"보호된 입력을 감지해 재생을 중지했습니다."};
                        if(code==Result::waiting)
                        {
                            if(!avr.count) { clear(); message=waiting; break; }
                            if(!q.ready() && live && sink.started) { sink.flush(); live=false; level=0; message=waiting; }
                            continue;
                        }
                        if(code!=Result::playing)
                        {
                            clear();
                            message=code==Result::other ? L"MAT 2.1 입력이 아닙니다. 공간 음향 형식을 확인하세요." :
                                L"신호 손실 또는 미지원 형식  ·  다음 정상 신호를 기다립니다.";
                            break;
                        }
                        message=L"MAT 2.1  ·  7.1.4 → 헤드폰  ·  실험 기능";
                    }
                    else
                    {
                        if(!source.read(q,space,sink)) break;
                        message=source.channels==8 ? L"PCM 7.1  →  헤드폰" :
                            source.channels==6 ? L"PCM 5.1  →  헤드폰" : L"PCM 스테레오  →  헤드폰";
                    }
                    last=GetTickCount64();
                    live=true;
                }
                if(live && GetTickCount64()-last>150) { clear(); message=waiting; }
                if(live && !stop)
                {
                    const float peak=sink.play(q,volume.load()*.01f);
                    level=std::max(int(peak*100),level.load()-1);
                }
                Sleep(1);
            }
        }
        catch(const Error& e) { failure=e.message; }
        catch(...) { failure=L"오디오 처리를 시작할 수 없습니다."; }
        done=true;
    }
};

constexpr int modeId=101, startId=102, scanId=103, spaceId=104;
struct Window
{
    HWND route{},amount{},root{},mode{},source{},output{},space{},volume{},meter{},statusText{},start{},scan{},hint{};
    HFONT title{},body{};
    unsigned dpi=96;
    std::vector<Endpoint> devices;
    Session session;
    bool testing{};
    int px(int value) const { return MulDiv(value,int(dpi),96); }
    HFONT font(int size,int weight)
    {
        return CreateFontW(-px(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Malgun Gothic");
    }
    HWND add(const wchar_t* type,const wchar_t* text,DWORD style,int x,int y,int w,int h,int id=0)
    {
        auto child=CreateWindowExW(0,type,text,WS_VISIBLE|WS_CHILD|style,px(x),px(y),px(w),px(h),
            root,reinterpret_cast<HMENU>(INT_PTR(id)),GetModuleHandleW(nullptr),nullptr);
        if(!child) throw Error{L"화면을 열 수 없습니다."};
        SendMessageW(child,WM_SETFONT,WPARAM(body),TRUE);
        return child;
    }
    HWND label(const wchar_t* value,int y,int x=28,int width=504,int height=24)
    {
        return add(L"STATIC",value,SS_NOPREFIX,x,y,width,height);
    }
    HWND combo(int y,int id=0)
    {
        return add(L"COMBOBOX",L"",WS_TABSTOP|WS_VSCROLL|CBS_DROPDOWNLIST,28,y,504,256,id);
    }
    int choice(HWND box) const { return int(SendMessageW(box,CB_GETCURSEL,0,0)); }
    void selection()
    {
        bool mat=choice(mode)==1;
        ShowWindow(source,mat ? SW_HIDE : SW_SHOW);
        ShowWindow(route,mat ? SW_SHOW : SW_HIDE);
        EnableWindow(source,!mat && !session.thread.joinable());
        if(!session.thread.joinable() && !devices.empty())
            SetWindowTextW(statusText,mat ? L"헤드폰을 선택하세요. 게임에서는 SPARC Virtual AVR을 사용하세요." :
                L"두 장치를 선택한 뒤 낮은 음량에서 시작하세요.");
        SetWindowTextW(hint,mat ? L"호환 수신 장치와 공간 음향 설정이 필요합니다.\n드라이버는 포함되어 있지 않습니다." :
            L"게임 출력을 가상 케이블 등 별도 장치로 지정하세요.\n같은 장치로 재생하는 다른 앱 소리도 함께 들립니다.");
    }
    void refresh()
    {
        SendMessageW(source,CB_RESETCONTENT,0,0);
        SendMessageW(output,CB_RESETCONTENT,0,0);
        devices.clear();
        if(!testing) devices=endpoints();
        else devices={{L"PCM",L"a"},{L"Stereo",L"b"}};
        for(auto& d:devices)
            for(HWND h:{source,output})
                if(SendMessageW(h,CB_ADDSTRING,0,LPARAM(d.name.c_str()))<0)
                    throw Error{L"장치 목록을 표시할 수 없습니다."};
        SetWindowTextW(statusText,devices.empty() ? L"연결된 재생 장치가 없습니다. 헤드폰을 연결하고 새로 고치세요." :
            L"입력과 헤드폰을 선택한 뒤 낮은 음량에서 시작하세요.");
        selection();
    }
    void enable(bool idle)
    {
        for(HWND h:{mode,source,output,scan}) EnableWindow(h,idle);
        EnableWindow(start,TRUE);
        SetWindowTextW(start,idle ? L"재생 시작" : L"중지");
        selection();
    }
    void toggle()
    {
        if(session.thread.joinable())
        {
            session.stop=true;
            EnableWindow(start,FALSE);
            SetWindowTextW(statusText,L"재생을 중지하고 있습니다.");
            return;
        }
        int a=choice(source), b=choice(output);
        const bool mat=choice(mode)==1;
        if(mat && b<0) throw Error{L"헤드폰이 연결된 출력 장치를 선택하세요."};
        if(b<0 || (!mat && a<0)) throw Error{L"입력과 출력 장치를 선택하세요."};
        if(!mat && a==b) throw Error{L"소리 반복 방지  ·  게임 입력과 헤드폰은 다른 장치여야 합니다."};
        const auto& dest=devices.at(b);
        if(mat && (dest.name.find(L"SPARC")!=Text::npos || dest.name.find(L"Virtual AVR")!=Text::npos))
            throw Error{L"가상 AVR 대신 실제 헤드폰을 선택하세요."};
        if(testing) return;
        session.stop=false;
        session.done=false;
        session.failure.clear();
        session.level=0;
        session.message=L"장치를 여는 중입니다.";
        session.thread=std::thread(&Session::run,&session,mat ? Text{} : devices.at(a).id,dest.id);
        enable(false);
    }
    void tick()
    {
        if(!session.thread.joinable()) return;
        if(session.done)
        {
            session.thread.join();
            SendMessageW(meter,PBM_SETPOS,0,0);
            SetWindowTextW(statusText,session.failure.empty() ? L"중지됨  ·  장치를 바꾸거나 다시 시작할 수 있습니다." :
                session.failure.c_str());
            enable(true);
        }
        else if(!session.stop)
        {
            SetWindowTextW(statusText,session.message.load());
            SendMessageW(meter,PBM_SETPOS,session.level.load(),0);
        }
    }
    void init()
    {
        body=font(15,FW_NORMAL);
        title=font(25,FW_BOLD);
        SendMessageW(label(L"SPARC DSP    게임 오디오",18,28,510,42),WM_SETFONT,WPARAM(title),TRUE);
        label(L"입력 방식",74);
        mode=combo(100,modeId);
        SendMessageW(mode,CB_ADDSTRING,0,LPARAM(L"일반 게임  ·  Windows PCM"));
        SendMessageW(mode,CB_ADDSTRING,0,LPARAM(L"공간 음향  ·  MAT 2.1  (실험용)"));
        SendMessageW(mode,CB_SETCURSEL,0,0);
        hint=label(L"",138,28,504,50);
        label(L"게임에서 선택한 재생 장치",193);
        source=combo(220);
        route=label(L"SPARC Virtual AVR  ·  자동 연결",220);
        SendMessageW(source,CB_SETCUEBANNER,0,LPARAM(L"게임 소리를 받을 장치 선택  ·  48 kHz"));
        label(L"내가 들을 헤드폰",267);
        output=combo(294);
        SendMessageW(output,CB_SETCUEBANNER,0,LPARAM(L"헤드폰이 연결된 출력 선택"));
        space=add(L"BUTTON",L"헤드폰 공간 효과",WS_TABSTOP|BS_AUTOCHECKBOX,28,342,224,29,spaceId);
        SendMessageW(space,BM_SETCHECK,BST_CHECKED,0);
        amount=label(L"음량  35%",346,235,108);
        volume=add(TRACKBAR_CLASSW,L"",WS_TABSTOP|TBS_NOTICKS|TBS_TOOLTIPS,342,342,190,31);
        SendMessageW(volume,TBM_SETRANGE,TRUE,MAKELONG(0,100));
        SendMessageW(volume,TBM_SETPOS,TRUE,35);
        statusText=label(L"",396,28,504,56);
        meter=add(PROGRESS_CLASSW,L"",PBS_SMOOTH,28,460,504,10);
        scan=add(L"BUTTON",L"장치 새로 고침",WS_TABSTOP,28,496,176,44,scanId);
        start=add(L"BUTTON",L"재생 시작",WS_TABSTOP|BS_DEFPUSHBUTTON,224,496,308,44,startId);
        SetTimer(root,1,100,nullptr);
        refresh();
    }
    ~Window(){ DeleteObject(body); DeleteObject(title); }
};
LRESULT CALLBACK events(HWND hwnd,UINT msg,WPARAM w,LPARAM l)
{
    auto* ui=reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if(msg==WM_NCCREATE)
    {
        ui=static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        ui->root=hwnd;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,LONG_PTR(ui));
    }
    if(!ui) return DefWindowProcW(hwnd,msg,w,l);
    try
    {
        switch(msg)
        {
        case WM_COMMAND:
            if(LOWORD(w)==modeId && HIWORD(w)==CBN_SELCHANGE) ui->selection();
            if(LOWORD(w)==scanId) ui->refresh();
            if(LOWORD(w)==startId) ui->toggle();
            if(LOWORD(w)==spaceId)
                ui->session.spatial=SendMessageW(ui->space,BM_GETCHECK,0,0)==BST_CHECKED;
            return 0;
        case WM_HSCROLL:
            ui->session.volume=int(SendMessageW(ui->volume,TBM_GETPOS,0,0));
            SetWindowTextW(ui->amount,(L"음량  "+std::to_wstring(ui->session.volume.load())+L"%").c_str());
            return 0;
        case WM_TIMER: ui->tick(); return 0;
        case WM_DESTROY: ui->session.stop=true; PostQuitMessage(0); return 0;
        }
    }
    catch(const Error& e){ SetWindowTextW(ui->statusText,e.message.c_str());return 0; }
    catch(...){ SetWindowTextW(ui->statusText,L"다시 시작하세요.");return 0; }
    return DefWindowProcW(hwnd,msg,w,l);
}
}
int WINAPI wWinMain(HINSTANCE app,HINSTANCE,PWSTR args,int show)
{
    bool testing=wcsncmp(args,L"--self-test",11)==0 && args[11+wcsspn(args+11,L" \t")]==0;
    try
    {
        SetProcessDPIAware();
        INITCOMMONCONTROLSEX common{sizeof common,ICC_BAR_CLASSES|ICC_PROGRESS_CLASS};
        InitCommonControlsEx(&common);
        Apartment com;
        require(com.hr);
        Window ui;
        ui.testing=testing;
        ui.dpi=GetDpiForSystem();
        WNDCLASSW wc{};
        wc.hInstance=app;
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        wc.lpfnWndProc=events;
        wc.hbrBackground=GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszClassName=L"SparcGameReceiver";
        if(!RegisterClassW(&wc)) return 1;
        DWORD style=WS_OVERLAPPED|WS_SYSMENU|WS_CAPTION|WS_MINIMIZEBOX;
        RECT bounds{0,0,ui.px(560),ui.px(568)};
        AdjustWindowRect(&bounds,style,FALSE);
        if(!CreateWindowW(wc.lpszClassName,L"SPARC DSP  ·  게임 오디오 미리보기",style,
            CW_USEDEFAULT,CW_USEDEFAULT,bounds.right-bounds.left,bounds.bottom-bounds.top,
            nullptr,nullptr,app,&ui)) return 2;
        ui.init();
        if(testing)
        {
            SendMessageW(ui.mode,CB_SETCURSEL,1,0);
            ui.selection();
            if(IsWindowEnabled(ui.source)) return 3;
            SendMessageW(ui.mode,CB_SETCURSEL,0,0);
            ui.selection();
            for(auto box:{ui.source,ui.output}) SendMessageW(box,CB_SETCURSEL,0,0);
            bool refused=false;
            try { ui.toggle(); } catch(const Error&) { refused=true; }
            if(!refused || !IsWindowEnabled(ui.source)) return 4;
            SendMessageW(ui.output,CB_SETCURSEL,1,0);
            ui.toggle();
            DestroyWindow(ui.root);
            return 0;
        }
        ShowWindow(ui.root,show);
        MSG msg{};
        while(GetMessageW(&msg,nullptr,0,0)>0)
            if(!IsDialogMessageW(ui.root,&msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        return 0;
    }
    catch(const Error& e){ if(!testing) MessageBoxW(nullptr,e.message.c_str(),L"SPARC DSP",MB_ICONERROR); }
    catch(...){}
    return 5;
}
