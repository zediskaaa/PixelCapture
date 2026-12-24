; Built by scripts\package.ps1, which fills dist\PixelCapture first.
#ifndef AppVersion
  #define AppVersion "1.1.1"
#endif

[Setup]
AppId={{B3E1C1F0-6E0B-4C53-9C0D-7A54C2B7D6F1}
AppName=PixelCapture
AppVersion={#AppVersion}
AppVerName=PixelCapture {#AppVersion}
AppPublisher=PixelCapture contributors
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\PixelCapture
DefaultGroupName=PixelCapture
DisableProgramGroupPage=yes
; Installs for the current user without administrator rights; the user may choose "all users".
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.18362
LicenseFile=..\LICENSE
OutputDir=..\dist
OutputBaseFilename=PixelCapture-{#AppVersion}-setup
SetupIconFile=..\resources\pixelcapture.ico
UninstallDisplayIcon={app}\PixelCapture.exe
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; The application holds this mutex while it runs, so Setup asks to close it first.
AppMutex=Local\PixelCapture-5B7C2C1E
CloseApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[InstallDelete]
Type: files; Name: "{app}\*.dll"

[Files]
Source: "..\dist\PixelCapture\*"; DestDir: "{app}"; Excludes: "\camera\*"; Flags: ignoreversion recursesubdirs createallsubdirs
; Browsers may have these loaded. They are only replaced when their own version changes.
Source: "..\dist\PixelCapture\camera\*"; DestDir: "{app}\camera"; Flags: uninsrestartdelete

[Icons]
Name: "{autoprograms}\PixelCapture"; Filename: "{app}\PixelCapture.exe"
Name: "{autodesktop}\PixelCapture"; Filename: "{app}\PixelCapture.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\PixelCapture.exe"; Parameters: "--install-camera"; StatusMsg: "Setting up the virtual camera..."; Flags: runhidden
Filename: "{app}\PixelCapture.exe"; Description: "{cm:LaunchProgram,PixelCapture}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{app}\PixelCapture.exe"; Parameters: "--remove-camera"; Flags: runhidden; RunOnceId: "RemoveCamera"
