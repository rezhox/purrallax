#ifndef AppVersion
  #define AppVersion "0.2.0"
#endif

[Setup]
AppId={{8E5F8A2A-6A7B-4D7E-9A51-4F7C1E902B11}
AppName=Purrallax
AppVersion={#AppVersion}
AppPublisher=rezhox
AppPublisherURL=https://github.com/rezhox/purrallax
AppSupportURL=https://github.com/rezhox/purrallax/issues
DefaultDirName={autopf}\Purrallax
DefaultGroupName=Purrallax
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\..\dist
OutputBaseFilename=purrallax-{#AppVersion}-windows-setup
SetupIconFile=..\..\assets\icon.ico
UninstallDisplayIcon={app}\icon.ico
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
DisableProgramGroupPage=yes

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Additional icons:"; Flags: unchecked

[Files]
Source: "..\..\dist\windows-x86_64\purrallax-win.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\dist\windows-x86_64\purrallax-studio.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\dist\windows-x86_64\purrallax_core.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\dist\windows-x86_64\purrallax_tap.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "..\..\dist\windows-x86_64\purrallax_core.h"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\dist\windows-x86_64\skins\*"; DestDir: "{app}\skins"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\..\assets\icon.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\Purrallax"; Filename: "{app}\purrallax-win.exe"; IconFilename: "{app}\icon.ico"
Name: "{autodesktop}\Purrallax"; Filename: "{app}\purrallax-win.exe"; IconFilename: "{app}\icon.ico"; Tasks: desktopicon

[Run]
Filename: "{app}\purrallax-win.exe"; Description: "Launch Purrallax live wallpaper"; Flags: nowait postinstall skipifsilent
