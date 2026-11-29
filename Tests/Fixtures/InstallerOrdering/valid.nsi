; Close a running AirPodsWindows before its files are replaced or removed. A running copy locks
; AirPodsWindows.exe and its DLLs, so the old build would survive an upgrade, and its instance mutex
; would make the freshly installed build exit as soon as it starts. Every release since v0.2.0
; creates this mutex, so it also finds older and portable copies.
StrCpy $R1 0

apd_close_check:
System::Call 'kernel32::OpenMutexW(i 0x00100000, i 0, w "Global\AirPodsWindows_InstanceMutex") p.R0 ?e'
Pop $R2
StrCmp $R0 0 0 apd_close_found
; ERROR_ACCESS_DENIED still means another process owns the mutex.
StrCmp $R2 5 apd_close_running apd_close_done

apd_close_found:
System::Call 'kernel32::CloseHandle(p R0)'

apd_close_running:
IntCmp $R1 0 0 apd_close_wait apd_close_wait
MessageBox MB_OKCANCEL|MB_ICONINFORMATION \
  "AirPodsWindows is running. Setup will close it to continue." \
  /SD IDOK IDOK apd_close_kill
Abort

apd_close_kill:
nsExec::Exec '"$SYSDIR\taskkill.exe" /F /IM "AirPodsWindows.exe"'
Pop $R2

apd_close_wait:
IntOp $R1 $R1 + 1
IntCmp $R1 20 apd_close_failed 0 apd_close_failed
Sleep 250
Goto apd_close_check

apd_close_failed:
MessageBox MB_RETRYCANCEL|MB_ICONSTOP \
  "AirPodsWindows could not be closed. Exit it from its tray icon, then click Retry." \
  /SD IDCANCEL IDRETRY apd_close_retry
Abort

apd_close_retry:
StrCpy $R1 0
Goto apd_close_check

apd_close_done:
; AirPodsWindows installer migration hook.
;
; Injected into the monolithic NSIS installation section via CPACK_NSIS_EXTRA_PREINSTALL_COMMANDS,
; after InstallerCloseRunningApp and before any file is copied. It refuses unsupported systems,
; then removes every existing AirPodsWindows installation this machine still has registered — in
; both the 32-bit and the 64-bit registry views — so the 64-bit install starts from a clean state.
;
; Failure handling: a stale entry (uninstaller missing) is dropped and skipped, leftover files are
; removed with `RMDir /r`, and any entry still inside the directory after one retry aborts the
; install. An empty surviving directory does NOT abort: CPack sets SetOutPath "$INSTDIR" before this
; hook runs, so the installer's own working directory is the old install directory and Windows
; forbids deleting it - the empty shell is a clean state the installer can write into.

SetRegView 64
ReadRegStr $R0 HKLM \
  "SYSTEM\CurrentControlSet\Control\Session Manager\Environment" "PROCESSOR_ARCHITECTURE"
StrCmp $R0 "AMD64" apd_check_windows_version
MessageBox MB_OK|MB_ICONSTOP \
  "AirPodsWindows requires Windows 10 or Windows 11 x64. 32-bit Windows and ARM64 are not supported." \
  /SD IDOK
Abort

apd_check_windows_version:
ReadRegStr $R1 HKLM "SOFTWARE\Microsoft\Windows NT\CurrentVersion" "CurrentBuildNumber"
IntCmp $R1 17763 apd_stop_running apd_windows_too_old apd_stop_running

apd_windows_too_old:
MessageBox MB_OK|MB_ICONSTOP \
  "AirPodsWindows requires Windows 10 version 1809 (build 17763) or newer." \
  /SD IDOK
Abort

apd_stop_running:
; A running instance keeps its files locked, which makes both the old uninstaller and the new
; copy step fail. Close every possible legacy instance first; taskkill is a no-op when absent.
nsExec::ExecToStack 'taskkill /F /IM AirPodsWindows.exe'
Pop $R0
Pop $R0
nsExec::ExecToStack 'taskkill /F /IM AirPodsDesktop.exe'
Pop $R0
Pop $R0
Sleep 750

SetRegView 32
StrCpy $R8 0

apd_scan_view:
StrCpy $R0 0

apd_scan:
EnumRegKey $R1 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall" $R0
StrCmp $R1 "" apd_next_view
IntOp $R0 $R0 + 1
ReadRegStr $R2 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\$R1" "DisplayName"
StrCpy $R3 $R2 14
StrCmp $R3 "AirPodsWindows" 0 apd_scan
ReadRegStr $R3 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\$R1" "UninstallString"
StrCmp $R3 "" apd_drop_stale_entry

