; FlexWarp Windows Installer (Inno Setup 6)
; Installs FlexWarp.vst3 to the standard system VST3 directory (scanned automatically by FL Studio)
; and optionally installs the Standalone desktop app.

#define AppName "FlexWarp"
#define AppVersion "1.0.1"
#define AppPublisher "FlexWarp Audio"

[Setup]
AppId={{8E9B7D12-4F5A-4B29-A9C3-71D0E48F5512}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher={#AppPublisher}
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=admin
OutputDir=..\dist
OutputBaseFilename=FlexWarp-{#AppVersion}-Windows-Setup

[Types]
Name: "full"; Description: "Full installation (VST3 Plugin + Standalone App)"
Name: "vst3only"; Description: "VST3 Plugin only (FL Studio / DAWs)"
Name: "custom"; Description: "Custom installation"; Flags: iscustom

[Components]
Name: "vst3"; Description: "FlexWarp VST3 Plugin (64-bit -> Common Files\VST3)"; Types: full vst3only custom; Flags: fixed
Name: "standalone"; Description: "FlexWarp Standalone App"; Types: full custom

[Files]
; Standard Windows 64-bit VST3 location: C:\Program Files\Common Files\VST3\FlexWarp.vst3
Source: "..\build\FlexWarp_artefacts\Release\VST3\FlexWarp.vst3\*"; DestDir: "{commoncf64}\VST3\FlexWarp.vst3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs
; Standalone executable
Source: "..\build\FlexWarp_artefacts\Release\Standalone\FlexWarp.exe"; DestDir: "{app}"; Components: standalone; Flags: ignoreversion

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\FlexWarp.exe"; Components: standalone
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\FlexWarp.exe"; Components: standalone; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Create a Desktop shortcut for the Standalone App"; GroupDescription: "Additional shortcuts:"; Components: standalone; Flags: unchecked

[Messages]
FinishedLabel=Setup has finished installing [name] on your computer.%n%nIn FL Studio: open Options -> Manage Plugins -> Find installed plugins to see FlexWarp in your Effects list!
