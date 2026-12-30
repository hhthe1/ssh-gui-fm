#ifndef AppVersion
  #define AppVersion "0.2.0"
#endif
#ifndef DistDir
  #define DistDir "..\..\dist"
#endif
#ifndef OutDir
  #define OutDir "..\..\dist-installer"
#endif

[Setup]
AppId={{8D7C3E4A-2B9F-4C61-9A5E-1F3B7D8C9E21}
AppName=SSH GUI FM
AppVersion={#AppVersion}
AppPublisher=hhthe1
AppPublisherURL=https://github.com/hhthe1/ssh-gui-fm
AppSupportURL=https://github.com/hhthe1/ssh-gui-fm/issues
AppUpdatesURL=https://github.com/hhthe1/ssh-gui-fm/releases
DefaultDirName={autopf}\ssh-gui-fm
DefaultGroupName=SSH GUI FM
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
LicenseFile=..\..\LICENSE
OutputDir={#OutDir}
OutputBaseFilename=ssh-gui-fm-v{#AppVersion}-win64-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
PrivilegesRequiredOverridesAllowed=dialog
UninstallDisplayIcon={app}\ssh-gui-fm.exe
CloseApplications=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
#ifdef HasZhCn
Name: "chinesesimplified"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
#endif

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#DistDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\SSH GUI FM"; Filename: "{app}\ssh-gui-fm.exe"; WorkingDir: "{app}"
Name: "{group}\{cm:UninstallProgram,SSH GUI FM}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\SSH GUI FM"; Filename: "{app}\ssh-gui-fm.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\ssh-gui-fm.exe"; Description: "{cm:LaunchProgram,SSH GUI FM}"; Flags: nowait postinstall skipifsilent
