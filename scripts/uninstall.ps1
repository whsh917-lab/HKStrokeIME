param(
    [string]$InstallDir = "$env:ProgramFiles\HKStrokeIME",
    [switch]$RemoveData,
    [switch]$SkipPause
)

$ErrorActionPreference = "Stop"

# Self-elevate via UAC if not running as Administrator
$isAdmin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    $argsList = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$PSCommandPath`"", "-InstallDir", "`"$InstallDir`"")
    if ($RemoveData) { $argsList += "-RemoveData" }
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
    Write-Host "[UNINSTALL] Removing HKStrokeIME from $InstallDir ..." -ForegroundColor Cyan

    # Stop running Settings app
    Get-Process -Name "HKStrokeSettings" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue

    # Unregister both 64-bit and 32-bit TSF COM DLLs
    $RegSvr64 = Join-Path $env:SystemRoot "System32\regsvr32.exe"
    $RegSvr32 = Join-Path $env:SystemRoot "SysWOW64\regsvr32.exe"
    $Dll64 = Join-Path $InstallDir "HKStrokeIME_x64.dll"
    $Dll32 = Join-Path $InstallDir "HKStrokeIME_x86.dll"

    if (Test-Path $Dll64) {
        Start-Process -FilePath $RegSvr64 -ArgumentList "/u", "/s", "`"$Dll64`"" -Wait | Out-Null
        Write-Host "  Unregistered HKStrokeIME_x64.dll"
    }
    if ((Test-Path $Dll32) -and (Test-Path $RegSvr32)) {
        Start-Process -FilePath $RegSvr32 -ArgumentList "/u", "/s", "`"$Dll32`"" -Wait | Out-Null
        Write-Host "  Unregistered HKStrokeIME_x86.dll"
    }

    # Remove Start Menu shortcut (current ASCII name and legacy localized name)
    $StartMenu = [Environment]::GetFolderPath("CommonPrograms")
    $ShortcutNames = @(
        "HKStrokeIME Settings.lnk",
        "HKStrokeIME $([char]0x8A2D)$([char]0x5B9A).lnk"
    )
    foreach ($lnkName in $ShortcutNames) {
        $lnkPath = Join-Path $StartMenu $lnkName
        if (Test-Path $lnkPath) {
            Remove-Item -Path $lnkPath -Force
            Write-Host "  Removed Start Menu shortcut: $lnkName"
        }
    }

    # Remove files (preserving portable_data unless -RemoveData is specified)
    if (Test-Path $InstallDir) {
        if ($RemoveData) {
            Remove-Item -Path $InstallDir -Recurse -Force -ErrorAction SilentlyContinue
            Write-Host "  Removed $InstallDir (including portable_data)"
        } else {
            foreach ($sub in @("HKStrokeIME_x64.dll", "HKStrokeIME_x86.dll", "HKStrokeSettings.exe", "dict", "LICENSE", "README.md")) {
                $p = Join-Path $InstallDir $sub
                if (Test-Path $p) {
                    Remove-Item -Path $p -Recurse -Force -ErrorAction SilentlyContinue
                }
            }
            Write-Host "  Preserved user data under $(Join-Path $InstallDir 'portable_data')" -ForegroundColor Yellow
        }
    }

    Write-Host "[DONE] HKStrokeIME uninstalled." -ForegroundColor Green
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