; Extract only the executable from a quoted command line. Unquoted paths with arguments are
; rejected instead of being mistaken for missing files and silently dropping the registration.
StrCpy $R5 $R3 1 0
StrCmp $R5 "$\"" 0 apd_unquoted_uninstaller
StrCpy $R3 $R3 "" 1
StrCpy $R7 0
apd_find_closing_quote:
StrCpy $R5 $R3 1 $R7
StrCmp $R5 "" apd_invalid_uninstaller
StrCmp $R5 "$\"" apd_quoted_uninstaller
IntOp $R7 $R7 + 1
Goto apd_find_closing_quote
apd_quoted_uninstaller:
StrCpy $R3 $R3 $R7
Goto apd_validate_uninstaller

apd_unquoted_uninstaller:
StrCpy $R7 0
apd_find_unquoted_space:
StrCpy $R5 $R3 1 $R7
StrCmp $R5 "" apd_validate_uninstaller
StrCmp $R5 " " apd_invalid_uninstaller
IntOp $R7 $R7 + 1
Goto apd_find_unquoted_space

apd_drop_stale_entry:
; The entry points at a uninstaller that no longer exists (a previous partial removal). Drop the
; key instead of failing the whole install, then keep looking for further installations.
; Deleting a key shifts the remaining enumeration indexes, so restart the scan from the top.
DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\$R1"
Goto apd_rescan

apd_missing_uninstaller:
; GetLongPathName reports 0 for an uninstaller that no longer exists (and writes its empty
; output through $R1 on the way). Restore the key name saved in $R9 and drop the stale entry:
; Settings cannot run a missing uninstaller either, so aborting would strand the user.
StrCpy $R1 $R9
Goto apd_drop_stale_entry

apd_validate_uninstaller:
GetFullPathName $R3 $R3
; GetLongPathName writes through $R1, which still holds the registry key name.
StrCpy $R9 $R1
System::Call 'kernel32::GetLongPathName(t R3, t .R1, i ${NSIS_MAX_STRLEN}) i .R7'
IntCmp $R7 1 0 apd_missing_uninstaller
IntOp $R4 $R7 - ${NSIS_MAX_STRLEN}
IntCmp $R4 0 0 0 apd_invalid_uninstaller
StrCpy $R3 $R1
StrCpy $R5 "\Uninstall.exe"
StrLen $R4 $R5
; Compare the path length without clobbering the suffix kept in $R5. $R0 is free here: the
; scan index it normally holds is reset by apd_rescan before the next enumeration.
StrLen $R0 $R3
IntCmp $R0 $R4 apd_invalid_uninstaller apd_invalid_uninstaller
StrCpy $R7 $R3 $R4 -$R4
StrCmp $R7 $R5 0 apd_invalid_uninstaller
StrCpy $R6 $R3 -$R4
StrCmp $R6 "" apd_invalid_uninstaller
StrCpy $R7 $R6 1 -1
StrCmp $R7 "\" apd_invalid_uninstaller
; A "C:" parent (from C:\Uninstall.exe) is not a root path for PathIsRoot but must never
; reach the RMDir below either.
StrCmp $R7 ":" apd_invalid_uninstaller
System::Call 'shlwapi::PathIsRoot(t R6) i .R7'
StrCmp $R7 0 apd_parent_not_root
Goto apd_invalid_uninstaller
apd_parent_not_root:
StrCmp $R6 $WINDIR apd_invalid_uninstaller
StrCmp $R6 $SYSDIR apd_invalid_uninstaller
StrCmp $R6 $PROGRAMFILES64 apd_invalid_uninstaller
StrCmp $R6 $PROGRAMFILES apd_invalid_uninstaller

apd_ask_remove:
MessageBox MB_YESNO|MB_ICONEXCLAMATION \
  "$R2 must be removed before installing this version. Continue?" \
  /SD IDYES IDYES apd_run_uninstaller IDNO apd_migration_abort

apd_run_uninstaller:
StrCpy $R7 0
ClearErrors
; The replacement install is not a user-requested uninstall. Current uninstallers honor this
; process-local environment variable and keep the auto-start entry and logs; older uninstallers
; never removed them. The variable disappears with this process if the installer is interrupted.
System::Call 'kernel32::SetEnvironmentVariable(t, t) i("AirPodsWindowsMigration", "1").r0'
StrCmp $0 0 apd_migration_guard_failed
ExecWait '"$R3" /S _?=$R6' $R4
System::Call 'kernel32::SetEnvironmentVariable(t, t) i("AirPodsWindowsMigration", "").r0'
StrCmp $0 0 apd_migration_guard_failed
Goto apd_migration_guard_done

