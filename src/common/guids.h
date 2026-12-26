#pragma once

#include <windows.h>
#include <guiddef.h>

namespace hkstroke {

// Unique CLSID for the HKStrokeIME Text Service:
// {7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F01}
inline constexpr CLSID CLSID_HKStrokeIME = {
    0x7e4a9d21, 0x6c3b, 0x4f8e,
    { 0x9a, 0x15, 0x2b, 0x7d, 0x4e, 0x8c, 0x1f, 0x01 }
};

// Unique Language Profile GUID (Traditional Chinese - Hong Kong SAR, 0x0C04):
// {7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F02}
inline constexpr GUID GUID_HKStrokeIME_Profile = {
    0x7e4a9d21, 0x6c3b, 0x4f8e,
    { 0x9a, 0x15, 0x2b, 0x7d, 0x4e, 0x8c, 0x1f, 0x02 }
};

// Unique Display Attribute GUID for composing stroke text:
// {7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F03}
inline constexpr GUID GUID_HKStrokeIME_DisplayAttr = {
    0x7e4a9d21, 0x6c3b, 0x4f8e,
    { 0x9a, 0x15, 0x2b, 0x7d, 0x4e, 0x8c, 0x1f, 0x03 }
};

// Unique Compartment GUID for internal settings reload signaling:
// {7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F04}
inline constexpr GUID GUID_HKStrokeIME_ReloadEvent = {
    0x7e4a9d21, 0x6c3b, 0x4f8e,
    { 0x9a, 0x15, 0x2b, 0x7d, 0x4e, 0x8c, 0x1f, 0x04 }
};

inline constexpr LANGID kHkLangId = MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_HONGKONG); // 0x0C04
inline constexpr wchar_t kImeName[] = L"HKStroke IME";
inline constexpr wchar_t kImeDisplayName[] = L"香港筆畫 (HKStroke)";
inline constexpr wchar_t kReloadMutexOrEventName[] = L"Local\\HKStrokeIME_ConfigReloadEvent";
inline constexpr wchar_t kModeWindowClass[] = L"HKStrokeIME_ModeToast";
inline constexpr wchar_t kCandidateWindowClass[] = L"HKStrokeIME_CandidateWindow";

// Note: Text strings for registry CLSID formatting.
inline constexpr wchar_t kClsidStr[] = L"{7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F01}";
inline constexpr wchar_t kProfileGuidStr[] = L"{7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F02}";

} // namespace hkstroke
