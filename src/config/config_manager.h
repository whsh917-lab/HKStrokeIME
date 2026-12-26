#pragma once

#include "../common/types.h"
#include <cstdint>
#include <string>

namespace hkstroke {

// Manages single portable data folder (settings.json + user_dict.json)
// and supports 1-click Reset + USB/Google Drive export & import.
class ConfigManager {
public:
    ConfigManager() = default;

    // Resolves the active portable_data directory:
    //  1. If portable_path.txt exists next to the DLL/EXE and points to a valid dir, use it.
    //  2. Else if <module_dir>\portable_data or <parent_dir>\portable_data exists, use it.
    //  3. Else create/use <module_dir>\portable_data.
    static std::wstring ResolvePortableDir(const std::wstring& module_dir);

    // Resolves dictionary path (<dir>\dict\hk_stroke.bin) relative to DLL/EXE dir or parent.
    static std::wstring ResolveDictPath(const std::wstring& module_dir);

    // Initializes paths relative to a portable_data directory.
    void SetPortableDir(const std::wstring& portable_dir);
    const std::wstring& PortableDir() const noexcept { return portable_dir_; }
    std::wstring SettingsPath() const;
    std::wstring UserDictPath() const;

    // Load settings.json (creates defaults if missing or corrupt).
    bool Load();
    // Atomic write (temp file + MoveFileExW) to settings.json.
    bool Save() const;

    // 1-click Reset Settings to factory defaults (saves immediately and signals reload event).
    bool ResetToDefaults(bool signal_reload = true);

    // Reloads settings.json if its last-write timestamp changed since last Load/Save.
    // Returns true if reloaded.
    bool ReloadIfChanged();

    // Signals live TSF instances via Local\HKStrokeIME_ConfigReloadEvent.
    static void SignalReloadEvent();

    // Export/import full portable bundle (settings.json + user_dict.json) for USB / Google Drive.
    bool ExportPortableBundle(const std::wstring& dest_folder) const;
    bool ImportPortableBundle(const std::wstring& src_folder, bool signal_reload = true);

    // Optional portable folder redirection via portable_path.txt next to module_dir.
    static bool WritePortableRedirect(const std::wstring& module_dir, const std::wstring& target_dir);

    AppSettings& Settings() noexcept { return settings_; }
    const AppSettings& Settings() const noexcept { return settings_; }

private:
    std::wstring portable_dir_;
    AppSettings  settings_ = AppSettings::MakeDefaults();
    uint64_t     last_write_time_ = 0;
};

} // namespace hkstroke
