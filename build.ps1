param(
    [ValidateSet("All", "Core", "Engine", "UI", "Tests")]
    [string]$Target = "All",
    [switch]$SkipAudit
)

$ErrorActionPreference = "Stop"

$Root = $PSScriptRoot
$ToolsBin = $env:LLVM_MINGW_BIN
if ([string]::IsNullOrWhiteSpace($ToolsBin) -or -not (Test-Path (Join-Path $ToolsBin "x86_64-w64-mingw32-clang++.exe"))) {
    $clangOnPath = Get-Command "x86_64-w64-mingw32-clang++.exe" -ErrorAction SilentlyContinue
    if ($clangOnPath) {
        $ToolsBin = Split-Path -Parent $clangOnPath.Source
    } else {
        $ToolsBin = Join-Path (Split-Path -Parent $PSScriptRoot) "_tools\llvm-mingw\bin"
    }
}
$Clang64 = Join-Path $ToolsBin "x86_64-w64-mingw32-clang++.exe"
$Clang32 = Join-Path $ToolsBin "i686-w64-mingw32-clang++.exe"
$Windres64 = Join-Path $ToolsBin "x86_64-w64-mingw32-windres.exe"
$Objdump = Join-Path $ToolsBin "llvm-objdump.exe"
$BuildDir = Join-Path $Root "build"

if (-not (Test-Path $Clang64)) { throw "Missing compiler: $Clang64" }
if (-not (Test-Path $Clang32)) { throw "Missing compiler: $Clang32" }

New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$CommonFlags = @(
    "-std=c++20",
    "-O2",
    "-Wall",
    "-Wextra",
    "-DUNICODE",
    "-D_UNICODE",
    "-DWIN32_LEAN_AND_MEAN",
    "-DNOMINMAX",
    "-I$Root\src"
)

$DllStaticFlags = @(
    "-shared",
    "-static",
    "-static-libgcc",
    "-static-libstdc++",
    "-Wl,--subsystem,windows",
    "-Wl,--kill-at"
)

$ExeStaticFlags = @(
    "-static",
    "-static-libgcc",
    "-static-libstdc++"
)

$TsfSources = @(
    "$Root\src\tsf\dll_main.cpp",
    "$Root\src\tsf\class_factory.cpp",
    "$Root\src\tsf\key_processor.cpp",
    "$Root\src\tsf\edit_sessions.cpp",
    "$Root\src\tsf\text_service.cpp",
    "$Root\src\config\config_manager.cpp",
    "$Root\src\engine\stroke_engine.cpp",
    "$Root\src\ui\candidate_window.cpp"
)

$DefFile = "$Root\src\tsf\hkstroke_ime.def"

$TsfLibs = @(
    "-lole32",
    "-loleaut32",
    "-luuid",
    "-ladvapi32",
    "-lshell32",
    "-luser32",
    "-lgdi32",
    "-ldwmapi",
    "-ld2d1",
    "-ldwrite",
    "-lwindowscodecs",
    "-lshlwapi"
)

function Invoke-Compile {
    param([string]$Compiler, [string[]]$ArgsList, [string]$Label)
    Write-Host "[BUILD] $Label" -ForegroundColor Cyan
    & $Compiler @ArgsList
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed for $Label (exit code $LASTEXITCODE)"
    }
}

function Invoke-BinaryAudit {
    param([string]$BinPath, [bool]$CheckComExports = $false)
    if (-not (Test-Path $Objdump)) { return }
    Write-Host "[AUDIT] $BinPath" -ForegroundColor Yellow
    $dump = & $Objdump -p $BinPath

    if ($CheckComExports) {
        $requiredExports = @("DllGetClassObject", "DllCanUnloadNow", "DllRegisterServer", "DllUnregisterServer")
        foreach ($exp in $requiredExports) {
            if (-not ($dump | Select-String -SimpleMatch $exp)) {
                throw "AUDIT FAILED: missing export '$exp' in $BinPath"
            }
        }
    }

    $bannedApis = @("SetWindowsHookEx", "GetAsyncKeyState", "CreateRemoteThread", "WriteProcessMemory", "VirtualAllocEx")
    foreach ($api in $bannedApis) {
        if ($dump | Select-String -SimpleMatch $api) {
            throw "AUDIT FAILED: banned API '$api' found in $BinPath"
        }
    }

    $dllLines = $dump | Select-String -Pattern "DLL Name:\s*(.+)$"
    $importedDlls = foreach ($m in $dllLines) { $m.Matches[0].Groups[1].Value.Trim() }
    Write-Host ("  Imports: " + ($importedDlls -join ", "))
    $badDllPatterns = @("libstdc++", "libgcc", "libwinpthread", "libc++", "libunwind", "python")
    foreach ($d in $importedDlls) {
        foreach ($bad in $badDllPatterns) {
            if ($d.ToLowerInvariant().Contains($bad)) {
                throw "AUDIT FAILED: non-Windows runtime DLL dependency '$d' in $BinPath"
            }
        }
    }
    Write-Host "  Audit PASSED" -ForegroundColor Green
}

