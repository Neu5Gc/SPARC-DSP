#include "../StudioModal.h"
#include "Persistence/UxLabProfile.h"
#include "BootModePanel.h"
#include "BootModeWmiParameters.h"
#include "UiTheme.h"
#include "ReleaseCheck.h"
#include <thread>
#include <stdexcept>
#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <shellapi.h>
 #include <shlobj.h>
 #include <wbemidl.h>
 #include <wrl/client.h>
 #pragma comment(lib,"wbemuuid.lib")
#endif

namespace xtc
{
namespace
{
juce::var result(const juce::String& error={})
{auto* o=new juce::DynamicObject();o->setProperty("error",error);return juce::var(o);}
void put(juce::var& v,const char* k,const juce::var& x){v.getDynamicObject()->setProperty(k,x);}
#if JUCE_WINDOWS
using Microsoft::WRL::ComPtr;
struct Bstr {BSTR value;explicit Bstr(const wchar_t* s):value(SysAllocString(s)){}~Bstr(){SysFreeString(value);}operator BSTR()const{return value;}};
struct Value {VARIANT v;Value(){VariantInit(&v);}~Value(){VariantClear(&v);}};
struct Handle {HANDLE h=nullptr;~Handle(){if(h&&h!=INVALID_HANDLE_VALUE)CloseHandle(h);}Handle()=default;Handle(const Handle&)=delete;};
struct PendingIo
{
    HANDLE pipe;OVERLAPPED* operation;bool active=true;
    ~PendingIo(){if(active){CancelIoEx(pipe,operation);DWORD n=0;GetOverlappedResult(pipe,operation,&n,TRUE);}}
};
void require(bool ok,const juce::String& why){if(!ok)throw std::runtime_error(why.toStdString());}
void hr(HRESULT value,const juce::String& stage="operation"){require(SUCCEEDED(value),"Windows BCD "+stage+" failed: 0x"+juce::String::toHexString((juce::int64)(unsigned long)value));}
struct Apartment
{
    bool owned=false;
    Apartment(){const auto status=CoInitializeEx(nullptr,COINIT_MULTITHREADED);if(status==RPC_E_CHANGED_MODE)return;hr(status);owned=true;}
    ~Apartment(){if(owned)CoUninitialize();}
};
void get(IWbemClassObject* o,const wchar_t* key,Value& out){hr(o->Get(key,0,&out.v,nullptr,nullptr));}
void enablePrivilege(const wchar_t* name)
{
    Handle token;require(OpenProcessToken(GetCurrentProcess(),TOKEN_ADJUST_PRIVILEGES|TOKEN_QUERY,&token.h)!=0,"Cannot query administrator privileges.");
    TOKEN_PRIVILEGES p{};p.PrivilegeCount=1;require(LookupPrivilegeValueW(nullptr,name,&p.Privileges[0].Luid)!=0,"Missing BCD privilege.");p.Privileges[0].Attributes=SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);require(AdjustTokenPrivileges(token.h,FALSE,&p,sizeof(p),nullptr,nullptr)!=0&&GetLastError()==ERROR_SUCCESS,"BCD access requires administrator approval.");
}
class Bcd
{
public:
    Bcd()
    {
        const auto security=CoInitializeSecurity(nullptr,-1,nullptr,nullptr,RPC_C_AUTHN_LEVEL_DEFAULT,RPC_C_IMP_LEVEL_IMPERSONATE,nullptr,EOAC_NONE,nullptr);
        if(security!=RPC_E_TOO_LATE)hr(security);
        enablePrivilege(L"SeBackupPrivilege");enablePrivilege(L"SeRestorePrivilege");
        ComPtr<IWbemLocator> locator;hr(CoCreateInstance(CLSID_WbemLocator,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&locator)));
        hr(locator->ConnectServer(Bstr(L"ROOT\\WMI"),nullptr,nullptr,nullptr,0,nullptr,nullptr,&services));
        hr(CoSetProxyBlanket(services.Get(),RPC_C_AUTHN_WINNT,RPC_C_AUTHZ_NONE,nullptr,RPC_C_AUTHN_LEVEL_CALL,RPC_C_IMP_LEVEL_IMPERSONATE,nullptr,EOAC_NONE));
        auto opened=invoke(L"BcdStore.FilePath=\"\"",L"BcdStore",L"OpenObject",[](auto* input){Value v;v.v.vt=VT_BSTR;v.v.bstrVal=SysAllocString(L"{fa926493-6f1c-4193-a414-58f0b2456d1e}");hr(input->Put(L"Id",0,&v.v,0));});
        Value embedded;get(opened.Get(),L"Object",embedded);require(embedded.v.vt==VT_UNKNOWN&&embedded.v.punkVal,"Missing current BCD object.");
        ComPtr<IWbemClassObject> current;hr(embedded.v.punkVal->QueryInterface(IID_PPV_ARGS(&current)));Value id;get(current.Get(),L"Id",id);require(id.v.vt==VT_BSTR,"Invalid BCD object identity.");
        path=L"BcdObject.Id=\""+std::wstring(id.v.bstrVal)+L"\",StoreFilePath=\"\"";
    }
    ~Bcd()=default;
    juce::var read()
    {
        auto values=invoke(path.c_str(),L"BcdObject",L"EnumerateElements",{});Value list;get(values.Get(),L"Elements",list);
        if(!(list.v.vt&VT_ARRAY)||!list.v.parray)return {};
        require((list.v.vt&VT_TYPEMASK)==VT_UNKNOWN,"Unexpected BCD element array type.");
        long first=0,last=-1;hr(SafeArrayGetLBound(list.v.parray,1,&first));hr(SafeArrayGetUBound(list.v.parray,1,&last));
        for(long i=first;i<=last;++i)
        {
            ComPtr<IUnknown> unknown;hr(SafeArrayGetElement(list.v.parray,&i,unknown.GetAddressOf()));ComPtr<IWbemClassObject> element;hr(unknown.As(&element));Value type;get(element.Get(),L"Type",type);
            if((type.v.vt==VT_I4||type.v.vt==VT_UI4)&&(unsigned long)type.v.ulVal==0x16000049u)
            {Value flag;get(element.Get(),L"Boolean",flag);require(flag.v.vt==VT_BOOL,"Invalid BCD Boolean.");return flag.v.boolVal!=VARIANT_FALSE;}
        }
        return {}; // Missing direct setting may inherit: never guess normal.
    }
    void set(bool test)
    {
        invoke(path.c_str(),L"BcdObject",L"SetBooleanElement",[test](auto* input){hr(boot_policy_detail::fillBooleanParameters(input,test),"SetBooleanElement input");});
    }
private:
    ComPtr<IWbemClassObject> invoke(const wchar_t* object,const wchar_t* cls,const wchar_t* method,std::function<void(IWbemClassObject*)> fill)
    {
        ComPtr<IWbemClassObject> input;
        if(fill){ComPtr<IWbemClassObject> c,definition;hr(services->GetObject(Bstr(cls),0,nullptr,&c,nullptr));hr(c->GetMethod(method,0,&definition,nullptr));hr(definition->SpawnInstance(0,&input));fill(input.Get());}
        ComPtr<IWbemClassObject> output;hr(services->ExecMethod(Bstr(object),Bstr(method),0,nullptr,input.Get(),&output,nullptr),juce::String(method));Value success;get(output.Get(),L"ReturnValue",success);
        require(success.v.vt==VT_BOOL&&success.v.boolVal!=VARIANT_FALSE,"Windows rejected the BCD operation. Secure Boot or access policy may prevent this change.");return output;
    }
    Apartment apartment;ComPtr<IWbemServices> services;std::wstring path;
};
bool validNonce(const juce::String& n){return n.length()==32&&n.containsOnly("0123456789abcdef");}
std::wstring pipeName(const juce::String& nonce){return ("\\\\.\\pipe\\SPARC-DSP-Boot-"+nonce).toWideCharPointer();}
juce::var elevated(const juce::String& operation)
{
    if(operation!="read"&&operation!="normal"&&operation!="test")return result("Unknown startup operation.");
    const auto nonce=juce::Uuid().toString().removeCharacters("-").toLowerCase();const auto name=pipeName(nonce);
    Handle pipe;pipe.h=CreateNamedPipeW(name.c_str(),PIPE_ACCESS_INBOUND|FILE_FLAG_OVERLAPPED|FILE_FLAG_FIRST_PIPE_INSTANCE,PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,65536,65536,0,nullptr);
    if(pipe.h==INVALID_HANDLE_VALUE)return result("Cannot create private startup-status channel.");
    Handle event;event.h=CreateEventW(nullptr,TRUE,FALSE,nullptr);OVERLAPPED ov{};ov.hEvent=event.h;
    require(event.h!=nullptr,"Cannot prepare startup wait event.");PendingIo connection{pipe.h,&ov};
    if(!ConnectNamedPipe(pipe.h,&ov))
    {const auto error=GetLastError();if(error==ERROR_PIPE_CONNECTED)SetEvent(event.h);else if(error!=ERROR_IO_PENDING)return result("Cannot prepare startup-status channel.");}
    const auto exe=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();const auto args="--boot-policy "+operation+" "+nonce+" "+juce::String((juce::int64)GetCurrentProcessId());
    SHELLEXECUTEINFOW s{};s.cbSize=sizeof(s);s.fMask=SEE_MASK_NOCLOSEPROCESS|SEE_MASK_NOASYNC;s.lpVerb=L"runas";s.lpFile=exe.toWideCharPointer();s.lpParameters=args.toWideCharPointer();s.nShow=SW_HIDE;
    if(!ShellExecuteExW(&s))return result(GetLastError()==ERROR_CANCELLED?"Administrator approval cancelled; no change requested.":"Administrator helper could not start.");
    Handle child;child.h=s.hProcess;
    if(WaitForSingleObject(event.h,120000)!=WAIT_OBJECT_0){CancelIoEx(pipe.h,&ov);return result("Startup helper timed out. Saved mode is unconfirmed; read it again.");}
    DWORD transferred=0;require(GetOverlappedResult(pipe.h,&ov,&transferred,FALSE)!=0,"Startup channel failed.");connection.active=false;ULONG pid=0;require(GetNamedPipeClientProcessId(pipe.h,&pid)&&pid==GetProcessId(child.h),"Startup helper identity mismatch.");
    ResetEvent(event.h);char bytes[65536]{};OVERLAPPED read{};read.hEvent=event.h;
    PendingIo response{pipe.h,&read};
    const auto ready=ReadFile(pipe.h,bytes,sizeof(bytes)-1,&transferred,&read);
    if(!ready){require(GetLastError()==ERROR_IO_PENDING,"Startup response failed.");if(WaitForSingleObject(event.h,120000)!=WAIT_OBJECT_0){CancelIoEx(pipe.h,&read);return result("Startup result timed out; saved mode is unconfirmed.");}require(GetOverlappedResult(pipe.h,&read,&transferred,FALSE)!=0,"Startup result unavailable.");}
    response.active=false;auto out=juce::JSON::parse(juce::String::fromUTF8(bytes,(int)transferred));require(out.isObject()&&out["nonce"].toString()==nonce&&out["operation"].toString()==operation,"Invalid startup result.");return out;
}
#endif
}
juce::var readRunningBootPolicy()
{
    auto out=result();
#if JUCE_WINDOWS
    struct Info{ULONG length,options;};Info info{sizeof(Info),0};ULONG returned=0;using Query=LONG(NTAPI*)(int,void*,ULONG,ULONG*);
    const auto query=reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtQuerySystemInformation"));
    if(query&&query(103,&info,sizeof(info),&returned)==0&&returned>=sizeof(info))put(out,"running_test",(info.options&2)!=0);
    else put(out,"error","Current kernel signing mode is unavailable.");
#else
    put(out,"error","Windows only.");
#endif
    return out;
}
int bootPolicyHelperMain(const juce::String& command)
{
#if JUCE_WINDOWS
    auto tokens=juce::StringArray::fromTokens(command,false);if(tokens.size()!=4||tokens[0]!="--boot-policy"||!validNonce(tokens[2])||(tokens[1]!="read"&&tokens[1]!="normal"&&tokens[1]!="test"))return 2;
    const auto parentText=tokens[3];if(parentText.isEmpty()||!parentText.containsOnly("0123456789"))return 2;
    Handle pipe;pipe.h=CreateFileW(pipeName(tokens[2]).c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr);if(pipe.h==INVALID_HANDLE_VALUE)return 3;
    ULONG server=0;if(!GetNamedPipeServerProcessId(pipe.h,&server)||server!=(ULONG)parentText.getLargeIntValue())return 3;
    Handle parent;
    parent.h = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, server);
    wchar_t image[32768]{};
    DWORD length = (DWORD) std::size (image);
    if (!parent.h || !QueryFullProcessImageNameW (parent.h, 0, image, &length)
        || juce::File (image) != juce::File::getSpecialLocation (juce::File::currentExecutableFile)
        || WaitForSingleObject (parent.h, 0) != WAIT_TIMEOUT || !IsUserAnAdmin()) return 3;
    auto out=readRunningBootPolicy();put(out,"operation",tokens[1]);put(out,"nonce",tokens[2]);
    try{Bcd bcd;if(tokens[1]!="read")bcd.set(tokens[1]=="test");const auto saved=bcd.read();put(out,"saved_test",saved);if(tokens[1]!="read"&&(!saved.isBool()||(bool)saved!=(tokens[1]=="test")))put(out,"error","The write completed but its saved value could not be verified. Read saved mode again.");}
    catch(const std::exception& e){put(out,"error",juce::String(e.what()));}
    const auto data=juce::JSON::toString(out,true);DWORD written=0;return WriteFile(pipe.h,data.toRawUTF8(),(DWORD)data.getNumBytesAsUTF8(),&written,nullptr)&&written==(DWORD)data.getNumBytesAsUTF8()?0:4;
