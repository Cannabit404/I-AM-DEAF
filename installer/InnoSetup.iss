; ===========================================================================
; I Am Deaf - Inno Setup script (vendor: Cannabit).
;
; Builds the shareable Windows installer (setup.exe) for the "I Am Deaf"
; VST3 plugin. The dist folder must contain the built "I Am Deaf.vst3"
; bundle and vc_redist.x64.exe; the runtime is only extracted and run on
; machines that lack the Visual C++ runtime.
;
; Compile (Inno Setup 6, from the repo root):
;
;   ISCC /DMyDist="<absolute path to dist\I Am Deaf v2.12>" installer\InnoSetup.iss
;
; Without /DMyDist the default (relative) path below is used.
; ===========================================================================

#define MyAppName      "I Am Deaf"
#define MyAppVersion   "2.12"
#define MyAppPublisher "Cannabit"
#define MyDist         "..\dist\I Am Deaf v2.12"

[Setup]
; Stable AppId across versions, so future installers upgrade in place
; instead of creating a second entry in Add/Remove Programs.
AppId={{FF53D438-B46B-48CE-9219-1A1E6D4EA4FB}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL=https://github.com/Cannabit404/I-AM-DEAF
VersionInfoCompany={#MyAppPublisher}
VersionInfoDescription={#MyAppName} VST3 sidechain ducker
VersionInfoVersion={#MyAppVersion}

; VST3 bundles live in the system directory; hosts scan it automatically.
DefaultDirName={commoncf}\VST3\{#MyAppName}.vst3
DisableDirPage=yes
DisableProgramGroupPage=yes

PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

OutputDir={#MyDist}
OutputBaseFilename=I-Am-Deaf-{#MyAppVersion}-setup
Compression=lzma2/max
SolidCompression=yes

UninstallDisplayName={#MyAppName} {#MyAppVersion} ({#MyAppPublisher})
WizardStyle=modern

[Files]
; The VST3 bundle: contents go straight into {app} (the bundle folder).
Source: "{#MyDist}\I Am Deaf.vst3\*"; DestDir: "{app}"; \
    Flags: recursesubdirs createallsubdirs

; Visual C++ runtime: only packed and extracted when the machine needs it.
Source: "{#MyDist}\vc_redist.x64.exe"; DestDir: "{tmp}"; \
    Flags: deleteafterinstall; Check: NeedsVCRedist

[Run]
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; \
    Check: NeedsVCRedist; StatusMsg: "Installing the Microsoft Visual C++ runtime..."; \
    Flags: waituntilterminated

[Code]
function NeedsVCRedist: Boolean;
begin
  Result := not FileExists(ExpandConstant('{sys}') + '\vcruntime140.dll');
end;