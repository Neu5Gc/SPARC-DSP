#pragma once
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wbemidl.h>

namespace xtc::boot_policy_detail
{
// WMI represents a CIM_UINT32 property as VT_I4, even for unsigned values.
// Filling an in-memory method input does not invoke the BCD provider.
inline HRESULT fillBooleanParameters(IWbemClassObject* input, bool enabled)
{
    if (input == nullptr) return E_POINTER;
    VARIANT type;
    VariantInit(&type);
    type.vt = VT_I4;
    type.lVal = static_cast<LONG>(0x16000049u);
    const auto status = input->Put(L"Type", 0, &type, 0);
    if (FAILED(status)) return status;
    VARIANT flag;
    VariantInit(&flag);
    flag.vt = VT_BOOL;
    flag.boolVal = enabled ? VARIANT_TRUE : VARIANT_FALSE;
    return input->Put(L"Boolean", 0, &flag, 0);
}
}
#endif