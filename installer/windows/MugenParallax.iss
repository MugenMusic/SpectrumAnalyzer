; Inno Setup script - Mugen Parallax (VST3, Windows)
; The version and the folder with the built plugin come from the command line (see build.yml):
;   ISCC /DAppVersion=0.9.23 /DVstDir=C:\...\build\SpectrumAnalyzer_artefacts\Release\VST3 MugenParallax.iss

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef VstDir
  #define VstDir "..\..\build\SpectrumAnalyzer_artefacts\Release\VST3"
#endif

[Setup]
AppId={{7B1E5C42-3D9A-4F6B-8A21-5C0D9E7F4A13}
AppName=Mugen Parallax
AppVersion={#AppVersion}
AppPublisher=Mugen
DefaultDirName={commonpf64}\Mugen\Mugen Parallax
DefaultGroupName=Mugen
DisableProgramGroupPage=yes
DisableDirPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\..\dist
OutputBaseFilename=MugenParallax-{#AppVersion}-Windows-Setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
InfoBeforeFile=..\..\docs\README.txt
UninstallDisplayName=Mugen Parallax (VST3)

[Files]
; the plugin goes to the standard VST3 folder, where every DAW looks for it
Source: "{#VstDir}\Mugen Parallax.vst3\*"; DestDir: "{commoncf64}\VST3\Mugen Parallax.vst3"; Flags: ignoreversion recursesubdirs createallsubdirs
; manuals
Source: "..\..\docs\Manual_EN.pdf"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\docs\Manual_PT.pdf"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\docs\README.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\Mugen Parallax - Manual (English)"; Filename: "{app}\Manual_EN.pdf"
Name: "{group}\Mugen Parallax - Manual (Portugues)"; Filename: "{app}\Manual_PT.pdf"
Name: "{group}\Uninstall Mugen Parallax"; Filename: "{uninstallexe}"

[Run]
Filename: "{app}\Manual_EN.pdf"; Description: "Open the manual"; Flags: postinstall shellexec skipifsilent unchecked
