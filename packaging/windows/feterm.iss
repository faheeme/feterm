; ---------------------------------------------------------------------------
;  Inno Setup script for the Windows installer. build.sh runs it as
;
;      ISCC /DAppVersion=X.Y.Z [/DBuildLabel=-NAME] /DStageDir=<staged folder> /O<output dir> feterm.iss
;
;  Installs per user (no administrator rights, %LOCALAPPDATA%\Programs) by
;  default; the installer offers "install for all users" too, which winget
;  uses for --scope machine. Upgrades replace the previous version in place;
;  the user's settings and sessions in %APPDATA%\FeTerm are never touched.
; ---------------------------------------------------------------------------
#ifndef AppVersion
  #error Pass /DAppVersion=X.Y.Z
#endif
#ifndef BuildLabel
  #define BuildLabel ""
#endif
#ifndef StageDir
  #error Pass /DStageDir=<folder made by stage.sh>
#endif

#define AppName    "FeTerm"
#define AppExe     "feterm.exe"
#define AppURL     "https://gitlab.com/faheeme/feterm"
#define AppHome    "https://faheeme.gitlab.io/feterm-site/"

[Setup]
; Never change AppId: Windows recognises installed versions by it.
AppId={{6F0D3C9E-4B1A-4E57-9C2B-8A7E5D1F3B64}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Faheem Essack
AppPublisherURL={#AppHome}
AppSupportURL={#AppURL}/-/issues
AppUpdatesURL={#AppURL}/-/releases
DefaultDirName={autopf}\{#AppName}
DisableProgramGroupPage=yes
; Inno 6 hides the Welcome page by default; FeTerm's shows the banner and what gets installed.
DisableWelcomePage=no
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog commandline
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Windows 10 1809: the first version with ConPTY.
MinVersion=10.0.17763
LicenseFile={#StageDir}\LICENSE.txt
SetupIconFile=..\..\data\windows\feterm.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
; A test build's label (e.g. -clone-test) is only in the file name.
OutputBaseFilename=feterm-{#AppVersion}{#BuildLabel}-windows-x64-setup
Compression=lzma2/max
SolidCompression=yes
; Light or dark, following Windows. The images come in four sizes each (100% to
; 250% display scaling); make wizard/make-images.sh renders them from the SVGs.
WizardStyle=modern dynamic
WizardImageFile=wizard\wizard-light-100.png,wizard\wizard-light-150.png,wizard\wizard-light-200.png,wizard\wizard-light-250.png
WizardImageFileDynamicDark=wizard\wizard-dark-100.png,wizard\wizard-dark-150.png,wizard\wizard-dark-200.png,wizard\wizard-dark-250.png
WizardSmallImageFile=wizard\small-100.png,wizard\small-150.png,wizard\small-200.png,wizard\small-250.png
WizardSmallImageFileDynamicDark=wizard\small-100.png,wizard\small-150.png,wizard\small-200.png,wizard\small-250.png
CloseApplications=yes
ChangesAssociations=no

[Messages]
WelcomeLabel2=This will install [name/ver] on your computer.%n%nFeTerm is a terminal for network engineers: SSH, Telnet and serial sessions, syntax highlighting for Cisco, Arista, Juniper and more, and a file browser for remote hosts.%n%nYour settings and saved sessions are kept when you upgrade. Close FeTerm before you continue.
FinishedLabel=[name] is installed.%n%nStart it from the Start menu. Your settings are kept in config.ini in your AppData\Roaming\FeTerm folder; config.ini.example in the FeTerm program folder lists every setting.

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; Flags: unchecked
Name: "contextmenu"; Description: "Add ""Open &FeTerm here"" to folder right-click menus"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Registry]
; "Open FeTerm here" on a folder and on a folder's background. "%V\." keeps a
; drive root ("C:\") from ending in \" , which would escape the quote.
Root: HKA; Subkey: "Software\Classes\Directory\shell\FeTerm"; ValueType: string; ValueData: "Open FeTerm here"; Flags: uninsdeletekey; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\shell\FeTerm"; ValueType: string; ValueName: "Icon"; ValueData: "{app}\{#AppExe}"; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\shell\FeTerm\command"; ValueType: string; ValueData: """{app}\{#AppExe}"" --directory ""%V\."""; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\FeTerm"; ValueType: string; ValueData: "Open FeTerm here"; Flags: uninsdeletekey; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\FeTerm"; ValueType: string; ValueName: "Icon"; ValueData: "{app}\{#AppExe}"; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\FeTerm\command"; ValueType: string; ValueData: """{app}\{#AppExe}"" --directory ""%V\."""; Tasks: contextmenu

[Run]
Filename: "{app}\{#AppExe}"; Description: "Start {#AppName}"; Flags: nowait postinstall skipifsilent
Filename: "{#AppHome}"; Description: "Open the {#AppName} website (documentation and release notes)"; Flags: shellexec nowait postinstall skipifsilent unchecked
; FeTerm's own updater runs this installer with /SILENT /relaunch=1: open FeTerm again
; afterwards, as the user who started it (never elevated). Other silent installs
; (winget, deployment tools) do not pass /relaunch, so nothing opens for them.
Filename: "{app}\{#AppExe}"; Flags: nowait runasoriginaluser; Check: WantRelaunch

[Code]
function WantRelaunch: Boolean;
begin
  Result := WizardSilent and (ExpandConstant('{param:relaunch|0}') = '1');
end;

{ The "Default shell" page: only shells found on this computer are offered.
  The choice is written to a NEW %APPDATA%\FeTerm\config.ini; an existing one is
  never changed, so the page is skipped for anyone who already has settings. }
var
  ShellPage: TInputOptionWizardPage;
  ShellIds: array of string;

function ConfigFile: string;
begin
  Result := ExpandConstant('{userappdata}\FeTerm\config.ini');
end;

function InPath(const Exe: string): string;
begin
  Result := FileSearch(Exe, GetEnv('PATH'));
end;

{ Git for Windows: next to the git.exe on PATH (Git\cmd or Git\mingw64\bin), else the usual folders. }
function HasGitBash: Boolean;
var
  Git, Dir: string;
begin
  Git := InPath('git.exe');
  if Git <> '' then begin
    Dir := ExtractFileDir(Git);
    if FileExists(ExpandFileName(Dir + '\..\bin\bash.exe')) or
       FileExists(ExpandFileName(Dir + '\..\..\bin\bash.exe')) then begin
      Result := True;
      Exit;
    end;
  end;
  Result := FileExists(ExpandConstant('{commonpf64}\Git\bin\bash.exe')) or
            FileExists(ExpandConstant('{localappdata}\Programs\Git\bin\bash.exe'));
end;

procedure AddShell(const Id, Caption: string);
var
  N: Integer;
begin
  ShellPage.Add(Caption);
  N := GetArrayLength(ShellIds);
  SetArrayLength(ShellIds, N + 1);
  ShellIds[N] := Id;
end;

procedure InitializeWizard;
var
  Drive: string;
begin
  ShellPage := CreateInputOptionPage(wpSelectTasks, 'Default shell',
    'Which shell should new FeTerm tabs start?',
    'Only shells installed on this computer are listed. You can change this later with "shell =" under [terminal] in %APPDATA%\FeTerm\config.ini.',
    True, False);
  AddShell('', 'Automatic: PowerShell 7 if installed, else Windows PowerShell');
  if (InPath('pwsh.exe') <> '') or FileExists(ExpandConstant('{commonpf64}\PowerShell\7\pwsh.exe')) then
    AddShell('pwsh', 'PowerShell 7');
  if FileExists(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe')) then
    AddShell('powershell', 'Windows PowerShell 5.1');
  AddShell('cmd', 'Command Prompt');
  if HasGitBash then
    AddShell('gitbash', 'Git Bash');
  if FileExists(ExpandConstant('{sys}\wsl.exe')) then
    AddShell('wsl', 'WSL (the default distribution)');
  Drive := GetEnv('SystemDrive');
  if FileExists(Drive + '\msys64\usr\bin\bash.exe') then
    AddShell('msys2', 'MSYS2 bash (UCRT64)');
  if FileExists(Drive + '\cygwin64\bin\bash.exe') then
    AddShell('cygwin', 'Cygwin bash');
  if (InPath('nu.exe') <> '') or FileExists(ExpandConstant('{commonpf64}\nu\bin\nu.exe')) then
    AddShell('nu', 'Nushell');
  ShellPage.SelectedValueIndex := 0;
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (PageID = ShellPage.ID) and FileExists(ConfigFile);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Id: string;
begin
  if (CurStep <> ssPostInstall) or (ShellPage.SelectedValueIndex <= 0) or FileExists(ConfigFile) then
    Exit;
  Id := ShellIds[ShellPage.SelectedValueIndex];
  if not ForceDirectories(ExtractFileDir(ConfigFile)) or
     not SaveStringToFile(ConfigFile,
       '; Created by the FeTerm installer. config.ini.example in the FeTerm folder lists every setting.'#13#10 +
       '[terminal]'#13#10 + 'shell = ' + Id + #13#10, False) then
    Log('Could not write ' + ConfigFile);
end;