#else
    juce::ignoreUnused(command);return 2;
#endif
}
BootModePanel::BootModePanel(Runner run):runner(std::move(run))
{
    title.setText(juce::String::fromUTF8("가상 리시버 (Virtual AVR) · Windows 시작"),juce::dontSendNotification);title.setFont(juce::FontOptions(18,juce::Font::bold));
    const auto folder = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                            .getSiblingFile ("Virtual AVR Test");
    driver.setEnabled (folder.getChildFile ("TESTING.ko.md").existsAsFile() && !ux_lab::isReviewMode());
    driver.onClick = [folder] { folder.getChildFile ("TESTING.ko.md").revealToUser(); };
    driver.setTooltip (juce::String::fromUTF8 ("설치기의 가상 AVR 시험 파일 옵션이 필요합니다. 파일을 여는 것만으로 장치가 설치되지 않습니다."));
    version.setText ("SPARC DSP " + juce::String (SPARC_DSP_VERSION_STRING) + "  ·  AGPLv3", juce::dontSendNotification);
    updates.onClick = [this] { checkUpdates(); };
    updates.setEnabled (!ux_lab::isReviewMode());
    release.setEnabled (false);
    release.onClick = [this] {
        if (releaseTag.isNotEmpty() && !ux_lab::isReviewMode())
            juce::URL ("https://github.com/Neu5Gc/SPARC-DSP/releases/tag/" + releaseTag).launchInDefaultBrowser();
    };
    auto current=ux_lab::isReviewMode()?result(ux_lab::disconnectedReason()):readRunningBootPolicy();running.setText(current["running_test"].isBool()?juce::String(juce::String::fromUTF8("현재 실행: "))+((bool)current["running_test"]?juce::String::fromUTF8("테스트 서명 사용"):juce::String::fromUTF8("일반 서명")):juce::String::fromUTF8("현재 실행: 알 수 없음"),juce::dontSendNotification);
    saved.setText(juce::String::fromUTF8("다음 시작: 읽지 않음 (관리자 권한 필요)"),juce::dontSendNotification);
    notice.setText(juce::String::fromUTF8("일반 재생은 변경할 필요가 없습니다. 시험 서명은 전용 시험 PC에서만 사용하세요. 시스템 전체의 드라이버 신뢰 범위가 넓어지며 일부 게임이 실행되지 않을 수 있습니다. 재부팅 후 적용됩니다."),juce::dontSendNotification);
    notice.setFont(juce::FontOptions(15));notice.setJustificationType(juce::Justification::topLeft);
    selection.addItem(juce::String::fromUTF8("일반 서명"),1);selection.addItem(juce::String::fromUTF8("개발 AVR용 테스트 서명"),2);selection.setTextWhenNothingSelected(juce::String::fromUTF8("다음 시작 모드 선택"));selection.setScrollWheelEnabled(false);
    selection.onChange=[this]{apply.setEnabled(!pending&&selection.getSelectedId()>0);};apply.setEnabled(false);
    refresh.onClick=[this]{begin("read");};apply.onClick=[this]{if(selection.getSelectedId()==0)return;const juce::String op=selection.getSelectedId()==2?"test":"normal";
        juce::Component::SafePointer<BootModePanel> safe(this);ui::StudioModal::confirm(*this,juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::WarningIcon).withTitle(juce::String::fromUTF8("Windows 시작 정책을 저장할까요?")).withMessage(juce::String(op=="test"?juce::String::fromUTF8("테스트 서명 켜기"):juce::String::fromUTF8("테스트 서명 끄기"))+juce::String::fromUTF8(" · 현재 Windows 부팅 항목에 저장하며 변경할 때까지 유지됩니다. 시험 서명을 켜면 가상 AVR 외의 시험 서명 드라이버도 허용됩니다. 전용 시험 PC에서만 사용하세요. 적용에는 다시 시작이 필요합니다. 해당되는 경우 BitLocker 복구 키를 준비하세요. Secure Boot가 변경을 거부할 수 있습니다. 다시 시작이나 다른 보안 변경은 수행하지 않습니다.")).withButton(juce::String::fromUTF8("관리자 승인으로 계속")).withButton(juce::String::fromUTF8("취소")),[safe,operation=juce::String(op)](int choice){if(choice==1&&safe)safe->begin(operation);});};
    juce::Component* components[]{&title,&running,&saved,&notice,&feedback,&selection,&refresh,&apply,&driver,&version,&updates,&release};for(auto* c:components)addAndMakeVisible(c);
    setComponentID("preferences.boot-policy");refresh.setComponentID("boot.read");apply.setComponentID("boot.save");selection.setComponentID("boot.selection");saved.setComponentID("boot.saved");feedback.setComponentID("boot.result");
    for(auto* b : {&driver,&updates,&release}) ui::styleSecondaryButton(*b);
    ui::styleSecondaryButton(refresh);ui::styleSecondaryButton(apply);ui::applyThemeRecursively(*this);
}
BootModePanel::~BootModePanel(){stopTimer();}
void BootModePanel::begin(const juce::String& operation)
{
    if(ux_lab::isReviewMode()){feedback.setText(ux_lab::disconnectedReason(),juce::dontSendNotification);return;}
    if(pending)return;pending=std::make_shared<State>();refresh.setEnabled(false);apply.setEnabled(false);selection.setEnabled(false);feedback.setText(juce::String::fromUTF8("관리자 승인 / Windows 처리 결과 대기 중..."),juce::dontSendNotification);
    auto state=pending;auto run=runner;std::thread([state,run,operation]{auto out=result();try{
        if(run)out=run(operation);
#if JUCE_WINDOWS
        else out=elevated(operation);
#else
        else out=result("Windows only.");
#endif
    }catch(const std::exception& e){out=result(e.what());}std::lock_guard lock(state->lock);state->result=out;state->complete=true;}).detach();startTimerHz(5);
}
void BootModePanel::timerCallback()
{
    if (updateRequest)
    {
        juce::var report;
        {
            std::lock_guard lock (updateRequest->lock);
            if (updateRequest->complete) report = updateRequest->result;
        }
        if (report.isObject())
        {
            updateRequest.reset();
            version.setText (report["status"].toString(), juce::dontSendNotification);
            version.setTooltip (version.getText());
            releaseTag = report["tag"].toString();
            release.setEnabled (releaseTag.isNotEmpty());
            updates.setEnabled (true);
        }
    }
    if (!pending) { if (!updateRequest) stopTimer(); return; }
    juce::var out;{std::lock_guard lock(pending->lock);if(!pending->complete)return;out=pending->result;}
    pending.reset();if(!updateRequest)stopTimer();refresh.setEnabled(true);apply.setEnabled(selection.getSelectedId()>0);selection.setEnabled(true);
    if(out["running_test"].isBool())running.setText(juce::String(juce::String::fromUTF8("현재 실행: "))+((bool)out["running_test"]?juce::String::fromUTF8("테스트 서명 사용"):juce::String::fromUTF8("일반 서명")),juce::dontSendNotification);
    saved.setText(out["saved_test"].isBool()?juce::String(juce::String::fromUTF8("다음 시작: "))+((bool)out["saved_test"]?juce::String::fromUTF8("테스트 서명 사용"):juce::String::fromUTF8("일반 서명")):juce::String::fromUTF8("다음 시작: 알 수 없음 / 미검증"),juce::dontSendNotification);
    const auto error=out["error"].toString();feedback.setText(error.isNotEmpty()?error:juce::String::fromUTF8("저장된 모드 확인 완료. Windows를 다시 시작할 때까지 현재 세션은 유지됩니다."),juce::dontSendNotification);
}
void BootModePanel::checkUpdates()
{
    if (updateRequest || ux_lab::isReviewMode()) return;
    updates.setEnabled (false);
    release.setEnabled (false);
    version.setText (juce::String::fromUTF8 ("GitHub에서 Windows 출시판 확인 중…"), juce::dontSendNotification);
    updateRequest = std::make_shared<State>();
    std::thread ([state = updateRequest] {
        auto report = releases::query();
        std::lock_guard lock (state->lock);
        state->result = report;
        state->complete = true;
    }).detach();
    startTimerHz (5);
}
void BootModePanel::paint(juce::Graphics& g){ui::paintCard(g,getLocalBounds());}
void BootModePanel::resized()
{
    auto a=getLocalBounds().reduced(18);
    auto links = a.removeFromBottom (32);
    version.setBounds (a.removeFromBottom (26));
    updates.setBounds (links.removeFromLeft (links.getWidth() / 2));
    links.removeFromLeft (8);
    release.setBounds (links);
    a.removeFromBottom (12);
    title.setBounds(a.removeFromTop(28));a.removeFromTop(6);running.setBounds(a.removeFromTop(24));saved.setBounds(a.removeFromTop(24));a.removeFromTop(8);
    auto row=a.removeFromTop(32);
    if(getWidth()<760){selection.setBounds(row);a.removeFromTop(8);refresh.setBounds(a.removeFromTop(32));}
    else{refresh.setBounds(row.removeFromRight(280));row.removeFromRight(10);selection.setBounds(row);}
    a.removeFromTop(8);auto actions = a.removeFromTop(32);
    if(getWidth() < 760) {apply.setBounds(actions);a.removeFromTop(8);driver.setBounds(a.removeFromTop(32));}
    else {apply.setBounds(actions.removeFromLeft(280));actions.removeFromLeft(8);driver.setBounds(actions);}a.removeFromTop(8);notice.setBounds(a.removeFromTop(getWidth()<760?100:58));feedback.setBounds(a);
}
}
