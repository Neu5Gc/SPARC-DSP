#pragma once
#include <ntiologc.h>
// Startup/control failure only. Never called from the timer/audio completion.
// System event FinalStatus + UniqueErrorValue preserve the exact failing DDI
// even when the trial's cleanup disables the devnode and clears ProblemStatus.
inline NTSTATUS InitFailure(WDFDRIVER driver,ULONG stage,NTSTATUS status){
    if(NT_SUCCESS(status))return status;
    constexpr UCHAR bytes=UCHAR(sizeof(IO_ERROR_LOG_PACKET)+sizeof(ULONG));
    auto* event=static_cast<PIO_ERROR_LOG_PACKET>(
        IoAllocateErrorLogEntry(WdfDriverWdmGetDriverObject(driver),bytes));
    if(event){
        RtlZeroMemory(event,bytes);event->ErrorCode=IO_ERR_DRIVER_ERROR;
        event->UniqueErrorValue=stage;event->FinalStatus=status;
        event->DumpDataSize=2*sizeof(ULONG);
        event->DumpData[0]=0x58434153; // SACX marker
        event->DumpData[1]=stage;IoWriteErrorLogEntry(event);
    }
    return status;
}
