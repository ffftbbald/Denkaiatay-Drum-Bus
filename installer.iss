[Setup]
AppName=Denkaiatay Drum Bus
AppVersion=0.1.0
DefaultDirName={autopf}\Denkaiatay Drum Bus
OutputDir=out
OutputBaseFilename=Denkaiatay-Drum-Bus-Windows
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
[Files]
Source: "build\Denkaiatay_artefacts\Release\VST3\Denkaiatay Drum Bus.vst3\*"; DestDir: "{commoncf64}\VST3\Denkaiatay Drum Bus.vst3"; Flags: recursesubdirs
Source: "build\Denkaiatay_artefacts\Release\Standalone\Denkaiatay Drum Bus.exe"; DestDir: "{app}"
[Icons]
Name: "{autoprograms}\Denkaiatay Drum Bus"; Filename: "{app}\Denkaiatay Drum Bus.exe"
