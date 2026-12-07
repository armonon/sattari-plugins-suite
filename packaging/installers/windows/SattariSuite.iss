; =============================================================================
;  Sattari Audio Suite - Windows x64 installer (Inno Setup 6)
; -----------------------------------------------------------------------------
;  Do not compile this file by hand against a build tree. It packages a staged,
;  hash-verified qualified candidate produced by:
;
;     python scripts/build_installers.py stage-windows --archive <qualified.zip> --out <stage>
;     python scripts/build_installers.py compile-windows --stage <stage> --output <dir>
;
;  The stage step writes products.iss (version defines and one Start menu entry
;  per standalone app) next to the payload. Defines expected on the command line:
;     StageDir   absolute path of the extracted candidate (contains VST3\, Standalone\)
;     OutputDir  where Sattari-Audio-<version>-windows-x64-setup.exe is written
;     VcRedist   optional path to Microsoft's vc_redist.x64.exe to embed
;
;  The installer touches only the files it installs. User presets and settings
;  under %APPDATA% / Documents are never removed by uninstall.
; =============================================================================

#ifndef StageDir
  #error StageDir must be defined (/DStageDir=...)
#endif
#ifndef OutputDir
  #define OutputDir "."
#endif

#include AddBackslash(StageDir) + "products.iss"

[Setup]
; Keep AppId stable forever: Windows uses it to recognise upgrades/uninstall.
AppId={{B2525322-7F5F-4172-A2DB-8747F814EAA2}
AppName=Sattari Audio Suite
AppVersion={#SuiteVersion}
AppVerName=Sattari Audio Suite {#SuiteVersion}
VersionInfoVersion={#SuiteNumericVersion}
AppPublisher=Sattari Audio
AppPublisherURL={#SourceUrl}
AppSupportURL={#SourceUrl}
AppUpdatesURL={#SourceUrl}
DefaultDirName={autopf}\Sattari Audio
DefaultGroupName=Sattari Audio
DisableProgramGroupPage=yes
; The standard VST3 folder (C:\Program Files\Common Files\VST3) needs admin rights.
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir={#OutputDir}
OutputBaseFilename=Sattari-Audio-{#SuiteVersion}-windows-x64-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=Sattari Audio Suite
CloseApplications=yes
RestartApplications=no
SetupLogging=yes

[Types]
Name: "full"; Description: "Plug-ins and standalone apps"
Name: "plugins"; Description: "VST3 plug-ins only"
Name: "custom"; Description: "Custom"; Flags: iscustom

[Components]
Name: "vst3"; Description: "VST3 plug-ins (C:\Program Files\Common Files\VST3)"; Types: full plugins custom; Flags: fixed
Name: "standalone"; Description: "Standalone apps"; Types: full

[Files]
; VST3 bundles, including Auto Pitch's embedded ONNX Runtime DLLs.
Source: "{#StageDir}\VST3\*"; DestDir: "{commoncf64}\VST3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs
; Standalone executables plus the runtime DLLs the qualifier placed beside them.
Source: "{#StageDir}\Standalone\*"; DestDir: "{app}"; Components: standalone; Flags: ignoreversion recursesubdirs createallsubdirs
; Licenses, third-party notices and the exact source reference for this build.
Source: "{#StageDir}\LICENSE"; DestDir: "{app}\Legal"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "{#StageDir}\LICENSING.md"; DestDir: "{app}\Legal"; Flags: ignoreversion
Source: "{#StageDir}\SOURCE.txt"; DestDir: "{app}\Legal"; Flags: ignoreversion
Source: "{#StageDir}\manifest.json"; DestDir: "{app}\Legal"; Flags: ignoreversion
Source: "{#StageDir}\Notices\*"; DestDir: "{app}\Legal\Notices"; Flags: ignoreversion recursesubdirs createallsubdirs
#ifdef VcRedist
Source: "{#VcRedist}"; DestDir: "{tmp}"; DestName: "vc_redist.x64.exe"; Flags: deleteafterinstall
#endif

[Icons]
#include AddBackslash(StageDir) + "icons.iss"
Name: "{group}\Licenses and source code"; Filename: "{app}\Legal"
Name: "{group}\Uninstall Sattari Audio Suite"; Filename: "{uninstallexe}"

[Run]
; Always hand off to Microsoft's redistributable: it is a no-op (exit 1638) when
; the same or a newer runtime is already present, and repairs an older one.
#ifdef VcRedist
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "Installing the Microsoft Visual C++ runtime..."; Flags: waituntilterminated
#endif
