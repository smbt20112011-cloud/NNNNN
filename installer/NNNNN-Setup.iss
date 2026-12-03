[Setup]
AppName=NNNNN SRT Caller
AppVersion=0.1.0
AppPublisher=NNNNN
DefaultDirName={autopf}\obs-studio
DisableDirPage=no
DefaultGroupName=NNNNN SRT Caller
OutputDir=..\dist
OutputBaseFilename=NNNNN-Setup
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

[Files]
Source: "..\build_x64\Release\NNNNN.dll"; DestDir: "{app}\obs-plugins\64bit"; Flags: ignoreversion skipifsourcedoesntexist
Source: "..\build_x64\RelWithDebInfo\NNNNN.dll"; DestDir: "{app}\obs-plugins\64bit"; Flags: ignoreversion skipifsourcedoesntexist
Source: "..\build_x64\MinSizeRel\NNNNN.dll"; DestDir: "{app}\obs-plugins\64bit"; Flags: ignoreversion skipifsourcedoesntexist

[Icons]
Name: "{group}\Uninstall NNNNN SRT Caller"; Filename: "{uninstallexe}"
