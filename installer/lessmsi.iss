; Inno Setup script for LessMSI 3.3.0 (Native C/C++ Edition)
; Zero .NET Framework requirement! Runs natively on Windows 7/8/10/11 (x64/x86/ARM64).
; Build:  iscc installer/lessmsi.iss

#ifndef AppVersion
  #define AppVersion   "3.3.0"
#endif
#define AppName        "LessMSI"
#define AppPublisher   "LessMSI Project"
#define AppUrl         "https://github.com/testednation/lessmsi"
#define GuiExe         "lessmsi-gui.exe"
#define CliExe         "lessmsi.exe"
#define ExecExe        "lessmsi-exec.exe"
#define NseDll         "lessmsi-nse.dll"
#define NseClsid       "{{8D9E2A64-5B1F-4C77-9E3A-1F4C0B7A2D15}"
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
Name: "explorercontextmenu"; Description: "Add Extract, Open GUI, Direct Install, and ""Browse as Folder"" (Shell Namespace) to .msi/.msm/.msp right-click menus"; GroupDescription: "Windows Explorer integration:"
Name: "nsedefaulthandler"; Description: "Allow browsing .msi/.msm/.msp directly as virtual folders in Windows Explorer"; GroupDescription: "Windows Explorer integration:"; Flags: unchecked
Name: "msidirecthandler"; Description: "Replace default .msi double-click Install/Uninstall with LessMSI Direct Installer (bypass msiserver)"; GroupDescription: "Windows Explorer integration:"; Flags: unchecked

[Files]
Source: "{#StagingDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#GuiExe}"
Name: "{group}\{#AppName} (command line)"; Filename: "{app}\{#CliExe}"
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#GuiExe}"; Tasks: desktopicon

[Registry]
; Shell Namespace Extension COM CLSID (uses HKA so per-user installs need zero elevation - fixes #214)
Root: HKA; Subkey: "Software\Classes\CLSID\{#NseClsid}"; ValueType: string; ValueName: ""; \
    ValueData: "LessMSI Virtual Package Folder"; Flags: uninsdeletekey; Tasks: explorercontextmenu or nsedefaulthandler
Root: HKA; Subkey: "Software\Classes\CLSID\{#NseClsid}\InprocServer32"; ValueType: string; ValueName: ""; \
    ValueData: "{app}\{#NseDll}"; Flags: uninsdeletekey; Tasks: explorercontextmenu or nsedefaulthandler
Root: HKA; Subkey: "Software\Classes\CLSID\{#NseClsid}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; \
    ValueData: "Apartment"; Tasks: explorercontextmenu or nsedefaulthandler
Root: HKA; Subkey: "Software\Classes\CLSID\{#NseClsid}\DefaultIcon"; ValueType: string; ValueName: ""; \
    ValueData: "{app}\{#GuiExe},0"; Flags: uninsdeletekey; Tasks: explorercontextmenu or nsedefaulthandler
Root: HKA; Subkey: "Software\Classes\CLSID\{#NseClsid}\ShellFolder"; ValueType: dword; ValueName: "Attributes"; \
    ValueData: "$A8000001"; Flags: uninsdeletekey; Tasks: explorercontextmenu or nsedefaulthandler
Root: HKA; Subkey: "Software\Classes\CLSID\{#NseClsid}\Implemented Categories\{{00021490-0000-0000-C000-000000000046}"; \
    ValueType: string; ValueName: ""; ValueData: ""; Flags: uninsdeletekey; Tasks: explorercontextmenu or nsedefaulthandler

; Optional direct Explorer folder association for .msi / .msm / .msp
Root: HKA; Subkey: "Software\Classes\Msi.Package\CLSID"; ValueType: string; ValueName: ""; \
    ValueData: "{#NseClsid}"; Flags: uninsdeletekey; Tasks: nsedefaulthandler
Root: HKA; Subkey: "Software\Classes\.msm\CLSID"; ValueType: string; ValueName: ""; \
    ValueData: "{#NseClsid}"; Flags: uninsdeletekey; Tasks: nsedefaulthandler
Root: HKA; Subkey: "Software\Classes\.msp\CLSID"; ValueType: string; ValueName: ""; \
    ValueData: "{#NseClsid}"; Flags: uninsdeletekey; Tasks: nsedefaulthandler

; Right-click context menus (.msi, .msm, .msp)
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

Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIBrowse"; ValueType: string; ValueName: ""; \
    ValueData: "Browse as &Folder (LessMSI)"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIBrowse"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\LessMSIBrowse\command"; ValueType: string; \
    ValueName: ""; ValueData: "rundll32.exe ""{app}\{#NseDll}"",BrowsePackageW ""%1"""; \
    Flags: uninsdeletekey; Tasks: explorercontextmenu

Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIBrowse"; ValueType: string; ValueName: ""; \
    ValueData: "Browse as &Folder (LessMSI)"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIBrowse"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIBrowse\command"; ValueType: string; \
    ValueName: ""; ValueData: "rundll32.exe ""{app}\{#NseDll}"",BrowsePackageW ""%1"""; \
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

Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIBrowse"; ValueType: string; ValueName: ""; \
    ValueData: "Browse as &Folder (LessMSI)"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIBrowse"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIBrowse\command"; ValueType: string; \
    ValueName: ""; ValueData: "rundll32.exe ""{app}\{#NseDll}"",BrowsePackageW ""%1"""; \
    Flags: uninsdeletekey; Tasks: explorercontextmenu

Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIOpen"; ValueType: string; ValueName: ""; \
    ValueData: "Open with LessMSI &GUI"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIOpen"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\.msm\shell\LessMSIOpen\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#GuiExe}"" ""%1"""; Flags: uninsdeletekey; Tasks: explorercontextmenu

Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIDirectInstall"; ValueType: string; ValueName: ""; \
    ValueData: "Direct &Install with LessMSI (No msiserver)"; Flags: uninsdeletekey; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIDirectInstall"; ValueType: string; ValueName: "Icon"; \
    ValueData: "{app}\{#GuiExe},0"; Tasks: explorercontextmenu
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.msi\shell\LessMSIDirectInstall\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#ExecExe}"" /i ""%1"""; Flags: uninsdeletekey; Tasks: explorercontextmenu

; Optional full takeover of .msi double-click Install/Uninstall (cleanly undone on uninstall)
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\open"; ValueType: string; ValueName: ""; \
    ValueData: "&Install (LessMSI Direct)"; Flags: uninsdeletekey; Tasks: msidirecthandler
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\open\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#ExecExe}"" /i ""%1"""; Flags: uninsdeletekey; Tasks: msidirecthandler
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\install"; ValueType: string; ValueName: ""; \
    ValueData: "&Install (LessMSI Direct)"; Flags: uninsdeletekey; Tasks: msidirecthandler
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\install\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#ExecExe}"" /i ""%1"""; Flags: uninsdeletekey; Tasks: msidirecthandler
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\uninstall"; ValueType: string; ValueName: ""; \
    ValueData: "&Uninstall (LessMSI Direct)"; Flags: uninsdeletekey; Tasks: msidirecthandler
Root: HKA; Subkey: "Software\Classes\Msi.Package\shell\uninstall\command"; ValueType: string; \
    ValueName: ""; ValueData: """{app}\{#ExecExe}"" /x ""%1"""; Flags: uninsdeletekey; Tasks: msidirecthandler

[Run]
Filename: "{app}\{#GuiExe}"; Description: "{cm:LaunchProgram,{#StringChange(AppName, '&', '&&')}}"; \
    Flags: nowait postinstall skipifsilent
