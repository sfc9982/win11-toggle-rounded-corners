#define MyAppName "Win11 Toggle Rounded Corners"
#define MyAppPublisher "oberrich, sfc9982"
#define MyAppURL "https://github.com/sfc9982/win11-toggle-rounded-corners"

#define AppExe "win11-toggle-rounded-corners.exe"
#define LogonTask "Run win11-toggle-rounded-corners as admin on logon"
#ifndef BuildDir
  #define BuildDir "build"
#endif

#define MyAppVersion GetFileProductVersion(BuildDir + "\" + AppExe)
#if MyAppVersion == ""
  #error Missing product version in the application executable
#endif

[Setup]
AppId={{F26B8DCE-5C19-4A98-A136-E343BF325C85}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
VersionInfoVersion={#MyAppVersion}
VersionInfoProductTextVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}
AppCopyright=Copyright (C) 2024 oberrich, MIT License
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
LicenseFile=LICENSE
PrivilegesRequired=admin
OutputBaseFilename=win11-toggle-rounded-corners-setup
Compression=lzma
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MissingRunOnceIdsWarning=no
OutputDir={#BuildDir}

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
; Place any regular files here
Source: "LICENSE"; DestDir: "{app}";
Source: "{#BuildDir}\{#AppExe}"; DestDir: "{app}"

[Tasks]
Name: "disable"; Description: "Disable rounded corners"; GroupDescription: "Corner style"; Flags: exclusive
Name: "small"; Description: "Use small rounded corners"; GroupDescription: "Corner style"; Flags: exclusive unchecked
Name: "logon"; Description: "Automatically run on logon"; GroupDescription: "Startup"
Name: "logon\admins"; Description: "For all administrators on this PC"; Flags: exclusive
Name: "logon\current"; Description: "Only for the administrator running setup"; Flags: exclusive unchecked
Name: "daemon"; Description: "Keep running and reapply after DWM restarts"; GroupDescription: "Startup"

[Run]
Filename: "{app}\{#AppExe}"; Description: "Run now"; Parameters: "{code:SelectedArguments}"; \
  Flags: runhidden runascurrentuser nowait postinstall skipifsilent

[Code]
function SelectedArguments(Param: String): String;
begin
  if WizardIsTaskSelected('small') then
    Result := '--small'
  else
    Result := '--disable';
  if WizardIsTaskSelected('daemon') then
    Result := Result + ' --daemon';
end;

function XmlEscape(Value: String): String;
begin
  Result := Value;
  StringChangeEx(Result, '&', '&amp;', True);
  StringChangeEx(Result, '<', '&lt;', True);
  StringChangeEx(Result, '>', '&gt;', True);
end;

function TaskAccount: String;
begin
  if WizardIsTaskSelected('logon\current') then
    Result := GetEnv('USERDOMAIN') + '\' + GetUserNameString
  else
    Result := 'S-1-5-32-544';
end;

function TaskXml: String;
var
  Identity, TriggerUser, Account: String;
begin
  if WizardIsTaskSelected('logon\current') then begin
    Account := XmlEscape(TaskAccount);
    Identity := '<UserId>' + Account + '</UserId><LogonType>InteractiveToken</LogonType>';
    TriggerUser := '<UserId>' + Account + '</UserId>';
  end else begin
    Identity := '<GroupId>' + TaskAccount + '</GroupId>';
    TriggerUser := '';
  end;
  Result := '<?xml version="1.0" encoding="UTF-16"?>' +
    '<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">' +
      '<Triggers><LogonTrigger><Enabled>true</Enabled>' + TriggerUser + '</LogonTrigger></Triggers>' +
      '<Principals><Principal id="Author">' + Identity +
        '<RunLevel>HighestAvailable</RunLevel></Principal></Principals>' +
      '<Settings>' +
        '<MultipleInstancesPolicy>Parallel</MultipleInstancesPolicy>' +
        '<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>' +
        '<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>' +
        '<StartWhenAvailable>true</StartWhenAvailable>' +
        '<Enabled>true</Enabled><ExecutionTimeLimit>PT0S</ExecutionTimeLimit>' +
      '</Settings>' +
      '<Actions Context="Author"><Exec><Command>' + XmlEscape(ExpandConstant('{app}\{#AppExe}')) +
        '</Command><Arguments>' + SelectedArguments('') + '</Arguments></Exec></Actions>' +
    '</Task>';
end;

procedure ReportFailure(MessageText: String; Silent: Boolean);
begin
  Log(MessageText);
  if not Silent then MsgBox(MessageText, mbError, MB_OK);
end;

procedure UpdateTask(Enable: Boolean);
var
  Service, Root, Tasks, Task, Actions: Variant;
  Index, LogonType: Integer;
  Command, Arguments, AppPath: String;
begin
  Service := CreateOleObject('Schedule.Service');
  Service.Connect;
  Root := Service.GetFolder('\');
  Tasks := Root.GetTasks(1); { Include hidden tasks. }
  for Index := 1 to Tasks.Count do begin
    Task := Tasks.Item(Index);
    if CompareText(Task.Name, '{#LogonTask}') = 0 then begin
      { The upstream installer uses the same name. Check the action before changing it. }
      Actions := Task.Definition.Actions;
      if Actions.Count <> 1 then RaiseException('Unexpected logon task actions.');
      Command := RemoveQuotes(Actions.Item(1).Path);
      Arguments := Actions.Item(1).Arguments;
      AppPath := ExpandConstant('{app}\{#AppExe}');
      { Legacy schtasks /TR used single quotes and may have split a path at its first space. }
      if CompareText(Command + ' ' + Arguments, #39 + AppPath + #39 + ' --disable --daemon') = 0 then
        Command := AppPath;
      if (Length(Command) > 1) and (Command[1] = #39) and (Command[Length(Command)] = #39) then
        Command := Copy(Command, 2, Length(Command) - 2);
      if CompareText(Command, AppPath) <> 0 then
        RaiseException('The logon task belongs to another installation: ' + Command);
      if not Enable then Root.DeleteTask('{#LogonTask}', 0);
      Break;
    end;
  end;
  if Enable then begin
    if WizardIsTaskSelected('logon\current') then LogonType := 3 { InteractiveToken }
    else LogonType := 4; { Group }
    { Register the UTF-16 XML directly as a BSTR. TASK_CREATE_OR_UPDATE replaces the old definition. }
    Task := Root.RegisterTask('{#LogonTask}', TaskXml, 6, TaskAccount, Null, LogonType, Null);
  end;
end;

function OpenEvent(Access: Cardinal; Inherit: Boolean; Name: String): THandle;
  external 'OpenEventW@kernel32.dll stdcall';
function SetEvent(Event: THandle): Boolean;
  external 'SetEvent@kernel32.dll stdcall';
function OpenProcess(Access: Cardinal; Inherit: Boolean; Pid: Cardinal): THandle;
  external 'OpenProcess@kernel32.dll stdcall';
function WaitForSingleObject(Handle: THandle; Timeout: Cardinal): Cardinal;
  external 'WaitForSingleObject@kernel32.dll stdcall';
function CloseHandle(Handle: THandle): Boolean;
  external 'CloseHandle@kernel32.dll stdcall';

procedure StopDaemon(Process: Variant);
var
  Instance, StopEvent: THandle;
  Status: Integer;
begin
  Instance := OpenProcess($100000, False, Process.ProcessId); { SYNCHRONIZE }
  if Instance = 0 then RaiseException('Could not open the installed daemon.');
  try
    if WaitForSingleObject(Instance, 0) = 0 then Exit;
    StopEvent := OpenEvent(2, False, 'Global\Win11ToggleRoundedCorners.Stop.' + IntToStr(Process.SessionId));
    if StopEvent <> 0 then begin
      try
        if not SetEvent(StopEvent) then RaiseException('Could not signal the installed daemon.');
      finally
        CloseHandle(StopEvent);
      end;
    end else begin
      { Legacy daemons have no stop event. }
      Status := Process.Terminate(0);
      if Status <> 0 then RaiseException('Unable to stop legacy daemon. WMI status ' + IntToStr(Status));
    end;
    if WaitForSingleObject(Instance, 10000) <> 0 then RaiseException('Timed out stopping the installed daemon.');
  finally
    CloseHandle(Instance);
  end;
end;

procedure StopInstalledDaemons;
var
  Locator, Services, Processes, Process: Variant;
  Index: Integer;
  AppPath, CommandLine: String;
begin
  AppPath := ExpandConstant('{app}\{#AppExe}');
  if not FileExists(AppPath) then Exit;
  Locator := CreateOleObject('WbemScripting.SWbemLocator');
  Services := Locator.ConnectServer('.', 'root\CIMV2');
  Processes := Services.ExecQuery('SELECT * FROM Win32_Process WHERE Name="{#AppExe}"');
  for Index := 0 to Processes.Count - 1 do begin
    Process := Processes.ItemIndex(Index);
    if VarIsNull(Process.ExecutablePath) or VarIsNull(Process.CommandLine) then Continue;
    if CompareText(Process.ExecutablePath, AppPath) <> 0 then Continue;
    CommandLine := Process.CommandLine;
    if Pos(' --daemon ', CommandLine + ' ') = 0 then Continue;
    StopDaemon(Process);
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  try
    StopInstalledDaemons;
  except
    Result := GetExceptionMessage;
    Log(Result);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep <> ssPostInstall then Exit;
  try
    UpdateTask(WizardIsTaskSelected('logon'));
  except
    ReportFailure('Could not update the logon task. ' + GetExceptionMessage, WizardSilent);
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep <> usUninstall then Exit;
  try
    UpdateTask(False);
  except
    ReportFailure('Could not remove the logon task. ' + GetExceptionMessage, UninstallSilent);
  end;
  try
    StopInstalledDaemons;
  except
    ReportFailure('Could not stop the installed daemon. ' + GetExceptionMessage, UninstallSilent);
  end;
end;
