; Inno Setup script for Sonora (Windows) — the analogue of the macOS .pkg.
;
; Compiled by scripts/win/build_installer.ps1, which passes:
;   /DAppVersion=<x.y.z>   /DStageDir=<assembled payload dir>   /DOutputDir=<dist>
;
; Per-user install (no admin / no UAC), mirroring the project's free/unsigned,
; low-friction philosophy. Files land in {localappdata}\Programs\Sonora; the
; post-install [Run] step lays the backend + resources into %APPDATA%\Sonora, builds
; the Python venv from the bundled CPython 3.12, and downloads instrument content.
;
; Unsigned: Windows SmartScreen will warn on first run ("Windows protected your PC" ->
; More info -> Run anyway), the same one-time approval as macOS Gatekeeper.

#ifndef AppVersion
  #define AppVersion "0.1"
#endif
#ifndef StageDir
  #define StageDir "..\dist\winstage"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif

[Setup]
AppId={{7C4A6E1E-2E5B-4C2E-9E7A-50A9E0B0B111}
AppName=Sonora
AppVersion={#AppVersion}
AppPublisher=Sonora
DefaultDirName={localappdata}\Programs\Sonora
DefaultGroupName=Sonora
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=Sonora-Setup-x64
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=Sonora
UninstallDisplayIcon={app}\Sonora.exe

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Additional icons:"
Name: "setupcontent"; Description: "Download instruments && soundfonts now (recommended; ~1-2 GB)"; GroupDescription: "First-run setup:"

[Files]
; The entire assembled staging tree -> {app} (Sonora.exe, DLLs, resources\fxclips,
; python\, bin\fluidsynth\, bin\ffmpeg\, payload\{src\backend,resources,scripts,tools}).
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: "{group}\Sonora"; Filename: "{app}\Sonora.exe"
Name: "{userdesktop}\Sonora"; Filename: "{app}\Sonora.exe"; Tasks: desktopicon

[Run]
; Post-install: build the venv + (optionally) download content into %APPDATA%\Sonora.
; Runs in the installing user's context. -SkipContent when the user unchecks the task.
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; \
  Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\payload\scripts\win\install_common.ps1"" -Stage ""{app}\payload"" -ProgramDir ""{app}"""; \
  StatusMsg: "Setting up Sonora's audio engine and downloading instruments (first run, several minutes)..."; \
  Flags: runhidden waituntilterminated; Tasks: setupcontent
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; \
  Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\payload\scripts\win\install_common.ps1"" -Stage ""{app}\payload"" -ProgramDir ""{app}"" -SkipContent"; \
  StatusMsg: "Setting up Sonora's Python engine..."; \
  Flags: runhidden waituntilterminated; Tasks: not setupcontent
; Offer to launch on finish.
Filename: "{app}\Sonora.exe"; Description: "Launch Sonora"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; The backend/venv/content live under %APPDATA%\Sonora (laid down post-install); the
; uninstaller removes them too so an uninstall is clean.
Type: filesandordirs; Name: "{userappdata}\Sonora"
