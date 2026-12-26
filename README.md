# 香港筆畫輸入法 (HKStrokeIME)

Pure native Windows 11 C++20 **TSF (Text Services Framework)** Hong Kong stroke IME engineered for speed, gaming safety, and an authentic iPhone-style mobile full-stroke experience — replacing legacy PIME-based G6 setups.

## Features
- **Pure Native TSF (x64 + x86 DLLs)**: Zero PIME wrapper, zero third-party runtime dependencies, pure Windows system imports only.
- **iPhone-Style Full Stroke Only**: Full stroke sequence matching with wildcard `*` support — no 頭三尾三 (3+3) rule and no 出碼 hints on candidates.
- **HK Traditional + Unfiltered Cantonese Prediction**: Compiled binary dictionary (`dict/hk_stroke.bin`) with Hong Kong Traditional prioritization, HK Education Bureau alternate stroke orders, authentic Cantonese colloquial slang & unfiltered profanity (`𨳒` / `𨳍` / `𨶙` / `𨳊`, etc.), multi-context 1–3 character prediction (`聯想字`), and local adaptive learning (`user_dict.json`).
- **Windows 11 Fluent Acrylic UI**: Direct2D/DirectWrite candidate bar with DWM Acrylic (`DWMSBT_TRANSIENTWINDOW`), rounded corners (`DWMWCP_ROUND`), horizontal/vertical layout, Dark/Light/System theme, adjustable font size & opacity, and `HKStrokeSettings.exe` companion app.
- **Low-Latency & Leak-Free**: Fast binary trie load and sub-millisecond keystroke response.

## 1-Click Install / Uninstall

### Option A: Batch Launcher (Recommended)
Double-click **`Install.bat`** (auto-elevates via UAC) to install `HKStrokeIME_x64.dll`, `HKStrokeIME_x86.dll`, `HKStrokeSettings.exe`, `dict/hk_stroke.bin`, UWP (`ALL APPLICATION PACKAGES`) ACLs, and the **HKStrokeIME Settings** Start Menu shortcut.

Double-click **`Uninstall.bat`** to unregister both DLLs and remove program files (your `portable_data/` folder is preserved).

### Option B: PowerShell Scripts
```powershell
# Install (works from both repo root and dist\HKStrokeIME-Portable)
powershell -ExecutionPolicy Bypass -File .\scripts\install.ps1

# Uninstall (add -RemoveData to also delete portable_data)
powershell -ExecutionPolicy Bypass -File .\scripts\uninstall.ps1
```

### Option C: Compile Setup Executable (Inno Setup 6)
```powershell
ISCC.exe installer\HKStrokeIME.iss
```
Outputs `dist\HKStrokeIME-Setup.exe`.

After installing, press **`Win+Space`** and select **香港筆畫 (HKStroke)**. Launch **HKStrokeIME Settings** from the Start Menu (or run `HKStrokeSettings.exe`) to customize keys, theme, and sync options.

## Custom Keymap Guide
Default layout is a 3-over-3 grid:

| Row | Key | Stroke / Action |
|---|---|---|
| Top | `U` | 橫 `一` |
| Top | `I` | 豎 `丨` |
| Top | `O` | 撇 `丿` |
| Bottom | `J` | 點 `丶` |
| Bottom | `K` | 折 `フ` |
| Bottom | `L` | 通配 `*` (wildcard) |

Other defaults: `1`–`9` select candidate, `Space` commits #1, `Enter` commits raw, `Backspace` deletes stroke/char, `Esc` cancels composition, `-`/`=` or `PageUp`/`PageDown` paginate, short solo `Shift` tap toggles Chinese/English.

### Left-Hand Ergonomic Example (`Q/W/E/A/S/D`)
For one-handed left-side typing, map: **`Q=一, W=丨, E=丿, A=丶, S=フ, D=*`**.

You can change bindings either in **`HKStrokeSettings.exe` → 自訂按鍵** or directly in `portable_data/settings.json`:
```json
"keys": {
  "key_heng": 81,
  "key_shu": 87,
  "key_pie": 69,
  "key_dian": 65,
  "key_zhe": 83,
  "key_wildcard": 68
}
```

## Portable HDD / SSD / USB / Google Drive Use
Copy the **`dist\HKStrokeIME-Portable`** folder anywhere (external HDD/SSD, USB drive, or synced folder). All user preferences and learned words stay inside a single folder:
- `portable_data/settings.json` — theme, layout, font size, opacity, custom keymap, punctuation rules
- `portable_data/user_dict.json` — adaptive local frequency learning (unigrams & bigrams; initialized from `portable_data/user_dict.template.json` on fresh clones)

To keep `portable_data/` on a USB drive, external SSD, or Google Drive/OneDrive folder while installed in `Program Files`, create a **`portable_path.txt`** file next to the DLL/EXE (e.g. `C:\Program Files\HKStrokeIME\portable_path.txt`) containing the target directory path, or configure it from **`HKStrokeSettings.exe` → 便攜與同步**.

## `Win+Space` & EAC / Anti-Cheat Note
HKStrokeIME is a **pure native TSF COM DLL** with:
- Zero `SetWindowsHookEx` global keyboard/mouse hooks
- Zero `GetAsyncKeyState` polling
- Zero overlays, DLL injection, or memory manipulation (`CreateRemoteThread`, `WriteProcessMemory`, `VirtualAllocEx`)
- `WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST` and `MA_NOACTIVATE` on UI windows so focus is never stolen

This design is built to be safe alongside **Easy Anti-Cheat (EAC)**, **Vanguard**, and **BattlEye**. During competitive EAC/FPS matches, press **`Win+Space`** to switch to your pure English keyboard layout so no IME composition intercepts game keys. Outside of matches (or while chatting), solo **`Shift` tap toggle enforces `<= 400 ms`** with no chorded keys, preventing `Shift` sprint-holds and `Shift+WASD` combos from accidentally toggling Chinese/English mode.

## Build From Source
```powershell
# Requires portable llvm-mingw (x64 + x86)
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Target All
```
Rebuild the binary dictionary:
```powershell
python .\tools\build_dict.py
```

## License
Released under the [MIT License](LICENSE).
