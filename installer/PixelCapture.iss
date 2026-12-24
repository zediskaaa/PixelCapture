; Built by scripts\package.ps1, which fills dist\PixelCapture first.
#ifndef AppVersion
  #define AppVersion "1.3.1"
#endif
#define OldCamera "{{6E2B0B53-3C0E-4B0E-9F0B-5C7A3D1E8A41}"
#define VideoDevices "{{860BB310-5D01-11D0-BD3B-00A0C911CE86}"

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
; The virtual camera of versions 1.1 and 1.2
Type: filesandordirs; Name: "{app}\camera"

[Registry]
; The same: programs would still list the camera.
Root: HKA; Subkey: "Software\Classes\CLSID\{#OldCamera}"; ValueType: none; Flags: deletekey dontcreatekey
Root: HKA; Subkey: "Software\Classes\WOW6432Node\CLSID\{#OldCamera}"; ValueType: none; Flags: deletekey dontcreatekey
Root: HKA; Subkey: "Software\Classes\CLSID\{#VideoDevices}\Instance\{#OldCamera}"; ValueType: none; Flags: deletekey dontcreatekey
Root: HKA; Subkey: "Software\Classes\WOW6432Node\CLSID\{#VideoDevices}\Instance\{#OldCamera}"; ValueType: none; Flags: deletekey dontcreatekey

[Files]
Source: "..\dist\PixelCapture\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\PixelCapture"; Filename: "{app}\PixelCapture.exe"
Name: "{autodesktop}\PixelCapture"; Filename: "{app}\PixelCapture.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\PixelCapture.exe"; Description: "{cm:LaunchProgram,PixelCapture}"; Flags: nowait postinstall skipifsilent
