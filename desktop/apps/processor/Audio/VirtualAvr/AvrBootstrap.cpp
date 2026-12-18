#include "AvrBootstrap.h"
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include "AcxDiscovery.h"
#include "TransportState.h"

namespace xtc::avr
{
namespace
{
constexpr wchar_t serviceName[]=L"SPARCAVRAccess";
constexpr wchar_t pipeName[]=L"\\\\.\\pipe\\SPARC-AVR-ACCESS-v1";
constexpr DWORD clientRights=FILE_READ_DATA|FILE_WRITE_DATA|SYNCHRONIZE;
constexpr ULONGLONG magic=0x3156535341435053ull;
struct Request {ULONGLONG signature=magic;};
struct Acknowledgement {ULONGLONG signature=magic,handle=0;};
struct Reply {ULONGLONG signature=magic,handle=0;DWORD error=0,reserved=0;};
struct Handle
{
    HANDLE h=INVALID_HANDLE_VALUE;explicit Handle(HANDLE value=INVALID_HANDLE_VALUE):h(value){}
    ~Handle(){if(h&&h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
    HANDLE take(){const auto result=h;h=INVALID_HANDLE_VALUE;return result;}
};
struct ScHandle {SC_HANDLE h=nullptr;explicit ScHandle(SC_HANDLE v=nullptr):h(v){}~ScHandle(){if(h)CloseServiceHandle(h);} };
bool io(HANDLE pipe,bool writing,void* buffer,DWORD bytes,HANDLE stop,DWORD timeout)
{
    Handle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));if(!event.h)return false;
    OVERLAPPED ov{};ov.hEvent=event.h;DWORD transferred=0;
    const BOOL immediate=writing?WriteFile(pipe,buffer,bytes,&transferred,&ov):ReadFile(pipe,buffer,bytes,&transferred,&ov);
    if(!immediate&&GetLastError()!=ERROR_IO_PENDING)return false;
    if(!immediate)
    {
        const HANDLE waits[]{event.h,stop};
        if(WaitForMultipleObjects(stop?2:1,waits,FALSE,timeout)!=WAIT_OBJECT_0)
        {CancelIoEx(pipe,&ov);GetOverlappedResult(pipe,&ov,&transferred,TRUE);return false;}
        if(!GetOverlappedResult(pipe,&ov,&transferred,FALSE))return false;
    }
    return transferred==bytes;
}
DWORD servicePid()
{
    ScHandle manager(OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT));if(!manager.h)return 0;
    ScHandle service(OpenServiceW(manager.h,serviceName,SERVICE_QUERY_STATUS));if(!service.h)return 0;
    SERVICE_STATUS_PROCESS status{};DWORD bytes=0;
    if(!QueryServiceStatusEx(service.h,SC_STATUS_PROCESS_INFO,reinterpret_cast<BYTE*>(&status),sizeof status,&bytes)||status.dwCurrentState!=SERVICE_RUNNING)return 0;
    return status.dwProcessId;
}
void* openAccessServiceInput(const std::atomic<bool>& stop,DWORD& error)
{
    error=ERROR_SUCCESS;DWORD pid=servicePid();
    if (!pid) { error=ERROR_SERVICE_NOT_ACTIVE;return nullptr; }
    Handle pipe;
    for(unsigned i=0;i<20&&!stop.load();++i)
    {
        pipe.h=CreateFileW(pipeName,clientRights,0,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr);
        if(pipe.h!=INVALID_HANDLE_VALUE)break;error=GetLastError();
        if(error!=ERROR_PIPE_BUSY&&error!=ERROR_FILE_NOT_FOUND)return nullptr;Sleep(25);
    }
    if(pipe.h==INVALID_HANDLE_VALUE)return nullptr;
    ULONG server=0;if(!GetNamedPipeServerProcessId(pipe.h,&server)||server!=pid||servicePid()!=pid){error=ERROR_ACCESS_DENIED;return nullptr;}
    Request request;Reply reply;
    if(stop.load()||!io(pipe.h,true,&request,sizeof request,nullptr,1500)||!io(pipe.h,false,&reply,sizeof reply,nullptr,1500))
    {error=ERROR_READ_FAULT;return nullptr;}
    if(reply.signature!=magic||reply.reserved){error=ERROR_INVALID_DATA;return nullptr;}
    Handle owned;error=reply.error;
    if(!error&&reply.handle)
    {
        if(!DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(reply.handle),GetCurrentProcess(),&owned.h,GENERIC_READ,FALSE,0))error=GetLastError();
        else
        {
            SparcStatus status{};DWORD bytes=0;
            if(!DeviceIoControl(owned.h,SPARC_AVR_IOCTL_STATUS,nullptr,0,&status,sizeof status,&bytes,nullptr)||!validStatus(status,bytes))error=ERROR_INVALID_DATA;
        }
    }
    else if(!error)error=ERROR_INVALID_DATA;
    Acknowledgement ack;ack.handle=reply.handle;
    if(!io(pipe.h,true,&ack,sizeof ack,nullptr,1500)){error=ERROR_WRITE_FAULT;return nullptr;}
    if(error||stop.load())return nullptr;
    return owned.take();
}
}

// The endpoint must already exist. Only a read handle is requested,
// either directly or from a running, authenticated SPARC service.
void* openInput(const std::atomic<bool>& stop, std::string& error)
{
    if(stop.load()) return nullptr;
    Handle device(sparc_acx::openRawInterface());
    if (device.h!=INVALID_HANDLE_VALUE)
    {
        SparcStatus status{};DWORD bytes=0;
        if(DeviceIoControl(device.h,SPARC_AVR_IOCTL_STATUS,nullptr,0,&status,sizeof status,&bytes,nullptr)
           && validStatus(status,bytes)) return device.take();
        error="Unrecognized SPARC Virtual AVR status.";
        return nullptr;
    }
    const auto direct=GetLastError();
    DWORD code=0;
    if (auto* handle=openAccessServiceInput(stop,code)) return handle;
    error="SPARC Virtual AVR unavailable. Verify the installed ACX endpoint and read access "
          "or use an existing access service (Windows "+std::to_string(direct)+"/"+std::to_string(code)+").";
    return nullptr;
}
}
#endif
