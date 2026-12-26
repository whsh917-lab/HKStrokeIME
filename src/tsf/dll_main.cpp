#include "class_factory.h"
#include "dll_globals.h"
#include "tsf_compat.h"
#include "../common/guids.h"

#include <windows.h>
#include <olectl.h>
#include <new>

namespace hkstroke {

HINSTANCE g_hinstance = nullptr;
LONG      g_dll_ref_count = 0;

void DllAddRef() noexcept {
    InterlockedIncrement(&g_dll_ref_count);
}

void DllRelease() noexcept {
    InterlockedDecrement(&g_dll_ref_count);
}

namespace {

constexpr wchar_t kInprocSubkey[] =
    L"CLSID\\{7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F01}\\InProcServer32";
constexpr wchar_t kClsidSubkey[] =
    L"CLSID\\{7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F01}";

HRESULT RegisterComServer() {
    WCHAR module_path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(g_hinstance, module_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    HKEY hkey = nullptr;
    LONG rc = RegCreateKeyExW(
        HKEY_CLASSES_ROOT, kClsidSubkey, 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hkey, nullptr);
    if (rc != ERROR_SUCCESS) return HRESULT_FROM_WIN32(rc);

    RegSetValueExW(hkey, nullptr, 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(kImeName),
                   static_cast<DWORD>((lstrlenW(kImeName) + 1) * sizeof(WCHAR)));
    RegCloseKey(hkey);

    hkey = nullptr;
    rc = RegCreateKeyExW(
        HKEY_CLASSES_ROOT, kInprocSubkey, 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hkey, nullptr);
    if (rc != ERROR_SUCCESS) return HRESULT_FROM_WIN32(rc);

    rc = RegSetValueExW(hkey, nullptr, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(module_path),
                        static_cast<DWORD>((len + 1) * sizeof(WCHAR)));
    if (rc == ERROR_SUCCESS) {
        constexpr wchar_t kApartment[] = L"Apartment";
        rc = RegSetValueExW(hkey, L"ThreadingModel", 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(kApartment),
                            sizeof(kApartment));
    }
    RegCloseKey(hkey);
    return HRESULT_FROM_WIN32(rc);
}

void UnregisterComServer() {
    RegDeleteKeyW(HKEY_CLASSES_ROOT, kInprocSubkey);
    RegDeleteKeyW(HKEY_CLASSES_ROOT, kClsidSubkey);
}

HRESULT RegisterTsfProfile() {
    WCHAR module_path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(g_hinstance, module_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    ITfInputProcessorProfiles* profiles = nullptr;
    HRESULT hr = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfInputProcessorProfiles, reinterpret_cast<void**>(&profiles));
    if (FAILED(hr) || !profiles) return hr;

    hr = profiles->Register(CLSID_HKStrokeIME);
    if (SUCCEEDED(hr)) {
        const ULONG desc_len = static_cast<ULONG>(lstrlenW(kImeDisplayName));
        hr = profiles->AddLanguageProfile(
            CLSID_HKStrokeIME,
            kHkLangId,
            GUID_HKStrokeIME_Profile,
            kImeDisplayName,
            desc_len,
            module_path,
            len,
            0);
        if (SUCCEEDED(hr)) {
            profiles->EnableLanguageProfile(
                CLSID_HKStrokeIME, kHkLangId, GUID_HKStrokeIME_Profile, TRUE);
        }
    }
    profiles->Release();
    return hr;
}

void UnregisterTsfProfile() {
    ITfInputProcessorProfiles* profiles = nullptr;
    if (SUCCEEDED(CoCreateInstance(
            CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
            IID_ITfInputProcessorProfiles, reinterpret_cast<void**>(&profiles))) &&
        profiles) {
        profiles->RemoveLanguageProfile(
            CLSID_HKStrokeIME, kHkLangId, GUID_HKStrokeIME_Profile);
        profiles->Unregister(CLSID_HKStrokeIME);
        profiles->Release();
    }
}

HRESULT RegisterTsfCategories() {
    ITfCategoryMgr* cat_mgr = nullptr;
    HRESULT hr = CoCreateInstance(
        CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfCategoryMgr, reinterpret_cast<void**>(&cat_mgr));
    if (FAILED(hr) || !cat_mgr) return hr;

    const GUID categories[] = {
        GUID_TFCAT_TIP_KEYBOARD,
        tsf_guids::kTfcatTipcapSecureMode,
        tsf_guids::kTfcatTipcapUiElementEnabled,
        tsf_guids::kTfcatTipcapInputModeCompartment,
        tsf_guids::kTfcatTipcapComless,
        tsf_guids::kTfcatTipcapImmersiveSupport,
        tsf_guids::kTfcatTipcapSystraySupport,
        GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
    };

    for (const GUID& cat : categories) {
        HRESULT cat_hr = cat_mgr->RegisterCategory(CLSID_HKStrokeIME, cat, CLSID_HKStrokeIME);
        if (FAILED(cat_hr)) {
            hr = cat_hr;
        }
    }

    cat_mgr->Release();
    return hr;
}

void UnregisterTsfCategories() {
    ITfCategoryMgr* cat_mgr = nullptr;
    if (SUCCEEDED(CoCreateInstance(
            CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
            IID_ITfCategoryMgr, reinterpret_cast<void**>(&cat_mgr))) &&
        cat_mgr) {
        const GUID categories[] = {
            GUID_TFCAT_TIP_KEYBOARD,
            tsf_guids::kTfcatTipcapSecureMode,
            tsf_guids::kTfcatTipcapUiElementEnabled,
            tsf_guids::kTfcatTipcapInputModeCompartment,
            tsf_guids::kTfcatTipcapComless,
            tsf_guids::kTfcatTipcapImmersiveSupport,
            tsf_guids::kTfcatTipcapSystraySupport,
            GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
        };
        for (const GUID& cat : categories) {
            cat_mgr->UnregisterCategory(CLSID_HKStrokeIME, cat, CLSID_HKStrokeIME);
        }
        cat_mgr->Release();
    }
}

} // namespace

} // namespace hkstroke

// Strictly NO I/O, NO COM initialization, NO dictionary loading in DllMain.
extern "C" BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        hkstroke::g_hinstance = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_INVALIDARG;
    *ppv = nullptr;

    if (!IsEqualCLSID(rclsid, hkstroke::CLSID_HKStrokeIME)) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    hkstroke::ClassFactory* factory = new (std::nothrow) hkstroke::ClassFactory();
    if (!factory) {
        return E_OUTOFMEMORY;
    }

    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllCanUnloadNow() {
    return (hkstroke::g_dll_ref_count == 0) ? S_OK : S_FALSE;
}

STDAPI DllRegisterServer() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool need_uninit = SUCCEEDED(hr);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        return hr;
    }

    hr = hkstroke::RegisterComServer();
    if (SUCCEEDED(hr)) {
        hr = hkstroke::RegisterTsfProfile();
    }
    if (SUCCEEDED(hr)) {
        hr = hkstroke::RegisterTsfCategories();
    }

    if (need_uninit) {
        CoUninitialize();
    }
    return hr;
}

STDAPI DllUnregisterServer() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool need_uninit = SUCCEEDED(hr);

    hkstroke::UnregisterTsfCategories();
    hkstroke::UnregisterTsfProfile();
    hkstroke::UnregisterComServer();

    if (need_uninit) {
        CoUninitialize();
    }
    return S_OK;
}
