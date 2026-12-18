// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <windows.h>
#include <cfgmgr32.h>
#include <mutex>
#include "Monitor.h"

namespace game
{
// Client of an already installed SPARC Virtual AVR. No installation,
// elevation, service start or changes to the user's endpoint configuration.
class Avr
{
    struct Handle
    {
        HANDLE h{};
        bool valid() const { return h && h!=INVALID_HANDLE_VALUE; }
        ~Handle() { if (valid()) CloseHandle(h); }
    };
    Handle device;
    std::mutex gate;
    HCMNOTIFICATION notification{};
    static DWORD CALLBACK removal(HCMNOTIFICATION,void* context,CM_NOTIFY_ACTION action,
                                  PCM_NOTIFY_EVENT_DATA,DWORD)
    {
        if (action==CM_NOTIFY_ACTION_DEVICEQUERYREMOVE ||
            action==CM_NOTIFY_ACTION_DEVICEREMOVEPENDING ||
            action==CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE)
        {
            auto& self=*static_cast<Avr*>(context);
            std::lock_guard lock(self.gate);
            if(self.device.valid()) CloseHandle(self.device.h);
            self.device.h=nullptr;
        }
        return ERROR_SUCCESS;
    }

    static DWORD pid()
    {
        auto scm=OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT);
        if (!scm) return 0;
        auto service=OpenServiceW(scm,L"SPARCAVRAccess",SERVICE_QUERY_STATUS);
        CloseServiceHandle(scm);
        if (!service) return 0;
        SERVICE_STATUS_PROCESS info{};
        DWORD n{};
        const bool ok=QueryServiceStatusEx(service,SC_STATUS_PROCESS_INFO,
            reinterpret_cast<BYTE*>(&info),sizeof info,&n)!=FALSE;
        CloseServiceHandle(service);
        return ok && info.dwCurrentState==SERVICE_RUNNING ? info.dwProcessId : 0;
    }

    static bool exchange(HANDLE pipe,void* data,DWORD len,bool writing)
    {
        Handle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        if (!event.valid()) return false;
        OVERLAPPED op{};
        op.hEvent=event.h;
        DWORD n=0;
        if (!(writing ? WriteFile(pipe,data,len,&n,&op) : ReadFile(pipe,data,len,&n,&op)))
        {
            if (GetLastError()!=ERROR_IO_PENDING) return false;
            if (WaitForSingleObject(op.hEvent,1000)!=WAIT_OBJECT_0)
            {
                CancelIoEx(pipe,&op);
                GetOverlappedResult(pipe,&op,&n,TRUE);
                return false;
            }
            if (!GetOverlappedResult(pipe,&op,&n,FALSE)) return false;
        }
        return n==len;
    }

    bool borrow()
    {
        const DWORD expected=pid();
        if (!expected) return false;
        Handle pipe{CreateFileW(L"\\\\.\\pipe\\SPARC-AVR-ACCESS-v1",
            FILE_READ_DATA|FILE_WRITE_DATA|SYNCHRONIZE,0,nullptr,OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr)};
        ULONG server{};
        if (!pipe.valid() || !GetNamedPipeServerProcessId(pipe.h,&server) ||
            server!=expected || server!=pid()) return false;
        std::uint64_t request=0x3156535341435053ull;
        std::uint64_t reply[3]{};
        if (!exchange(pipe.h,&request,8,true) || !exchange(pipe.h,reply,24,false) ||
            reply[0]!=request || reply[2] || !reply[1]) return false;
        const bool copied=DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(reply[1]),
            GetCurrentProcess(),&device.h,GENERIC_READ,FALSE,0)!=FALSE;
        return exchange(pipe.h,reply,16,true) && copied;
    }

    bool direct()
    {
        GUID id{0x977d5218,0x5881,0x40db,{0xa8,0xed,0x36,0x86,0x58,0x0e,0xa1,0xbb}};
        constexpr auto present=CM_GET_DEVICE_INTERFACE_LIST_PRESENT;
        wchar_t path[4096]{};
        if (CM_Get_Device_Interface_ListW(&id,nullptr,path,4096,present)!=CR_SUCCESS ||
            !path[0] || path[wcslen(path)+1]) return false;
        device.h=CreateFileW(path,GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
        return device.valid();
    }

public:
    bool open()
    {
        if (!direct() && !borrow()) return false;
        CM_NOTIFY_FILTER f{};
        f.cbSize=sizeof f;
        f.FilterType=CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
        f.u.DeviceHandle.hTarget=device.h;
        return CM_Register_Notification(&f,this,removal,&notification)==CR_SUCCESS;
    }
    ~Avr() { if(notification) CM_Unregister_Notification(notification); }

    std::array<std::uint8_t,208> state{};
    std::array<std::uint8_t,208+65536> data{};
    DWORD count{};
    Result poll()
    {
        std::lock_guard lock(gate);
        DWORD n{};
        count=0;
        if (!device.valid() || !DeviceIoControl(device.h,0x226000,nullptr,0,state.data(),
            DWORD(state.size()),&n,nullptr) || n!=state.size()) return Result::invalid;
        const auto current=status(state);
        if (current!=Result::playing || !field(state,64)) return current;
        if (!DeviceIoControl(device.h,0x226004,nullptr,0,data.data(),DWORD(data.size()),&count,nullptr))
        {
            const auto error=GetLastError();
            count=0;
            if (error!=ERROR_NO_MORE_ITEMS && error!=ERROR_NO_DATA && error!=ERROR_NOT_READY)
                return Result::invalid;
        }
        return count<=data.size() ? Result::playing : Result::invalid;
    }
};
}
