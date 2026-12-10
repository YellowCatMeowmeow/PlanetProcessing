#ifndef ReleaseVersion
  #error Supply the CMake project version as /DReleaseVersion=x.y.z.
#endif
#ifndef ReleaseDir
  #error Supply the deployed directory as /DReleaseDir=path.
#endif

[Setup]
AppId={{4E23E195-06B3-49A2-81B1-4576CA5E83A5}
AppName=PlanetProcessing
AppVersion={#ReleaseVersion}
VersionInfoVersion={#ReleaseVersion}
AppPublisher=YellowCatMeowmeow
AppPublisherURL=https://github.com/YellowCatMeowmeow/PlanetProcessing
DefaultDirName={localappdata}\Programs\PlanetProcessing
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\PlanetProcessing.exe
LicenseFile={#ReleaseDir}\LICENSE
OutputBaseFilename=PlanetProcessing-{#ReleaseVersion}-windows-x64-setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Files]
Source: "{#ReleaseDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\PlanetProcessing"; Filename: "{app}\PlanetProcessing.exe"; WorkingDir: "{app}"

[Run]
Filename: "{app}\PlanetProcessing.exe"; Description: "{cm:LaunchProgram,PlanetProcessing}"; Flags: nowait postinstall skipifsilent
