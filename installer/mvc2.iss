; Inno Setup script for the Marvel vs. Capcom 2 recompilation (Windows 10/11, 64-bit).
; Built by:
;   python scripts/build_installer.py --version <version> (it runs the steps below)
; Output: installer\Output\MvC2-Setup-<version>.exe
; The install is portable: the game, its data folder (saves, settings, logs) and the texture pack are all in the
; install folder. There is no uninstaller, no Programs and Features entry and nothing in the registry; deleting the
; folder (and the shortcuts) removes the game. If the folder chosen on the folder page already holds the game, Setup
; only updates the program files: it does not ask for the disc and does not copy the 252 MB of game files again.
#ifndef AppVersion
#define AppVersion "1.0.0"
#endif
#include "texture_payload.iss"
#ifndef BuildDir
#define BuildDir "..\build_release\Release"
#endif

[Setup]
AppId={{B7E3A1D4-5F26-4C89-A0D7-2E9C61F84B3A}
AppName=Marvel vs. Capcom 2
AppVersion={#AppVersion}
AppPublisher=dalves408/mvsc2-recomp
AppPublisherURL=https://github.com/dalves408/mvsc2-recomp
DefaultDirName=C:\Games\Marvel vs. Capcom 2
DefaultGroupName=Marvel vs. Capcom 2
DisableProgramGroupPage=yes
; portable: no uninstaller and no Programs and Features entry, so no previous folder is remembered either. The folder
; page always shows (default C:\Games\Marvel vs. Capcom 2) and an existing install is recognised in the folder chosen.
DisableDirPage=no
UsePreviousAppDir=no
Uninstallable=no
CreateUninstallRegKey=no
DirExistsWarning=no
; a running game or settings program is closed so its exe can be replaced
CloseApplications=yes
CloseApplicationsFilter=mvc2_recomp.exe,config.exe,mvc2_texture_download.exe
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
SetupIconFile=..\resources\mvc2.ico
; The look of config.exe and the F1 menu (src/mvc2_ui.c), after the manual and Prima's guide: dark navy pages over the
; menus' rings and halftone, the cover's colour panels with the VS badge on the first and last pages, the icon at the top
; right, and the menus' font. scripts/build_installer.py draws the pictures.
WizardBackImageFile=wizard_back.png
WizardImageFile=wizard_image.png
WizardSmallImageFile=wizard_small_55.png,wizard_small_64.png,wizard_small_80.png,wizard_small_96.png,wizard_small_128.png
DefaultDialogFontName=Bahnschrift
OutputBaseFilename=MvC2-Setup-{#AppVersion}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern dark polar hidebevels
ExtraDiskSpaceRequired=300000000
ArchiveExtraction=enhanced/nopassword

[Messages]
WelcomeLabel2=This installs the Marvel vs. Capcom 2 PC recompilation.%n%nThe game's own files are not included. You need your own copy of the Xbox disc: a disc image (.iso or .xiso) or a folder with the game's files. Setup will ask for it and copy the files it needs.

[Files]
Source: "{#BuildDir}\mvc2_recomp.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\config.exe"; DestDir: "{app}"; Flags: ignoreversion
; controllers (SDL3, zlib license): the game needs it beside mvc2_recomp.exe
Source: "{#BuildDir}\SDL3.dll"; DestDir: "{app}"; Flags: ignoreversion
; the built-in borders beside the 4:3 picture (scripts/borders_art.py) and how to add your own; the player's own pictures
; in that folder are left alone
Source: "borders\*"; DestDir: "{app}\borders"; Flags: ignoreversion
; custom music: how to add your own songs; the songs and music.ini in that folder are the player's and are left alone
Source: "music\README.txt"; DestDir: "{app}\music"; Flags: ignoreversion
; mods (other voices, pictures, menu words): how to add one; the folders in there are the player's and are left alone
Source: "mods\README.txt"; DestDir: "{app}\mods"; Flags: ignoreversion
; the import tool only runs during setup; it is not installed
Source: "{#BuildDir}\mvc2_import.exe"; DestDir: "{tmp}"; Flags: ignoreversion deleteafterinstall
; the hi-res texture pack's download helper, run from Setup's temp folder when the texture task is chosen
Source: "{#BuildDir}\mvc2_texture_download.exe"; Flags: dontcopy
; and beside the game, where config.exe and the F1 menu run it to download and install the pack
Source: "{#BuildDir}\mvc2_texture_download.exe"; DestDir: "{app}"; Flags: ignoreversion
; the room server, for players who run their own (lobby/): the icon in the notification area, and the same server for a
; terminal or a Windows service. Its settings go in {app}\server.
Source: "{#BuildDir}\mvc2_server.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\mvc2_server_cli.exe"; DestDir: "{app}"; Flags: ignoreversion

[Dirs]
; an empty folder the game needs for its sound effects and voices; here too so Repair and updates fix an older install
Name: "{app}\game_files\media\sounds"

; The emulated disk's image files of versions up to 1.1.5: 5 GB by their size, nothing of the player's in them.
[InstallDelete]
Type: files; Name: "{app}\data\Partitions\Partition?.img"
Type: files; Name: "{app}\recompdata\Partitions\Partition?.img"
Type: files; Name: "{localappdata}\MvC2Recomp\Partitions\Partition?.img"

[Icons]
Name: "{autoprograms}\Marvel vs. Capcom 2"; Filename: "{app}\mvc2_recomp.exe"; WorkingDir: "{app}"
Name: "{autoprograms}\Marvel vs. Capcom 2 Settings"; Filename: "{app}\config.exe"; WorkingDir: "{app}"
Name: "{autoprograms}\Marvel vs. Capcom 2 Server"; Filename: "{app}\mvc2_server.exe"; WorkingDir: "{app}"; Comment: "Runs a room for other players, in the notification area"
Name: "{autodesktop}\Marvel vs. Capcom 2"; Filename: "{app}\mvc2_recomp.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Tasks]
Name: "hires"; Description: "Install the hi-res texture pack ({#TextureDownloadBytes / 1000000} MB download if needed)"; Flags: unchecked; Check: TexturePackNeedsInstall
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked
Name: "firewall"; Description: "Open Windows Firewall for online play (asks for administrator; lets other players reach the game, and a server you run, on every network, VPNs included)"; Flags: unchecked

[Run]
; the game adds its two firewall rules (TCP and UDP in, every network), and the same for the server beside it, and exits
; at once: mvc2_firewall.c
Filename: "{app}\mvc2_recomp.exe"; Parameters: "--open-firewall"; Verb: "runas"; Flags: shellexec runhidden waituntilterminated; Tasks: firewall; StatusMsg: "Opening Windows Firewall for online play..."

[Code]
var
  SrcPage, UpdatePage: TWizardPage;
  SrcEdit: TNewEdit;
  UpdateOnly, UpdateMode: Boolean;
  OldDir, OldVer, NewVer: String;
  VerRel: Integer;          { -1: the installed version is older, 0: same, 1: newer than this Setup }
  RepairRadio, QuitRadio: TNewRadioButton;
  QuitNow: Boolean;

#define TextureOptional
#include "texture_download_code.iss"

{ The game files are in place: default.xbe and a few of the largest files, so an install that was
  interrupted halfway is not mistaken for a finished one. }
function GameFilesPresent(Dir: String): Boolean;
begin
  Result := FileExists(Dir + '\game_files\default.xbe') and
            FileExists(Dir + '\game_files\xbox\AFS00.AFS') and
            FileExists(Dir + '\game_files\xbox\AFS01.AFS') and
            FileExists(Dir + '\game_files\xbox\AFS03.AFS');
end;

{ The version of the game in Dir, from its exe ('' when unknown) }
function InstalledVersion(Dir: String): String;
var
  V: String;
begin
  Result := '';
  if GetVersionNumbersString(Dir + '\mvc2_recomp.exe', V) then Result := V;
end;

{ Saves and settings live in the install folder (data), so it must be writable: Program Files is not, without
  administrator rights. A folder that did not exist is removed again after the test. }
function DirWritable(Dir: String): Boolean;
var
  F: String;
  Made: Boolean;
begin
  Made := not DirExists(Dir);
  Result := ForceDirectories(Dir);
  if not Result then Exit;
  F := AddBackslash(Dir) + 'mvc2_setup_write_test.tmp';
  Result := SaveStringToFile(F, 'x', False);
  DeleteFile(F);
  if Made then RemoveDir(Dir);
end;

{ The n-th dot-separated number of a version such as 1.0.2 (0 when missing) }
function VerPart(V: String; N: Integer): Integer;
var
  I, P: Integer;
begin
  for I := 1 to N do
  begin
    P := Pos('.', V);
    if P = 0 then begin V := ''; Break; end;
    V := Copy(V, P + 1, Length(V));
  end;
  P := Pos('.', V);
  if P > 0 then V := Copy(V, 1, P - 1);
  Result := StrToIntDef(V, 0);
end;

{ -1 if A is older than B, 0 if the same, 1 if newer }
function CompareVer(A, B: String): Integer;
var
  I: Integer;
begin
  Result := 0;
  for I := 0 to 3 do
    if VerPart(A, I) <> VerPart(B, I) then
    begin
      if VerPart(A, I) < VerPart(B, I) then Result := -1 else Result := 1;
      Exit;
    end;
end;

{ The page that says what was found and asks the player to go ahead }
var
  UpdY: Integer;
  UpdPanel: TPanel;

procedure AddLine(Text: String; Bold: Boolean);
var
  L: TNewStaticText;
begin
  L := TNewStaticText.Create(UpdatePage);
  L.Parent := UpdPanel;
  L.AutoSize := False;
  L.WordWrap := True;
  L.Left := 0;
  L.Top := UpdY;
  L.Width := UpdatePage.SurfaceWidth;
  if Bold then L.Font.Style := [fsBold];
  L.Caption := Text;
  L.Height := ScaleY(18) * (1 + Length(Text) div 70);
  UpdY := UpdY + L.Height + ScaleY(6);
end;

procedure RadioClick(Sender: TObject);
begin
  if QuitRadio.Checked then
    WizardForm.NextButton.Caption := 'Quit'
  else
    WizardForm.NextButton.Caption := 'Repair';
end;

procedure AddChoice(var R: TNewRadioButton; Text: String; Checked: Boolean);
begin
  R := TNewRadioButton.Create(UpdatePage);
  R.Parent := UpdPanel;
  R.Left := 0;
  R.Top := UpdY;
  R.Width := UpdatePage.SurfaceWidth;
  R.Height := ScaleY(20);
  R.Caption := Text;
  R.Checked := Checked;
  R.OnClick := @RadioClick;
  UpdY := UpdY + R.Height + ScaleY(6);
end;

procedure FillUpdatePage;
begin
  { Rebuilt each time it is shown: Back on the folder page can choose another folder. }
  if UpdPanel <> nil then UpdPanel.Free;
  UpdPanel := TPanel.Create(UpdatePage);
  UpdPanel.Parent := UpdatePage.Surface;
  UpdPanel.BevelOuter := bvNone;
  UpdPanel.Left := 0;
  UpdPanel.Top := 0;
  UpdPanel.Width := UpdatePage.SurfaceWidth;
  UpdPanel.Height := UpdatePage.SurfaceHeight;
  RepairRadio := nil;
  QuitRadio := nil;
  if VerRel = 0 then
  begin
    WizardForm.PageNameLabel.Caption := 'This version is already installed';
    WizardForm.PageDescriptionLabel.Caption := 'The folder you chose has the same version of Marvel vs. Capcom 2.';
  end else
  begin
    WizardForm.PageNameLabel.Caption := 'Marvel vs. Capcom 2 is already installed';
    WizardForm.PageDescriptionLabel.Caption := 'The folder you chose already has the game.';
  end;
  UpdY := 0;
  AddLine('Installed in:  ' + OldDir, False);
  if OldVer <> '' then
    AddLine('Installed version:  ' + OldVer, False)
  else
    AddLine('Installed version:  (not recorded)', False);
  AddLine('This Setup:  version ' + NewVer, True);
  UpdY := UpdY + ScaleY(10);
  if VerRel = 0 then
  begin
    AddLine('The installed version matches this Setup. You can repair the installation, which reinstalls the ' +
            'program files and shortcuts. Your game files, saves and settings are kept, and you do not need your disc.', False);
    UpdY := UpdY + ScaleY(10);
    AddChoice(RepairRadio, 'Repair the installation', True);
    AddChoice(QuitRadio, 'Quit (leave everything as it is)', False);
    Exit;
  end;
  if VerRel < 0 then
    AddLine('Setup will update the program files from version ' + OldVer + ' to version ' + NewVer +
            '. Your game files, saves and settings are kept, and you do not need your disc.', False)
  else
    AddLine('A NEWER version than this Setup is installed. Continuing will replace it with the older version ' +
            NewVer + '. Your game files, saves and settings are kept.', False);
  UpdY := UpdY + ScaleY(10);
  AddLine('Click Update to continue, or Cancel to leave the installed version as it is.', False);
end;

procedure BrowseFile(Sender: TObject);
var
  F: String;
begin
  F := SrcEdit.Text;
  if GetOpenFileName('Select the disc image', F, '', 'Xbox disc images (*.iso;*.xiso)|*.iso;*.xiso|All files (*.*)|*.*', 'iso') then
    SrcEdit.Text := F;
end;

procedure BrowseFolder(Sender: TObject);
var
  D: String;
begin
  D := SrcEdit.Text;
  if BrowseForFolder('Select the folder that holds the game''s files (the one with default.xbe)', D, False) then
    SrcEdit.Text := D;
end;

procedure InitializeWizard;
var
  L: TNewStaticText;
  B1, B2: TNewButton;
begin
  NewVer := '{#AppVersion}';
  { Shown after the folder page, only when that folder already holds the game (filled by FillUpdatePage). }
  UpdatePage := CreateCustomPage(wpSelectDir, 'Marvel vs. Capcom 2 is already installed',
    'The folder you chose already has the game.');
  SrcPage := CreateCustomPage(wpSelectDir, 'Your copy of the game',
    'Select the disc image or folder that Setup should copy the game files from.');
  L := TNewStaticText.Create(SrcPage);
  L.Parent := SrcPage.Surface;
  L.Caption := 'Disc image (.iso, .xiso) or a folder containing default.xbe:';
  L.Left := 0; L.Top := 0;
  SrcEdit := TNewEdit.Create(SrcPage);
  SrcEdit.Parent := SrcPage.Surface;
  SrcEdit.Left := 0; SrcEdit.Top := L.Height + 8;
  SrcEdit.Width := SrcPage.SurfaceWidth;
  SrcEdit.Text := ExpandConstant('{param:SOURCE|}');   { setup /SOURCE=<image or folder> for silent installs }
  B1 := TNewButton.Create(SrcPage);
  B1.Parent := SrcPage.Surface;
  B1.Caption := 'Disc image...';
  B1.Left := 0; B1.Top := SrcEdit.Top + SrcEdit.Height + 8;
  B1.Width := ScaleX(110);
  B1.OnClick := @BrowseFile;
  B2 := TNewButton.Create(SrcPage);
  B2.Parent := SrcPage.Surface;
  B2.Caption := 'Folder...';
  B2.Left := B1.Left + B1.Width + 8; B2.Top := B1.Top;
  B2.Width := ScaleX(110);
  B2.OnClick := @BrowseFolder;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if UpdateMode and (CurPageID = UpdatePage.ID) then
  begin
    FillUpdatePage;
    if VerRel = 0 then RadioClick(nil) else WizardForm.NextButton.Caption := 'Update';
  end
  else if UpdateMode and UpdateOnly and (CurPageID = wpFinished) then
  begin
    if VerRel = 0 then
      WizardForm.FinishedLabel.Caption := 'Marvel vs. Capcom 2 ' + NewVer + ' was repaired.' + #13#10#13#10 +
        'Your game files, saves and settings were kept.'
    else
      WizardForm.FinishedLabel.Caption := 'Marvel vs. Capcom 2 was updated to version ' + NewVer + '.' + #13#10#13#10 +
        'Your game files, saves and settings were kept.';
  end;
  if (CurPageID = wpFinished) and WantTexturePack and TexturePackInstalled then
    WizardForm.FinishedLabel.Caption := WizardForm.FinishedLabel.Caption + #13#10#13#10 +
      'Hi-res textures are installed and on. To switch them off, use the Settings program (Textures tab) or F1 in the game.';
end;

{ The "Ready to install" page says what is about to happen. }
function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo, MemoComponentsInfo,
  MemoGroupInfo, MemoTasksInfo: String): String;
var
  S, Pk: String;
begin
  Pk := '';
  if WantTexturePack and TexturePackNeedsInstall then
  begin
    Pk := NewLine + NewLine + 'Hi-res texture pack, {#TextureDisplayVersion}' + NewLine + Space;
    if TextureAllPartsLocal then Pk := Pk + 'Setup will check and use the texture archive beside it.'
    else Pk := Pk + 'Setup will download the texture archive (about {#TextureDownloadBytes / 1000000} MB).';
  end;
  if UpdateMode and GameFilesPresent(WizardDirValue) then
  begin
    if VerRel = 0 then
      S := 'Repair Marvel vs. Capcom 2 ' + NewVer + ' in:'
    else
    begin
      S := 'Update Marvel vs. Capcom 2';
      if OldVer <> '' then S := S + ' from version ' + OldVer;
      S := S + ' to version ' + NewVer + ' in:';
    end;
    S := S + NewLine + Space + WizardDirValue + NewLine + NewLine +
         'Only the program files are replaced. Your game files, saves and settings are kept.';
    if MemoTasksInfo <> '' then S := S + NewLine + NewLine + MemoTasksInfo;
    Result := S + Pk;
  end else
  begin
    S := '';
    if MemoDirInfo <> '' then S := S + MemoDirInfo + NewLine + NewLine;
    if MemoTasksInfo <> '' then S := S + MemoTasksInfo + NewLine;
    Result := S + Pk;
  end;
end;

{ No disc is needed when the game files are already in the chosen folder. }
function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := ((PageID = SrcPage.ID) and GameFilesPresent(WizardDirValue)) or
            ((PageID = UpdatePage.ID) and not GameFilesPresent(WizardDirValue));
end;

procedure CancelButtonClick(CurPageID: Integer; var Cancel, Confirm: Boolean);
begin
  TextureCancelButtonClick(Cancel, Confirm);
  if QuitNow then Confirm := False;      { Quit on the matching-version page: no "Exit Setup?" question }
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = wpSelectDir then
  begin
    if not DirWritable(RemoveBackslashUnlessRoot(WizardDirValue)) then
    begin
      SuppressibleMsgBox('Setup cannot write to this folder. The game keeps its saves and settings inside its own folder, so ' +
             'choose one you can write to, such as C:\Games\Marvel vs. Capcom 2 (not Program Files).', mbError, MB_OK, IDOK);
      Result := False;
      Exit;
    end;
    OldDir := RemoveBackslashUnlessRoot(WizardDirValue);
    UpdateMode := GameFilesPresent(OldDir);
    if UpdateMode then
    begin
      OldVer := InstalledVersion(OldDir);
      if OldVer <> '' then VerRel := CompareVer(OldVer, NewVer) else VerRel := -1;
    end;
  end;
  if UpdateMode and (VerRel = 0) and (CurPageID = UpdatePage.ID) and (QuitRadio <> nil) and QuitRadio.Checked then
  begin
    QuitNow := True;
    WizardForm.Close;
    Result := False;
    Exit;
  end;
  if CurPageID = SrcPage.ID then
    if (Trim(SrcEdit.Text) = '') or
       not (FileExists(Trim(SrcEdit.Text)) or DirExists(Trim(SrcEdit.Text))) then
    begin
      SuppressibleMsgBox('Select an existing disc image or folder.', mbError, MB_OK, IDOK);
      Result := False;
    end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var OtherBytes: Int64;
begin
  Result := '';
  OtherBytes := 67108864;
  if not GameFilesPresent(WizardDirValue) then
    OtherBytes := OtherBytes + 300000000;      { the game files the importer copies }
  Result := PrepareTexturePayload(OtherBytes);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
  Msg: String;
begin
  if CurStep = ssInstall then
    UpdateOnly := GameFilesPresent(ExpandConstant('{app}'));
  if (CurStep = ssPostInstall) and not UpdateOnly then
  begin
    WizardForm.StatusLabel.Caption := 'Copying the game files from your disc (about 252 MB, under a minute)...';
    WizardForm.FilenameLabel.Caption := '';
    if not Exec(ExpandConstant('{tmp}\mvc2_import.exe'),
        '"' + Trim(SrcEdit.Text) + '" "' + ExpandConstant('{app}\game_files') + '"',
        '', SW_HIDE, ewWaitUntilTerminated, Code) then
      Code := 99;
    if Code <> 0 then
    begin
      case Code of
        2: Msg := 'The disc image or folder could not be found.';
        3: Msg := 'That file is not an Xbox disc image.';
        4: Msg := 'That is not the supported version of Marvel vs. Capcom 2 (serial CC-007).';
        5: Msg := 'Some game files are missing or damaged. The dump may be incomplete.';
        6: Msg := 'The game files could not be written to the install folder.';
      else
        Msg := 'The game files could not be copied.';
      end;
      SuppressibleMsgBox(Msg + #13#10#13#10 + 'Marvel vs. Capcom 2 was installed but cannot start yet. ' +
        'Run Setup again and select a correct disc image or folder.', mbError, MB_OK, IDOK);
    end;
  end;
  if (CurStep = ssPostInstall) and GameFilesPresent(ExpandConstant('{app}')) then InstallTexturePack;
  if CurStep = ssDone then TextureFinishCacheChoice;
end;

procedure DeinitializeSetup;
begin
  TextureCleanupOnExit;
end;

function GetCustomSetupExitCode: Integer;
begin
  Result := 0;
  if not GameFilesPresent(ExpandConstant('{app}')) or (WantTexturePack and not TexturePackInstalled) then
    Result := 1;
end;
