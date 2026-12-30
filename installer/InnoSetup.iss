; ===========================================================================
; I Am Deaf - Inno Setup script (vendor: Cannabit).
;
; Builds the shareable Windows installer (setup.exe) for the "I Am Deaf"
; VST3 plugin. The dist folder must contain the built "I Am Deaf.vst3"
; bundle. From version 2.13 the plugin links the Visual C++ runtime
; statically (see CMakeLists.txt), so no redistributable is packaged or
; installed; a bundle built from an earlier version still needs it and must
; not be packaged with this script.
;
; Compile (Inno Setup 6.3 or later, from the repo root):
;
;   ISCC /DMyDist="<absolute path to dist\I Am Deaf v2.13>" installer\InnoSetup.iss
;
; Without /DMyDist the default (relative) path below is used; it follows
; MyAppVersion, which /DMyAppVersion=<x.y> overrides in the same way.
; ===========================================================================

#define MyAppName      "I Am Deaf"
#define MyAppPublisher "Cannabit"

; Defaults: a value passed with /D on the ISCC command line is kept.
#ifndef MyAppVersion
#define MyAppVersion   "2.13"
#endif

#ifndef MyDist
#define MyDist         "..\dist\I Am Deaf v" + MyAppVersion
#endif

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
; ignoreversion: these files are private to the plugin, so an upgrade always
; replaces them instead of comparing version resources with the installed copy.
Source: "{#MyDist}\I Am Deaf.vst3\*"; DestDir: "{app}"; \
    Flags: ignoreversion recursesubdirs createallsubdirs
