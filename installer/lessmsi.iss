; Inno Setup script for LessMSI 3.1.0 (Native C/C++ Edition)
; Zero .NET Framework requirement! Runs natively on Windows 7/8/10/11 (x64/x86/ARM64).
; Build:  iscc installer/lessmsi.iss

#ifndef AppVersion
  #define AppVersion   "3.1.0"
#endif
#define AppName        "LessMSI"
#define AppPublisher   "LessMSI Project"
#define AppUrl         "https://github.com/testednation/lessmsi"
#define GuiExe         "lessmsi-gui.exe"
#define CliExe         "lessmsi.exe"
#define StagingDir     "..\dist\staging"

[Setup]
AppId={{8D9E2A64-5B1F-4C77-9E3A-1F4C0B7A2D15}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppUrl}
AppSupportURL={#AppUrl}/issues
AppUpdatesURL={#AppUrl}/releases
VersionInfoVersion={#AppVersion}
VersionInfoDescription={#AppName} Native C/C++ Setup
VersionInfoProductName={#AppName}
VersionInfoProductVersion={#AppVersion}
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
LicenseFile=..\LICENSE
OutputDir=..\dist
OutputBaseFilename=lessmsi-{#AppVersion}-setup
SetupIconFile=..\resources\LessmsiIcon.ico
UninstallDisplayIcon={app}\{#GuiExe}
UninstallDisplayName={#AppName} {#AppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x86compatible x64compatible arm64
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=6.1sp1
AllowNoIcons=yes
AppMutex=LessMSI.Setup.Mutex

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "explorercontextmenu"; Description: "Add ""Extract with LessMSI"" to the right-click menu of .msi and .msm files"; GroupDescription: "Windows Explorer integration:"

[Files]
Source: "{#StagingDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#GuiExe}"
Name: "{group}\{#AppName} (command line)"; Filename: "{app}\{#CliExe}"
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#GuiExe}"; Tasks: desktopicon

[Registry]
; Uses HKA (HKLM for admin installs, HKCU for per-user installs — fixes #214 on Windows 11!)
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIExtract"; ValueType: string; ValueName: ""; \
    ValueData: "Extract with &LessMSI"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIExtract"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIExtract\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#CliExe}"" x ""%1"" ""%1_extracted\\"""; \
    Flags: uninsdeletekey; Tasks: explorercontextmenu

Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIExtract"; ValueType: string; ValueName: ""; \
    ValueData: "Extract with &LessMSI"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIExtract"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIExtract\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#CliExe}"" x ""%1"" ""%1_extracted\\"""; \
    Flags: uninsdeletekey; Tasks: explorercontextmenu

Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIOpen"; ValueType: string; ValueName: ""; \
    ValueData: "Open with LessMSI &GUI"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIOpen"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIOpen\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#GuiExe}"" ""%1"""; Flags: uninsdeletekey; Tasks: explorercontextmenu

Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIExtract"; ValueType: string; ValueName: ""; \
    ValueData: "Extract with &LessMSI"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIExtract"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIExtract\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#CliExe}"" x ""%1"" ""%1_extracted\\"""; \
    Flags: uninsdeletekey; Tasks: explorercontextmenu

Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIOpen"; ValueType: string; ValueName: ""; \
    ValueData: "Open with LessMSI &GUI"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIOpen"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIOpen\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#GuiExe}"" ""%1"""; Flags: uninsdeletekey; Tasks: explorercontextmenu

[Run]
Filename: "{app}\{#GuiExe}"; Description: "{cm:LaunchProgram,{#StringChange(AppName, '&', '&&')}}"; \
    Flags: nowait postinstall skipifsilent