$BuildCore   = ($Target -in @("All", "Core"))
$BuildEngine = ($Target -in @("All", "Engine", "Tests"))
$BuildUI     = ($Target -in @("All", "UI"))
$BuildTests  = ($Target -in @("All", "Tests"))

if ($BuildCore) {
    foreach ($s in $TsfSources) {
        if (-not (Test-Path $s)) { throw "Missing source file: $s" }
    }
    $extraSrc = @()
    if (Test-Path "$Root\src\ui\mode_toast.cpp") {
        $extraSrc += "$Root\src\ui\mode_toast.cpp"
    }

    $out64 = "$BuildDir\HKStrokeIME_x64.dll"
    $args64 = $CommonFlags + $DllStaticFlags + $TsfSources + $extraSrc + @($DefFile, "-o", $out64) + $TsfLibs
    Invoke-Compile -Compiler $Clang64 -ArgsList $args64 -Label "HKStrokeIME_x64.dll"

    $out32 = "$BuildDir\HKStrokeIME_x86.dll"
    $args32 = $CommonFlags + $DllStaticFlags + $TsfSources + $extraSrc + @($DefFile, "-o", $out32) + $TsfLibs
    Invoke-Compile -Compiler $Clang32 -ArgsList $args32 -Label "HKStrokeIME_x86.dll"

    if (-not $SkipAudit) {
        Invoke-BinaryAudit -BinPath $out64 -CheckComExports $true
        Invoke-BinaryAudit -BinPath $out32 -CheckComExports $true
    }
}

if ($BuildUI -and (Test-Path "$Root\src\ui\settings_app.cpp")) {
    $uiOut = "$BuildDir\HKStrokeSettings.exe"
    $resObj = "$BuildDir\settings_res.o"
    $uiSources = @(
        "$Root\src\ui\settings_app.cpp",
        "$Root\src\config\config_manager.cpp"
    )
    if ((Test-Path "$Root\src\ui\settings.rc") -and (Test-Path $Windres64)) {
        Write-Host "[BUILD] settings_res.o" -ForegroundColor Cyan
        & $Windres64 -I "$Root\src\ui" "$Root\src\ui\settings.rc" -O coff -o $resObj
        if ($LASTEXITCODE -ne 0) { throw "windres failed for settings.rc ($LASTEXITCODE)" }
        $uiSources += $resObj
    }
    $uiArgs = $CommonFlags + $ExeStaticFlags + @("-municode", "-Wl,--subsystem,windows") + $uiSources + @("-o", $uiOut) + @(
        "-lole32", "-loleaut32", "-luuid", "-luser32", "-lgdi32", "-lcomctl32", "-lcomdlg32", "-lshell32", "-ldwmapi", "-lshlwapi", "-lwindowscodecs", "-ladvapi32"
    )
    Invoke-Compile -Compiler $Clang64 -ArgsList $uiArgs -Label "HKStrokeSettings.exe"
    if (-not $SkipAudit) {
        Invoke-BinaryAudit -BinPath $uiOut -CheckComExports $false
    }
}

if ($BuildUI -and (Test-Path "$Root\tests\test_ui_harness.cpp")) {
    $harnessOut = "$BuildDir\test_ui_harness.exe"
    $hSrc = @(
        "$Root\tests\test_ui_harness.cpp",
        "$Root\src\ui\candidate_window.cpp",
        "$Root\src\config\config_manager.cpp"
    )
    if (Test-Path "$Root\src\ui\mode_toast.cpp") {
        $hSrc += "$Root\src\ui\mode_toast.cpp"
    }
    $hArgs = $CommonFlags + $ExeStaticFlags + @("-municode") + $hSrc + @("-o", $harnessOut) + $TsfLibs
    Invoke-Compile -Compiler $Clang64 -ArgsList $hArgs -Label "test_ui_harness.exe"
}

if ($BuildTests) {
    $kpOut = "$BuildDir\test_key_processor.exe"
    $kpArgs = $CommonFlags + $ExeStaticFlags + @(
        "$Root\tests\test_key_processor.cpp",
        "$Root\src\tsf\key_processor.cpp",
        "-o", $kpOut
    )
    Invoke-Compile -Compiler $Clang64 -ArgsList $kpArgs -Label "test_key_processor.exe"
}

if ($BuildEngine -and (Test-Path "$Root\tests\test_engine.cpp") -and (Test-Path "$Root\src\engine\stroke_engine.cpp")) {
    $engOut = "$BuildDir\test_engine.exe"
    $engArgs = $CommonFlags + $ExeStaticFlags + @(
        "$Root\tests\test_engine.cpp",
        "$Root\src\engine\stroke_engine.cpp",
        "-o", $engOut
    )
    Invoke-Compile -Compiler $Clang64 -ArgsList $engArgs -Label "test_engine.exe"
}

Write-Host "[DONE] Build target '$Target' finished." -ForegroundColor Green
