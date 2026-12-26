param(
    [string]$InstallDir = "$env:ProgramFiles\HKStrokeIME",
    [switch]$NoShortcut,
    [switch]$SkipPause
)

$ErrorActionPreference = "Stop"

# Self-elevate via UAC if not running as Administrator
$isAdmin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    $argsList = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$PSCommandPath`"", "-InstallDir", "`"$InstallDir`"")
    if ($NoShortcut) { $argsList += "-NoShortcut" }
    if ($SkipPause) { $argsList += "-SkipPause" }
    try {
        Start-Process -FilePath "powershell.exe" -ArgumentList $argsList -Verb RunAs
        exit 0
    } catch {
        Write-Host "[ERROR] Failed to elevate via UAC: $($_.Exception.Message)" -ForegroundColor Red
        exit 1
    }
}

try {
    $BundleRoot = Split-Path -Parent $PSScriptRoot
    $BuildDir = Join-Path $BundleRoot "build"

    # Support both portable bundle layout (x64/, x86/, root exe) and repo build/ layout
    $Required = @(
        @{ Src = $(if (Test-Path (Join-Path $BundleRoot "x64\HKStrokeIME_x64.dll")) { Join-Path $BundleRoot "x64\HKStrokeIME_x64.dll" } else { Join-Path $BuildDir "HKStrokeIME_x64.dll" }); Dst = "HKStrokeIME_x64.dll" },
        @{ Src = $(if (Test-Path (Join-Path $BundleRoot "x86\HKStrokeIME_x86.dll")) { Join-Path $BundleRoot "x86\HKStrokeIME_x86.dll" } else { Join-Path $BuildDir "HKStrokeIME_x86.dll" }); Dst = "HKStrokeIME_x86.dll" },
        @{ Src = $(if (Test-Path (Join-Path $BundleRoot "HKStrokeSettings.exe")) { Join-Path $BundleRoot "HKStrokeSettings.exe" } else { Join-Path $BuildDir "HKStrokeSettings.exe" }); Dst = "HKStrokeSettings.exe" }
    )
    foreach ($f in $Required) {
        if (-not (Test-Path $f.Src)) {
            throw "Missing package file: $($f.Src)"
        }
    }

    $DictSrc = Join-Path $BundleRoot "dict\hk_stroke.bin"
    if (-not (Test-Path $DictSrc)) {
        throw "Missing dictionary: $DictSrc"
    }

    Write-Host "[INSTALL] Installing HKStrokeIME to $InstallDir ..." -ForegroundColor Cyan

    Get-Process -Name "HKStrokeSettings" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue

    New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $InstallDir "dict") | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $InstallDir "portable_data") | Out-Null

    foreach ($f in $Required) {
        Copy-Item -Path $f.Src -Destination (Join-Path $InstallDir $f.Dst) -Force
    }
    Copy-Item -Path $DictSrc -Destination (Join-Path $InstallDir "dict\hk_stroke.bin") -Force

    # Copy default portable_data files only if not already present (preserve user edits & learning)
    $PortSrc = Join-Path $BundleRoot "portable_data"
    $SettingsDst = Join-Path $InstallDir "portable_data\settings.json"
    $SettingsSrc = Join-Path $PortSrc "settings.json"
    if ((Test-Path $SettingsSrc) -and -not (Test-Path $SettingsDst)) {
        Copy-Item -Path $SettingsSrc -Destination $SettingsDst -Force
    }

    $UserDictDst = Join-Path $InstallDir "portable_data\user_dict.json"
    if (-not (Test-Path $UserDictDst)) {
        $UserDictSrc = Join-Path $PortSrc "user_dict.json"
        $UserDictTpl = Join-Path $PortSrc "user_dict.template.json"
        if (Test-Path $UserDictSrc) {
            Copy-Item -Path $UserDictSrc -Destination $UserDictDst -Force
        } elseif (Test-Path $UserDictTpl) {
            Copy-Item -Path $UserDictTpl -Destination $UserDictDst -Force
        } else {
            $emptyDict = "{`n  `"schema_version`": 1,`n  `"unigrams`": {},`n  `"bigrams`": {}`n}`n"
            [System.IO.File]::WriteAllText($UserDictDst, $emptyDict, [System.Text.UTF8Encoding]::new($false))
        }
    }

    # Grant ALL APPLICATION PACKAGES (*S-1-15-2-1) ACLs for Windows 11 UWP/Store apps
    Write-Host "[ACL] Granting ALL APPLICATION PACKAGES permissions ..." -ForegroundColor Cyan
    & icacls.exe $InstallDir /grant "*S-1-15-2-1:(OI)(CI)RX" /T /Q | Out-Null
    & icacls.exe (Join-Path $InstallDir "portable_data") /grant "*S-1-15-2-1:(OI)(CI)M" /T /Q | Out-Null
    & icacls.exe (Join-Path $InstallDir "portable_data") /grant "BUILTIN\Users:(OI)(CI)M" /T /Q | Out-Null

    # Register both 64-bit and 32-bit TSF COM DLLs
    $RegSvr64 = Join-Path $env:SystemRoot "System32\regsvr32.exe"
    $RegSvr32 = Join-Path $env:SystemRoot "SysWOW64\regsvr32.exe"

    Write-Host "[REG] Registering HKStrokeIME_x64.dll ..." -ForegroundColor Cyan
    $p64 = Start-Process -FilePath $RegSvr64 -ArgumentList "/s", "`"$(Join-Path $InstallDir 'HKStrokeIME_x64.dll')`"" -Wait -PassThru
    if ($p64.ExitCode -ne 0) { throw "regsvr32 x64 failed with exit code $($p64.ExitCode)" }

    if (Test-Path $RegSvr32) {
        Write-Host "[REG] Registering HKStrokeIME_x86.dll ..." -ForegroundColor Cyan
        $p32 = Start-Process -FilePath $RegSvr32 -ArgumentList "/s", "`"$(Join-Path $InstallDir 'HKStrokeIME_x86.dll')`"" -Wait -PassThru
        if ($p32.ExitCode -ne 0) { throw "regsvr32 x86 failed with exit code $($p32.ExitCode)" }
    }

    if (-not $NoShortcut) {
        Write-Host "[SHORTCUT] Creating Start Menu shortcut ..." -ForegroundColor Cyan
        $StartMenu = [Environment]::GetFolderPath("CommonPrograms")
        $LnkPath = Join-Path $StartMenu "HKStrokeIME Settings.lnk"
        $WshShell = New-Object -ComObject WScript.Shell
        $Shortcut = $WshShell.CreateShortcut($LnkPath)
        $Shortcut.TargetPath = Join-Path $InstallDir "HKStrokeSettings.exe"
        $Shortcut.WorkingDirectory = $InstallDir
        $Shortcut.Description = "HKStrokeIME Settings"
        $Shortcut.Save()
    }

    Write-Host "[DONE] HKStrokeIME installed successfully!" -ForegroundColor Green
    Write-Host "  Press Win+Space to switch to HKStrokeIME." -ForegroundColor Yellow
    if (-not $SkipPause -and [Environment]::UserInteractive) {
        Read-Host "Press Enter to exit" | Out-Null
    }
    exit 0
} catch {
    Write-Host "[ERROR] $($_.Exception.Message)" -ForegroundColor Red
    if (-not $SkipPause -and [Environment]::UserInteractive) {
        Read-Host "Press Enter to exit" | Out-Null
    }
    exit 1
}
