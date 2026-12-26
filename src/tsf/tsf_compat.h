#pragma once

#include <windows.h>
#include <msctf.h>

// MinGW-w64's msctf.h omits several Windows 7/8/10/11 TSF interfaces and TIPCAP GUIDs.
// Define only what is missing using the official Windows SDK UUIDs and vtable layouts.

#ifndef __ITfTextInputProcessorEx_INTERFACE_DEFINED__
#define __ITfTextInputProcessorEx_INTERFACE_DEFINED__

// {6E4E2102-F9CD-433D-B496-303CE03A6507}
inline constexpr GUID IID_ITfTextInputProcessorEx = {
    0x6e4e2102, 0xf9cd, 0x433d, { 0xb4, 0x96, 0x30, 0x3c, 0xe0, 0x3a, 0x65, 0x07 }
};

MIDL_INTERFACE("6e4e2102-f9cd-433d-b496-303ce03a6507")
ITfTextInputProcessorEx : public ITfTextInputProcessor
{
public:
    virtual HRESULT STDMETHODCALLTYPE ActivateEx(
        ITfThreadMgr* ptim,
        TfClientId tid,
        DWORD dwFlags) = 0;
};
__CRT_UUID_DECL(ITfTextInputProcessorEx,
    0x6e4e2102, 0xf9cd, 0x433d, 0xb4, 0x96, 0x30, 0x3c, 0xe0, 0x3a, 0x65, 0x07)

#endif // __ITfTextInputProcessorEx_INTERFACE_DEFINED__

#ifndef __ITfDisplayAttributeProvider_INTERFACE_DEFINED__
#define __ITfDisplayAttributeProvider_INTERFACE_DEFINED__

// {FEE47777-163C-4769-996A-6E9C50AD8F54}
inline constexpr GUID IID_ITfDisplayAttributeProvider = {
    0xfee47777, 0x163c, 0x4769, { 0x99, 0x6a, 0x6e, 0x9c, 0x50, 0xad, 0x8f, 0x54 }
};

MIDL_INTERFACE("fee47777-163c-4769-996a-6e9c50ad8f54")
ITfDisplayAttributeProvider : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE EnumDisplayAttributeInfo(
        IEnumTfDisplayAttributeInfo** ppEnum) = 0;

    virtual HRESULT STDMETHODCALLTYPE GetDisplayAttributeInfo(
        REFGUID guid,
        ITfDisplayAttributeInfo** ppInfo) = 0;
};
__CRT_UUID_DECL(ITfDisplayAttributeProvider,
    0xfee47777, 0x163c, 0x4769, 0x99, 0x6a, 0x6e, 0x9c, 0x50, 0xad, 0x8f, 0x54)

#endif // __ITfDisplayAttributeProvider_INTERFACE_DEFINED__

#ifndef __ITfFnConfigure_INTERFACE_DEFINED__
#define __ITfFnConfigure_INTERFACE_DEFINED__

// {88F567C6-1757-49F8-A1B2-89234C1EEFF9}
inline constexpr GUID IID_ITfFnConfigure = {
    0x88f567c6, 0x1757, 0x49f8, { 0xa1, 0xb2, 0x89, 0x23, 0x4c, 0x1e, 0xef, 0xf9 }
};

MIDL_INTERFACE("88f567c6-1757-49f8-a1b2-89234c1eeff9")
ITfFnConfigure : public ITfFunction
{
public:
    virtual HRESULT STDMETHODCALLTYPE Show(
        HWND hwndParent,
        LANGID langid,
        REFGUID rguidProfile) = 0;
};
__CRT_UUID_DECL(ITfFnConfigure,
    0x88f567c6, 0x1757, 0x49f8, 0xa1, 0xb2, 0x89, 0x23, 0x4c, 0x1e, 0xef, 0xf9)

#endif // __ITfFnConfigure_INTERFACE_DEFINED__

// Safe inline constants for TIP capability categories (avoiding link errors if uuid.lib lacks them).
namespace hkstroke::tsf_guids {

// {49D2F9CE-1F5E-11D7-A6D3-00065B84435C}
inline constexpr GUID kTfcatTipcapSecureMode = {
    0x49d2f9ce, 0x1f5e, 0x11d7, { 0xa6, 0xd3, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c }
};
// {49D2F9CF-1F5E-11D7-A6D3-00065B84435C}
inline constexpr GUID kTfcatTipcapUiElementEnabled = {
    0x49d2f9cf, 0x1f5e, 0x11d7, { 0xa6, 0xd3, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c }
};
// {CCF05DD7-4A87-11D7-A6E2-00065B84435C}
inline constexpr GUID kTfcatTipcapInputModeCompartment = {
    0xccf05dd7, 0x4a87, 0x11d7, { 0xa6, 0xe2, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c }
};
// {364215D9-75BC-11D7-A6EF-00065B84435C}
inline constexpr GUID kTfcatTipcapComless = {
    0x364215d9, 0x75bc, 0x11d7, { 0xa6, 0xef, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c }
};
// {13A016DF-560B-46CD-947A-4C3AF1E0E35D}
inline constexpr GUID kTfcatTipcapImmersiveSupport = {
    0x13a016df, 0x560b, 0x46cd, { 0x94, 0x7a, 0x4c, 0x3a, 0xf1, 0xe0, 0xe3, 0x5d }
};
// {25504FB4-7BAB-4BC1-9C69-CF81890F0EF5}
inline constexpr GUID kTfcatTipcapSystraySupport = {
    0x25504fb4, 0x7bab, 0x4bc1, { 0x9c, 0x69, 0xcf, 0x81, 0x89, 0x0f, 0x0e, 0xf5 }
};
// {34B45670-7526-11D2-A147-00105A2799B5}
inline constexpr GUID kPropAttribute = {
    0x34b45670, 0x7526, 0x11d2, { 0xa1, 0x47, 0x00, 0x10, 0x5a, 0x27, 0x99, 0xb5 }
};

} // namespace hkstroke::tsf_guids

#ifndef TF_TMF_IMMERSIVEMODE
#define TF_TMF_IMMERSIVEMODE 0x40000000
#endif

#ifndef TF_MOD_IGNORE_ALL_MODIFIER
#define TF_MOD_IGNORE_ALL_MODIFIER 0x0400
#endif

#ifndef TF_DA_COL_NONE
#define TF_CT_NONE_VAL TF_CT_NONE
#endif

#ifndef TF_CLIENTID_NULL
#define TF_CLIENTID_NULL ((TfClientId)0)
#endif

#ifndef TF_INVALID_GUIDATOM
#define TF_INVALID_GUIDATOM ((TfGuidAtom)0)
#endif

#ifndef TF_INVALID_COOKIE
#define TF_INVALID_COOKIE ((DWORD)-1)
#endif