apd_migration_guard_failed:
MessageBox MB_OK|MB_ICONSTOP \
  "AirPodsWindows could not protect your settings and logs during the upgrade. Close any running copy and try again." \
  /SD IDOK
Abort

apd_migration_guard_done:
ClearErrors

; The old uninstaller removes what it installed but never empties the directory: logs, settings
; and the uninstaller itself can survive, and some builds exited non-zero after a partial removal.
; Delete the uninstaller and force-remove the old install directory, then verify.
Delete "$R3"
RMDir /r "$R6"
Goto apd_verify_cleanup

apd_retry_cleanup:
; Second attempt after a pause: transient holders (antivirus scans, an instance that raced the
; prompt) usually release within a moment.
Sleep 500
nsExec::ExecToStack 'taskkill /F /IM AirPodsWindows.exe'
Pop $R9
Pop $R9
RMDir /r "$R6"

apd_verify_cleanup:
; Any surviving entry counts as failure; an empty shell is handled by the access probe below.
; FindFirst wraps FindFirstFile, which lists "." and ".." as the first two entries; skip them.
; NSIS general-purpose registers stop at $R9 - use $R4 (the dead ExecWait exit code) for names.
ClearErrors
FindFirst $R9 $R4 "$R6\*.*"

apd_dots_skip:
  StrCmp $R4 "" apd_check_empty_directory
  StrCmp $R4 "." apd_dots_next
  StrCmp $R4 ".." apd_dots_next
  FindClose $R9
  StrCmp $R7 "1" apd_uninstall_failed
  StrCpy $R7 1
  Goto apd_retry_cleanup

apd_dots_next:
  FindNext $R9 $R4
  Goto apd_dots_skip

apd_check_empty_directory:
  FindClose $R9
  IfFileExists "$R6\" apd_probe_directory_access apd_dir_clean

apd_probe_directory_access:
  ; FindFirst also reports an error for an empty directory. Prove that a surviving shell is
  ; writable instead of treating an access-denied enumeration as a clean installation.
  ClearErrors
  CreateDirectory "$R6\.apd-migration-access-check"
  IfErrors apd_uninstall_failed
  RMDir "$R6\.apd-migration-access-check"
  IfErrors apd_uninstall_failed
  Goto apd_dir_clean

apd_dir_clean:
  ClearErrors

apd_rescan:
; Restart the enumeration: removing a key shifts the remaining indexes.
StrCpy $R0 0
Goto apd_scan

apd_next_view:
IntOp $R8 $R8 + 1
StrCmp $R8 1 apd_scan_64bit apd_migration_done

apd_scan_64bit:
; Some installations register in the 64-bit view (for example a manually installed portable copy
; that ran its uninstaller from an elevated 64-bit context). Look there too.
SetRegView 64
Goto apd_scan_view

apd_uninstall_failed:
MessageBox MB_OK|MB_ICONSTOP \
  "The existing AirPodsWindows installation could not be fully removed because some files are still in use. Close every AirPodsWindows window (check the notification area), remove it from Settings > Apps, then run this installer again." \
  /SD IDOK
Abort

apd_invalid_uninstaller:
MessageBox MB_OK|MB_ICONSTOP \
  "The existing AirPodsWindows registration does not point to a safe Uninstall.exe location. Remove the old installation in Settings > Apps, then run this installer again." \
  /SD IDOK
Abort

apd_migration_abort:
Abort

apd_migration_done:
SetRegView 64
File /r runtime

Section "Uninstall"
; AirPodsWindows uninstall hook.
;
; Injected into CPACK_NSIS_EXTRA_UNINSTALL_COMMANDS after the running copy is closed. A normal
; uninstall removes the auto-start entry and logs but keeps HKCU settings so a reinstall retains
; them. The installer migration sets AirPodsWindowsMigration only in its own process environment
; while it invokes this uninstaller; in that case leave both untouched for the replacement
; installation. The variable disappears with the installer if it is interrupted.
ReadEnvStr $R0 "AirPodsWindowsMigration"
StrCmp $R0 "1" apd_keep_user_data

; CPack runs the elevated uninstaller in all-users shell context, which would resolve both paths
; below to ProgramData. Switch only for user-data cleanup, then restore CPack's expected context.
SetShellVarContext current
DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "AirPodsWindows"
RMDir /r "$APPDATA\AirPodsWindows"
RMDir /r "$LOCALAPPDATA\AirPodsWindows"
SetShellVarContext all

apd_keep_user_data:
SectionEnd
