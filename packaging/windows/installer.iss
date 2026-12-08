; Battride War Recomp: Windows installer (Inno Setup 6). A template: scripts/release/build_windows_installer.py
; fills in @VERSION@, @STAGE@, @MAXPATH@ and @ICON@ and runs ISCC.exe. It installs exactly the stage the zip is made of
; (scripts/release/build_windows_package.py), per user and without administrator rights; docs/ROADMAP.md.

[Setup]
AppId={{B14E176F-F41C-4E20-B376-26640AF60883}
AppName=Battride War Recomp
AppVersion=@VERSION@
AppVerName=Battride War Recomp @VERSION@
AppPublisher=Battride War Recomp contributors
AppPublisherURL=https://github.com/robertoqimin/battride-war-recomp
DefaultDirName={localappdata}\Programs\BattrideWarRecomp
DefaultGroupName=Battride War Recomp
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
Compression=lzma2/max
SolidCompression=yes
LZMAUseSeparateProcess=yes
OutputBaseFilename=BattrideWarRecomp-v@VERSION@-windows-setup
UninstallDisplayName=Battride War Recomp
; packaging/windows/battride-recomp.ico (scripts/release/make_windows_icon.py): the setup program, the shortcuts
; and the entry in "Installed apps". It is installed beside the package, not in the stage the zip is made of.
SetupIconFile=@ICON@
UninstallDisplayIcon={app}\BattrideWarRecomp.ico
LicenseFile=@STAGE@\usr\share\licenses\port\LICENSE
; Room for the import (the disc's files) and the build, beside the package itself.
ExtraDiskSpaceRequired=8589934592

[InstallDelete]
; An update empties the package folder first: thousands of files, and a stale one from an older MSYS2 could load.
; The data folder (%LOCALAPPDATA%\battride-war-port: saves, the imported disc, the built game) is elsewhere.
Type: filesandordirs; Name: "{app}\app"
Type: filesandordirs; Name: "{app}\usr"
Type: files; Name: "{app}\BattrideWarRecomp.cmd"

[Files]
Source: "@STAGE@\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "@ICON@"; DestDir: "{app}"; DestName: "BattrideWarRecomp.ico"; Flags: ignoreversion

[Icons]
Name: "{group}\Battride War Recomp"; Filename: "{app}\BattrideWarRecomp.cmd"; WorkingDir: "{app}"; IconFilename: "{app}\BattrideWarRecomp.ico"; AppUserModelID: "io.github.robertoqimin.BattrideWarRecomp"; Flags: runminimized
Name: "{userdesktop}\Battride War Recomp"; Filename: "{app}\BattrideWarRecomp.cmd"; WorkingDir: "{app}"; IconFilename: "{app}\BattrideWarRecomp.ico"; AppUserModelID: "io.github.robertoqimin.BattrideWarRecomp"; Flags: runminimized; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[Run]
Filename: "{app}\BattrideWarRecomp.cmd"; Description: "Open Battride War Recomp"; Flags: postinstall nowait skipifsilent runminimized

[Code]
const
  MaxPath = @MAXPATH@;   { WINDOWS_PACKAGE_PATH_MAX in packaging/importer.py }

function TooLong(Dir: String): String;
begin
  Result := '';
  if Length(Dir) > MaxPath then
    Result := Format('This folder is %d characters long; the game''s build needs at most %d, because of Windows'' ' +
                     '260-character path limit. Choose a shorter one, for example C:\Games\BattrideWarRecomp.', [
                     Length(Dir), MaxPath]);   { ISCC takes a line that starts with [ as a section }
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID = wpSelectDir) and (TooLong(WizardDirValue) <> '') then
  begin
    MsgBox(TooLong(WizardDirValue), mbError, MB_OK);
    Result := False;
  end;
end;

{ Also for /DIR= with /SILENT or /VERYSILENT, which skip the folder page: without it the copy
  failed at the first deep file with "MoveFile failed; code 3" and rolled back. }
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := TooLong(WizardDirValue);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Data: String;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    Data := ExpandConstant('{localappdata}\battride-war-port');
    if DirExists(Data) and (MsgBox('Also delete the data folder?' + #13#10 + Data + #13#10#13#10 +
        'It holds your saves, the imported disc and the built game. Choose No to keep them.',
        mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES) then
      DelTree(Data, True, True, True);
  end;
end;
