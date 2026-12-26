#pragma once

#include <windows.h>

namespace hkstroke {

extern HINSTANCE g_hinstance;
extern LONG      g_dll_ref_count;

void DllAddRef() noexcept;
void DllRelease() noexcept;

} // namespace hkstroke
