#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <mutex>

namespace xtc::avr
{
// Receiver/control threads only; never used by an audio callback. Owns the
// sole raw handle and releases it on the documented PnP query-remove event.
// The small API table permits removal/IO lifetime tests without a live device.
class RawDeviceConnection
{
public:
    struct Api
    {
        decltype(&CM_Register_Notification) registerNotification=CM_Register_Notification;
        decltype(&CM_Unregister_Notification) unregisterNotification=CM_Unregister_Notification;
        decltype(&DeviceIoControl) control=DeviceIoControl;
        decltype(&CloseHandle) close=CloseHandle;
    };
    explicit RawDeviceConnection(HANDLE handle):RawDeviceConnection(handle,Api{}){}
    RawDeviceConnection(HANDLE handle,Api functions):handle(handle),api(functions){}
    RawDeviceConnection(const RawDeviceConnection&)=delete;
    RawDeviceConnection& operator=(const RawDeviceConnection&)=delete;
    ~RawDeviceConnection()
    {
        // Unregister waits for pending callbacks. Never hold their lock here,
        // and never unregister from the callback itself.
        if(notification)api.unregisterNotification(notification);
        std::lock_guard lock(mutex);closeLocked();
    }
    CONFIGRET registerNotifications()
    {
        if(registrationAttempted)return CR_INVALID_DATA;
        registrationAttempted=true;
        CM_NOTIFY_FILTER filter{};filter.cbSize=sizeof filter;
        filter.FilterType=CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
        filter.u.DeviceHandle.hTarget=handle;
        // A callback may run before this call returns. Its state is already
        // initialized and it does not read or write notification.
        return api.registerNotification(&filter,this,notify,&notification);
    }
    bool control(DWORD code,void* output,DWORD size,DWORD& bytes,DWORD& error)
    {
        std::lock_guard lock(mutex);bytes=0;
        if(handle==INVALID_HANDLE_VALUE||!handle){error=ERROR_DEVICE_NOT_CONNECTED;return false;}
        const bool ok=api.control(handle,code,nullptr,0,output,size,&bytes,nullptr)!=FALSE;
        error=ok?ERROR_SUCCESS:GetLastError();return ok;
    }
    bool waitingForRemoval()
    {
        std::lock_guard lock(mutex);return removalPending;
    }
private:
    static DWORD CALLBACK notify(HCMNOTIFICATION,PVOID context,CM_NOTIFY_ACTION action,
                                 PCM_NOTIFY_EVENT_DATA,DWORD)
    {
        auto& self=*static_cast<RawDeviceConnection*>(context);
        std::lock_guard lock(self.mutex);
        switch(action)
        {
        case CM_NOTIFY_ACTION_DEVICEQUERYREMOVE:
            self.removalPending=true;self.closeLocked();break;
        case CM_NOTIFY_ACTION_DEVICEREMOVEPENDING:
        case CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE:
            // REMOVEPENDING already resolves query-remove. Windows does not
            // promise a later REMOVECOMPLETE to this registration. Let the
            // receiver unregister off-callback and rediscover present interfaces.
            self.closeLocked();self.removalPending=false;break;
        case CM_NOTIFY_ACTION_DEVICEQUERYREMOVEFAILED:
            // May arrive without a preceding query. Keep an open handle then;
            // otherwise the worker can discover/reopen the same device.
            self.removalPending=false;break;
        default:break;
        }
        return ERROR_SUCCESS; // This input never vetoes a user device removal.
    }
    void closeLocked()
    {
        if(handle!=INVALID_HANDLE_VALUE&&handle){api.close(handle);handle=INVALID_HANDLE_VALUE;}
    }
    HANDLE handle=INVALID_HANDLE_VALUE;
    Api api;
    HCMNOTIFICATION notification=nullptr;
    std::mutex mutex;
    bool registrationAttempted=false,removalPending=false;
};
}
#endif
