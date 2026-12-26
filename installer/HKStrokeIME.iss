; HKStrokeIME Inno Setup 6 Script
; Compile with: ISCC.exe installer\HKStrokeIME.iss

[Setup]
AppName=HKStrokeIME
AppVersion=1.0.0
AppPublisher=HKStrokeIME Contributors
DefaultDirName={autopf}\HKStrokeIME
DefaultGroupName=HKStrokeIME
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
OutputDir=..\dist
OutputBaseFilename=HKStrokeIME-Setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
LicenseFile=..\LICENSE
UninstallDisplayIcon={app}\HKStrokeSettings.exe
CloseApplications=yes

[Files]
Source: "..\build\HKStrokeIME_x64.dll"; DestDir: "{app}"; DestName: "HKStrokeIME_x64.dll"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "..\build\HKStrokeIME_x86.dll"; DestDir: "{app}"; DestName: "HKStrokeIME_x86.dll"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "..\build\HKStrokeSettings.exe"; DestDir: "{app}"; DestName: "HKStrokeSettings.exe"; Flags: ignoreversion
Source: "..\dict\hk_stroke.bin"; DestDir: "{app}\dict"; Flags: ignoreversion
Source: "..\portable_data\settings.json"; DestDir: "{app}\portable_data"; Flags: onlyifdoesntexist uninsneveruninstall
Source: "..\portable_data\user_dict.template.json"; DestDir: "{app}\portable_data"; DestName: "user_dict.json"; Flags: onlyifdoesntexist uninsneveruninstall
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\HKStrokeIME Settings"; Filename: "{app}\HKStrokeSettings.exe"; WorkingDir: "{app}"; Comment: "HKStrokeIME Settings"

[Run]
Filename: "{sys}\icacls.exe"; Parameters: """{app}"" /grant ""*S-1-15-2-1:(OI)(CI)RX"" /T /Q"; Flags: runhidden waituntilterminated
Filename: "{sys}\icacls.exe"; Parameters: """{app}\portable_data"" /grant ""*S-1-15-2-1:(OI)(CI)M"" /T /Q"; Flags: runhidden waituntilterminated
Filename: "{sys}\icacls.exe"; Parameters: """{app}\portable_data"" /grant ""BUILTIN\Users:(OI)(CI)M"" /T /Q"; Flags: runhidden waituntilterminated
Filename: "{sys}\regsvr32.exe"; Parameters: "/s ""{app}\HKStrokeIME_x64.dll"""; Flags: runhidden waituntilterminated
Filename: "{syswow64}\regsvr32.exe"; Parameters: "/s ""{app}\HKStrokeIME_x86.dll"""; Check: FileExists(ExpandConstant('{syswow64}\regsvr32.exe')); Flags: runhidden waituntilterminated

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM HKStrokeSettings.exe"; RunOnceId: "KillHKStrokeSettings"; Flags: runhidden waituntilterminated
Filename: "{sys}\regsvr32.exe"; Parameters: "/u /s ""{app}\HKStrokeIME_x64.dll"""; RunOnceId: "UnregHKStrokeX64"; Flags: runhidden waituntilterminated
Filename: "{syswow64}\regsvr32.exe"; Parameters: "/u /s ""{app}\HKStrokeIME_x86.dll"""; RunOnceId: "UnregHKStrokeX86"; Check: FileExists(ExpandConstant('{syswow64}\regsvr32.exe')); Flags: runhidden waituntilterminated
