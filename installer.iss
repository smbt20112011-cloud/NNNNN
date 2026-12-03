#define MyAppName "NNNNN SRT Caller"
#ifndef MyAppVersion
  #define MyAppVersion "0.1.0"
#endif

[Setup]
AppId={{550e8400-e29b-41d4-a716-446655440000}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher=NNNNN
DefaultDirName={autopf}\obs-studio
DefaultGroupName=OBS Studio
DisableProgramGroupPage=yes
OutputDir=release
OutputBaseFilename=NNNNN-Setup
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
PrivilegesRequired=admin
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName={#MyAppName}

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "release\installer-payload\NNNNN\bin\64bit\NNNNN.dll"; DestDir: "{app}\obs-plugins\64bit"; Flags: ignoreversion
Source: "release\installer-payload\NNNNN\data\locale\en-US.ini"; DestDir: "{app}\data\obs-plugins\NNNNN\locale"; Flags: ignoreversion

[Code]
function InitializeSetup(): Boolean;
begin
  Result := True;
  if not FileExists(ExpandConstant('{app}\bin\64bit\obs64.exe')) then
    MsgBox('OBS Studio was not found in the selected folder. Choose your OBS Studio installation folder to continue.', mbInformation, MB_OK);
end;
