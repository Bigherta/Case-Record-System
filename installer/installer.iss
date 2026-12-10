#define ProductName "卷宗数据库管理系统"
#ifndef AppVersion
  #error Pass /DAppVersion from the CMake build
#endif
#ifndef Payload
  #error Pass /DPayload pointing to the staged runtime
#endif

[Setup]
; v1 used the Chinese name as its AppId, admin privileges and the 32-bit
; uninstall registry view, even on x64. Keep all three for in-place upgrades.
AppId={#ProductName}
AppName={#ProductName}
AppVersion={#AppVersion}
VersionInfoVersion={#AppVersion}
AppPublisher=Bob Cyrene
DefaultDirName={commonpf}\CaseDataSystem
DefaultGroupName={#ProductName}
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=
UsePreviousAppDir=yes
; Do not inherit v1's uninstall instruction to delete local application data.
UninstallLogMode=overwrite
UninstallDisplayIcon={app}\server.exe
OutputBaseFilename=CaseDataSystemSetup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{group}\{#ProductName}"; Filename: "{app}\server.exe"; WorkingDir: "{app}"
Name: "{group}\打开本机网页"; Filename: "http://127.0.0.1:8081/"
Name: "{autodesktop}\{#ProductName}"; Filename: "{app}\server.exe"; WorkingDir: "{app}"; Tasks: desktopicon
