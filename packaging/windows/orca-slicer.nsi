; OrcaSlicer installer, built by makensis over a tree produced by
; "cmake --install".
;
; A fresh install is per-user by default: $LOCALAPPDATA\Programs\OrcaSlicer, an
; entry in the user's own hive and shortcuts in the user's own profile. It writes
; nothing that needs a token, so it never asks for one, an in-app update of it is
; promptless, and no write access has to be granted to anyone. An install can
; also be made for all users: the user types a folder outside their profile, or
; /AllUsers or /CurrentUser set the starting tree, which is how a silent caller
; chooses. A silent run that is already elevated (a deployment service such as
; winget under Intune, or SCCM) starts on the all-users tree, because a per-user
; install there would go into the service account's profile. The folder page
; starts on the tree the record names, or on the per-user default.
;
; An all-users tree is one outside this user's profile: Program Files, which every
; install the CPack installer made sits in, or any other shared folder a /D=
; names. Replacing one is a machine-wide install and needs the administrator
; token, which this program never asks for itself: .onInit, or the directory page
; when the user types such a folder, re-launches itself through the UAC prompt and
; relays the result. That is one prompt per update of an all-users tree, as the
; 2.5.x installer had.
;
; Every run removes the previous copy first: the tree a record names that this
; run replaces, then the target's own copy when a record names it. A tree no
; record names is never removed. The helper's --uninstall names the tree it
; replaces, so the fallback to another recorded tree cannot pick a second, live
; install. The uninstaller removes exactly its payload, the shortcuts and the
; entry, and keeps data_dir, which is not in its list. The new payload is then
; written straight into the tree, with the executable last so the tree never
; becomes runnable half-written; a failure leaves part of the payload and no
; executable, and the next run overwrites it.
; A copy the folder page re-launches elevated also gets --skip-intro, so it
; starts on the folder page instead of repeating Welcome and License.
; A caller that names a tree tells this program it did so with --tree-named,
; because NSIS strips /D= from its own command line. /AllUsers and
; /CurrentUser set the starting tree of a new install; neither changes a tree
; that /D=, --tree-named or a record already named.
; The exit codes the updater's helper reads:
;   2  this run changed nothing: the tree is in use, the elevation prompt was
;      declined, an existing copy could not be started to be removed, or a
;      leftover of an older build could not be cleared. An interactive run
;      offers Retry when the tree is in use; a silent run does not ask
;   3  the tree changed and the new version is not in place: the previous copy
;      was removed, an uninstaller that started could not remove everything, or
;      the extraction failed
;   4  the elevated copy this run started could not be followed: this run waits
;      for it to end and relays its exit code, and 4 is what it says when the
;      wait fails
;
; Supplied with -D by the caller:
;   STAGE             install tree to package (required)
;   OUTFILE           installer to write (required)
;   APP_VERSION       version shown in Apps & features (required)
;   ORCA_SIGN_CMD     signs one file, "%1" is the file (optional)
;   ORCA_SIGN_SHELL   shell that runs the signing script (optional, with ORCA_SIGN_SCRIPT)
;   ORCA_SIGN_SCRIPT  signing script the shell runs (optional, with ORCA_SIGN_SHELL)

Unicode true

!include "MUI2.nsh"
; ${GetParameters}: the command line minus the executable, used to re-launch
; this same installer elevated. FileFunc defines it; no !insertmacro is needed
; on NSIS 3, whose empty GetParameters macro exists only for old callers.
!include "FileFunc.nsh"
; ${TrimNewLines}: the uninstaller reads the payload list line by line.
!include "TextFunc.nsh"

!define APP_NAME     "OrcaSlicer"
!define APP_EXE      "orca-slicer.exe"
; current_install_flavour() in GUI_Utils.cpp calls a directory that holds this
; file beside the executable a Windows installer install.
!define UNINST_EXE   "uninstall.exe"
!define UNINST_KEY   "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APP_NAME}"
; The CPack-era installer recorded its tree only in this key's default value.
!define LEGACY_KEY   "Software\SoftFever\OrcaSlicer"
; The tree a double-click lands on. A per-user install needs no token, so it is
; the default.
!define PER_USER_DIR  "$LOCALAPPDATA\Programs\${APP_NAME}"
; The tree /AllUsers chooses. The folder is what makes the install an
; all-users one; this only names the usual place for it.
!define ALL_USERS_DIR "$PROGRAMFILES64\${APP_NAME}"

!ifndef STAGE
  !error "STAGE is not set: pass -DSTAGE=<install tree>."
!endif
!ifndef OUTFILE
  !error "OUTFILE is not set: pass -DOUTFILE=<installer to write>."
!endif
!ifndef APP_VERSION
  !error "APP_VERSION is not set: pass -DAPP_VERSION=<version>."
!endif

; The top-level names of the stage, plus the uninstaller, one per line. The
; uninstaller removes exactly these, so it never touches another file in a folder
; the user chose. "dir" runs through cmd, as every !system on Windows does.
!tempfile PAYLOAD_LIST
!system '(dir /b /a "${STAGE}" & echo ${UNINST_EXE})>"${PAYLOAD_LIST}"' = 0

Name "${APP_NAME}"
OutFile "${OUTFILE}"
SetCompressor lzma

; As invoker. The token is taken through the UAC prompt in .onInit, on the
; command line this process was started with, rather than by a manifest.
RequestExecutionLevel user

; The default tree. .onInit moves a double-click to the tree a record names, this
; user's first and then the machine's, when that is another one.
InstallDir "${PER_USER_DIR}"

!define MUI_ICON   "${__FILEDIR__}\..\..\resources\images\OrcaSlicer.ico"
!define MUI_UNICON "${MUI_ICON}"
!define MUI_ABORTWARNING
; MUI2 defines .onUserAbort itself, so the updater's abort handling is a hook
; that MUI2 calls from it.
!define MUI_CUSTOMFUNCTION_ABORT OnInstallAbort

; An elevated copy the folder page started skips Welcome and License.
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIntroPage
!insertmacro MUI_PAGE_WELCOME
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIntroPage
!insertmacro MUI_PAGE_LICENSE "${__FILEDIR__}\..\..\LICENSE.txt"
; The folder is the only scope choice: where it sits decides the hive, the
; shortcuts and whether this run needs the token. The line above the field says
; what a shared folder means, and VerifyInstallDir asks once more before one is
; chosen.
!define MUI_DIRECTORYPAGE_TEXT_TOP "A folder inside your profile installs for you alone, with no administrator rights. Any other folder installs for all users, and asks for administrator rights each time the installer is run."
; Runs when the folder page is left: it decides the scope, asks before a shared
; tree is taken, and rejects a folder that is a mistake. See VerifyInstallDir.
!define MUI_PAGE_CUSTOMFUNCTION_LEAVE VerifyInstallDir
; Back from the folder page of a copy that skipped the intro would close the wizard
; with exit code 0, which the waiting copy would relay as a finished install.
!define MUI_PAGE_CUSTOMFUNCTION_SHOW DirPageShow
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

; The standard pages follow the Windows display language, as the CPack
; installer's did. English stays first, the default. The program's own strings
; below are English only; these translate the wizard's buttons and pages.
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "Basque"
!insertmacro MUI_LANGUAGE "Catalan"
!insertmacro MUI_LANGUAGE "Czech"
!insertmacro MUI_LANGUAGE "Dutch"
!insertmacro MUI_LANGUAGE "French"
!insertmacro MUI_LANGUAGE "German"
!insertmacro MUI_LANGUAGE "Hungarian"
!insertmacro MUI_LANGUAGE "Italian"
!insertmacro MUI_LANGUAGE "Japanese"
!insertmacro MUI_LANGUAGE "Korean"
!insertmacro MUI_LANGUAGE "Lithuanian"
!insertmacro MUI_LANGUAGE "Polish"
!insertmacro MUI_LANGUAGE "PortugueseBR"
!insertmacro MUI_LANGUAGE "Romanian"
!insertmacro MUI_LANGUAGE "Russian"
!insertmacro MUI_LANGUAGE "SimpChinese"
!insertmacro MUI_LANGUAGE "Spanish"
!insertmacro MUI_LANGUAGE "Swedish"
!insertmacro MUI_LANGUAGE "Thai"
!insertmacro MUI_LANGUAGE "TradChinese"
!insertmacro MUI_LANGUAGE "Turkish"
!insertmacro MUI_LANGUAGE "Ukrainian"
!insertmacro MUI_LANGUAGE "Vietnamese"

; The payload is signed before it is compressed, the uninstaller before it is
; written, and the installer last. Callers that build unsigned pass no command.
; A caller whose paths may contain spaces names the shell and the script
; separately: quoting a whole command inside the define would break at the
; first space in the path.
!ifndef ORCA_SIGN_CMD
  !ifdef ORCA_SIGN_SCRIPT
    !ifdef ORCA_SIGN_SHELL
      !define ORCA_SIGN_CMD '${ORCA_SIGN_SHELL} -NoProfile -ExecutionPolicy Bypass -File "${ORCA_SIGN_SCRIPT}" -Path'
    !endif
  !endif
!endif
!ifdef ORCA_SIGN_CMD
  !system '${ORCA_SIGN_CMD} "${STAGE}"' = 0
  !uninstfinalize '${ORCA_SIGN_CMD} "%1"' = 0
  !finalize '${ORCA_SIGN_CMD} "%1"' = 0
!endif

; 1 when this run installs for all users: the tree is outside this user's
; profile. It writes the machine hive and the all-users shortcuts, so it needs
; the administrator token. 0 is a per-user install. The switches below only
; choose the tree; this follows from the tree, always.
Var AllUsers

; 1 when the caller marked its tree with --tree-named. /D= alone cannot say it:
; NSIS strips that from $CMDLINE, so a named default tree and an unnamed
; double-click look the same.
Var TreeNamed

; 1 when $INSTDIR was taken from an uninstall record. The folder page still
; shows, so the user can change the scope there; this only records where the
; starting tree came from.
Var TreeFromRecord

; 1 when the caller's order or a record decides the tree: /D=, --tree-named or an
; uninstall record. /AllUsers and /CurrentUser do not move such a tree.
Var TreeCalled

; The tree this run starts on, saved after the command line and the switch are
; applied. The directory page confirms a folder the user types, but not one the
; run already started on, so it compares the two.
Var StartTree

; The recorded tree to remove before installing, when it is not the target: the
; one a record names, or the one the helper passes in --uninstall. Empty when
; there is nothing to remove.
Var OldTree
; 1 when OldTree needs the administrator token to be uninstalled.
Var OldNeedsToken
; 1 when this run removed the previous copy. A later failure is then a changed
; tree, not a run that wrote nothing.
Var OldRemoved

; /AllUsers (1), /CurrentUser (0), or -1 when neither was given. Only a new
; install obeys it: a tree a record names or /D= gives wins.
Var ScopeSwitch

; 1 when the elevated copy this run started from the folder page asked to skip the
; Welcome and License pages the user already went through.
Var SkipIntro
; 1 while the folder page hands over, so ElevateIfNeeded adds that request.
Var FromFolderPage
; 1 once the install finished, so closing the Finish page cannot change its exit code.
Var InstallDone
; 1 when this run replaces an existing copy, so the desktop shortcut is kept only
; when it was there before.
Var IsUpgrade
; 1 when a desktop shortcut existed before this run, in either shell context.
Var HadDesktopShortcut


; A record names the tree its uninstaller sits in: $MachineRoot is the root the machine
; hive names, and "" means there is no record. $TreeProbe is the tree InUserProfile
; answers about, which is not always $INSTDIR. NSIS has no function locals, so the
; strings these helpers need live here.
Var MachineRoot
; The tree this user's own record names, "" when there is none. It is one of the
; two trees a record can name and this run may remove; the machine record's tree
; is in $MachineTree.
Var RecordTree
; The machine record's tree when it holds ${APP_EXE}, otherwise empty. It is
; recorded beside the per-user one, so both trees a record names can be removed.
Var MachineTree
Var TreeProbe
Var RegRoot
Var RegChar
Var RegLen
Var RegTmp
; CheckPayloadName: 1 when a payload line is a plain top-level name, and the
; character and offset it scans with. Separate from $R0-$R9, which the
; uninstaller loop keeps live across the check.
Var PayloadSafe
Var PayloadChar
Var PayloadIndex
; 1 when a name in the payload list was still there after its removal, so the
; list is kept for a rerun instead of falling back to "everything but data_dir".
Var PayloadLeft

; Separators at the end are not part of the tree: "C:\Apps\OrcaSlicer\" and
; "C:\Apps\OrcaSlicer" name one directory. Both separators are trimmed, as the
; helper trims them. A drive root keeps its own one. Tag keeps the labels apart
; per insertion.
!macro TrimRoot Root Tag
trim_root_${Tag}:
  StrCpy $RegChar ${Root} 1 -1
  StrCmp $RegChar "\" 0 trim_root_slash_${Tag}
  Goto trim_root_cut_${Tag}
trim_root_slash_${Tag}:
  StrCmp $RegChar "/" 0 trim_root_done_${Tag}
trim_root_cut_${Tag}:
  StrLen $RegLen ${Root}
  IntCmp $RegLen 3 trim_root_done_${Tag} trim_root_done_${Tag}
  IntOp $RegLen $RegLen - 1
  StrCpy ${Root} ${Root} $RegLen
  Goto trim_root_${Tag}
trim_root_done_${Tag}:
!macroend

; A payload line names one top-level entry of the install tree. The list lives
; in the tree and is read back by the uninstaller, which may run elevated, so a
; line that could name another path is refused: a separator, a drive letter, a
; wildcard, a trailing dot or space, or a "." / ".." entry. Sets $PayloadSafe to
; 1 when the name is safe. Tag keeps the labels unique per insertion.
!macro CheckPayloadName Name Tag
  StrCpy $PayloadSafe 1
  StrCmp "${Name}" "" payload_name_done_${Tag}
  StrCmp "${Name}" "." payload_name_bad_${Tag}
  StrCmp "${Name}" ".." payload_name_bad_${Tag}
  ; Windows trims a trailing dot or space, so "." and ".." can arrive disguised,
  ; and RMDir/Delete read * and ? as a pattern.
  StrCpy $PayloadChar "${Name}" 1 -1
  StrCmp $PayloadChar "." payload_name_bad_${Tag}
  StrCmp $PayloadChar " " payload_name_bad_${Tag}
  StrCpy $PayloadIndex 0
payload_name_scan_${Tag}:
  StrCpy $PayloadChar "${Name}" 1 $PayloadIndex
  StrCmp $PayloadChar "" payload_name_done_${Tag}
  StrCmp $PayloadChar "\" payload_name_bad_${Tag}
  StrCmp $PayloadChar "/" payload_name_bad_${Tag}
  StrCmp $PayloadChar ":" payload_name_bad_${Tag}
  StrCmp $PayloadChar "*" payload_name_bad_${Tag}
  StrCmp $PayloadChar "?" payload_name_bad_${Tag}
  IntOp $PayloadIndex $PayloadIndex + 1
  Goto payload_name_scan_${Tag}
payload_name_bad_${Tag}:
  StrCpy $PayloadSafe 0
payload_name_done_${Tag}:
!macroend

; A tree path with ".." is not resolved before the profile test compares
; prefixes, so it would be decided as if it were another path. Sets $0 to 1
; when ${Root} holds one. Tag keeps the labels unique per insertion.
!macro FindTreeDots Tag Root
  StrCpy $0 0
  StrCpy $R9 0
find_tree_dots_${Tag}:
  StrCpy $R8 ${Root} 2 $R9
  StrCmp $R8 "" find_tree_dots_done_${Tag}
  StrCmp $R8 ".." find_tree_dots_found_${Tag}
  IntOp $R9 $R9 + 1
  Goto find_tree_dots_${Tag}
find_tree_dots_found_${Tag}:
  StrCpy $0 1
find_tree_dots_done_${Tag}:
!macroend

; Both places that refuse a ".." tree show this.
!macro TreeDotsMessage Path
  MessageBox MB_OK|MB_ICONSTOP \
    "The folder ${Path} contains two dots in a row, which this installer does not read as a path.$\r$\n$\r$\nName the folder to install into without them. Nothing was changed." \
    /SD IDOK
!macroend

; Refuses to write over an executable a running copy or another program holds.
; An interactive run lets the user close OrcaSlicer and retry without restarting
; the installer; a silent run has no one to ask and aborts with 2. Nothing has
; been changed at either call site yet. Tag keeps the labels unique.
!macro CheckExecutableWritable Path Tag
check_executable_${Tag}:
  ; A retry can find the file gone, which is not a locked executable.
  IfFileExists "${Path}" 0 check_executable_done_${Tag}
  ClearErrors
  FileOpen $9 "${Path}" a
  IfErrors check_executable_busy_${Tag}
  FileClose $9
  Goto check_executable_done_${Tag}
check_executable_busy_${Tag}:
  ; 2 says nothing was written. A silent run shows no message, so the exit
  ; code is the report.
  SetErrorLevel 2
  MessageBox MB_RETRYCANCEL|MB_ICONSTOP|MB_DEFBUTTON2 \
    "${Path} could not be opened for writing.$\r$\n$\r$\nIt is probably running, held by another program, or read-only. Close OrcaSlicer, then click Retry, or Cancel to stop. Nothing was changed." \
    /SD IDCANCEL IDRETRY check_executable_${Tag}
  Abort
check_executable_done_${Tag}:
!macroend

; The tree one uninstall record names, read in the current registry view: the
; InstallLocation value, else the default value the CPack-era installer wrote,
; else UninstallString with the quotes and the trailing \uninstall.exe removed.
; Only a whole directory is ever compared with another, never a prefix.
; A REG_EXPAND_SZ value keeps "%ProgramFiles%" until something expands it, and
; the tree $INSTDIR holds is already expanded, so this must expand it too.
!macro ReadRecordRootView Hive Out Tag
  ReadRegStr $RegRoot ${Hive} "${UNINST_KEY}" "InstallLocation"
  StrCmp $RegRoot "" 0 read_root_expand_${Tag}
  ReadRegStr $RegRoot ${Hive} "${LEGACY_KEY}" ""
  StrCmp $RegRoot "" 0 read_root_expand_${Tag}
  ReadRegStr $RegRoot ${Hive} "${UNINST_KEY}" "UninstallString"
  StrCmp $RegRoot "" read_root_view_done_${Tag}
  ExpandEnvStrings $RegTmp $RegRoot
  StrCpy $RegRoot $RegTmp

  ; UninstallString names the uninstaller, quoted by this installer.
  StrCpy $RegChar $RegRoot 1
  StrCmp $RegChar '"' 0 read_root_suffix_${Tag}
  StrCpy $RegChar $RegRoot 1 -1
  StrCmp $RegChar '"' 0 read_root_suffix_${Tag}
  StrLen $RegLen $RegRoot
  IntOp $RegLen $RegLen - 2
  StrCpy $RegRoot $RegRoot $RegLen 1

read_root_suffix_${Tag}:
  StrLen $RegLen $RegRoot
  IntCmp $RegLen 14 read_root_trim_${Tag} read_root_trim_${Tag}
  StrCpy $RegChar $RegRoot 14 -14
  StrCmp $RegChar "\uninstall.exe" 0 read_root_trim_${Tag}
  IntOp $RegLen $RegLen - 14
  StrCpy $RegRoot $RegRoot $RegLen
  Goto read_root_trim_${Tag}

read_root_expand_${Tag}:
  ExpandEnvStrings $RegTmp $RegRoot
  StrCpy $RegRoot $RegTmp

read_root_trim_${Tag}:
  !insertmacro TrimRoot $RegRoot ${Tag}t
  StrCmp $RegRoot "" read_root_view_done_${Tag}
  StrCpy ${Out} $RegRoot
read_root_view_done_${Tag}:
!macroend

; The record is asked for in both views, because every Windows installer of
; OrcaSlicer so far is a 32-bit program, and a 32-bit program writes under
; WOW6432Node. The view is left at 64. Tag keeps the labels apart per insertion.
!macro ReadRecordRoot Hive Out Tag
  StrCpy ${Out} ""
  SetRegView 64
  !insertmacro ReadRecordRootView ${Hive} ${Out} ${Tag}64
  StrCmp ${Out} "" 0 read_root_have_${Tag}
  SetRegView 32
  !insertmacro ReadRecordRootView ${Hive} ${Out} ${Tag}32
read_root_have_${Tag}:
  SetRegView 64
!macroend

; $MachineRoot is the tree a machine-wide record names, "" when there is none.
Function GetMachineRoot
  !insertmacro ReadRecordRoot HKLM $MachineRoot machine
FunctionEnd

; A CPack-era install recorded its tree only in LEGACY_KEY's default value,
; which every later install reads as a machine record and would retarget to.
; The value is this tree's when it names $INSTDIR exactly; one that names
; another tree belongs to that install and is left alone. Called once per
; registry view, because that installer was 32-bit and wrote under WOW6432Node.
!macro DeleteLegacyRoot Hive Tag
  ReadRegStr $RegRoot ${Hive} "${LEGACY_KEY}" ""
  StrCmp $RegRoot "" delete_legacy_done_${Tag}
  ExpandEnvStrings $RegTmp $RegRoot
  StrCpy $RegRoot $RegTmp
  !insertmacro TrimRoot $RegRoot ${Tag}t
  StrCmp $RegRoot $INSTDIR 0 delete_legacy_done_${Tag}
  DeleteRegValue ${Hive} "${LEGACY_KEY}" ""
delete_legacy_done_${Tag}:
!macroend

; Deletes the Apps & features key of the current view when it belongs to a tree
; this run replaced or to a tree that is no longer there: it names $INSTDIR, or
; the executable it names is gone. A key naming another tree that still holds
; the executable is left alone, because that install still runs and its entry is
; true. The caller sets the view, and the key is read and deleted in that view.
!macro DeleteStaleRecord Hive Tag
  StrCpy $R0 ""
  !insertmacro ReadRecordRootView ${Hive} $R0 ${Tag}
  StrCmp $R0 "" delete_stale_done_${Tag}
  StrCmp $R0 $INSTDIR delete_stale_now_${Tag}
  IfFileExists "$R0\${APP_EXE}" delete_stale_done_${Tag}
delete_stale_now_${Tag}:
  DeleteRegKey ${Hive} "${UNINST_KEY}"
delete_stale_done_${Tag}:
!macroend

; The Apps & features entry of the hive it is given. HKCU is not redirected
; between registry views, so a per-user entry is one write; an all-users entry
; stays in the 32-bit view, where every installer so far has written it. The
; values of DisplayIcon, InstallLocation and UninstallString do not change
; between releases.
!macro WriteAppsEntry Hive
  WriteRegStr   ${Hive} "${UNINST_KEY}" "DisplayName"         "${APP_NAME}"
  WriteRegStr   ${Hive} "${UNINST_KEY}" "DisplayVersion"      "${APP_VERSION}"
  WriteRegStr   ${Hive} "${UNINST_KEY}" "DisplayIcon"         "$INSTDIR\${APP_EXE}"
  WriteRegStr   ${Hive} "${UNINST_KEY}" "Publisher"           "SoftFever"
  WriteRegStr   ${Hive} "${UNINST_KEY}" "HelpLink"            "https://github.com/OrcaSlicer/OrcaSlicer"
  WriteRegStr   ${Hive} "${UNINST_KEY}" "URLInfoAbout"        "https://github.com/OrcaSlicer/OrcaSlicer"
  WriteRegStr   ${Hive} "${UNINST_KEY}" "InstallLocation"     "$INSTDIR"
  WriteRegStr   ${Hive} "${UNINST_KEY}" "UninstallString"     '"$INSTDIR\${UNINST_EXE}"'
  WriteRegStr   ${Hive} "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\${UNINST_EXE}" /S'
  WriteRegDWORD ${Hive} "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD ${Hive} "${UNINST_KEY}" "NoRepair" 1
!macroend

; $0 is 1 when this process holds an administrator token. $WINDIR is writable
; by administrators only, so a write there is the answer.
Function IsElevated
  StrCpy $0 0
  ClearErrors
  FileOpen $9 "$WINDIR\${APP_NAME}-elevation-test" w
  IfErrors is_elevated_done
  FileClose $9
  Delete "$WINDIR\${APP_NAME}-elevation-test"
  StrCpy $0 1
is_elevated_done:
FunctionEnd

; Sets $0 to 1 when $TreeProbe is inside this user's own profile, which is what makes
; an install per-user. LOCALAPPDATA counts as well: a redirected one sits outside the
; profile, and the default tree follows it. Any other tree is shared with the other
; accounts on the machine, so it is an all-users install. The folder decides, not the
; scope of the token, so a run and the elevated copy it starts agree unless the
; prompt took another account's credentials. A macro, not a function: installer and
; uninstaller code keep separate function tables, and this rule must be one rule.
!macro InUserProfile Tag
  StrCpy $0 0
  StrCpy $R0 "$PROFILE\"
  StrLen $R1 $R0
  StrCpy $R2 $TreeProbe $R1
  StrCmp $R2 $R0 in_profile_yes_${Tag}
  StrCpy $R0 "$LOCALAPPDATA\"
  StrLen $R1 $R0
  StrCpy $R2 $TreeProbe $R1
  StrCmp $R2 $R0 in_profile_yes_${Tag}
  Goto in_profile_done_${Tag}
in_profile_yes_${Tag}:
  StrCpy $0 1
in_profile_done_${Tag}:
!macroend

; Sets $AllUsers from the tree alone: inside this user's profile it is a per-user
; install, anywhere else it is an all-users one. A tree typed on the directory page
; is decided again by the same rule.
Function DecideScope
  StrCpy $TreeProbe $INSTDIR
  !insertmacro InUserProfile scope
  StrCpy $AllUsers 0
  StrCmp $0 "1" decide_scope_done
  StrCpy $AllUsers 1
decide_scope_done:
FunctionEnd

; $0 is 1 when a tree this user can write is at $INSTDIR, which means no token is
; needed to install into it. A tree that is not there yet is made for the probe
; and removed again when the probe fails, so a protected folder still answers no.
Function CanWriteInstDir
  StrCpy $0 0
  ClearErrors
  CreateDirectory "$INSTDIR"
  FileOpen $9 "$INSTDIR\${APP_NAME}-write-test" w
  IfErrors can_write_no
  FileClose $9
  Delete "$INSTDIR\${APP_NAME}-write-test"
  StrCpy $0 1
  Goto can_write_done
can_write_no:
  ; Only an empty directory goes, and only the one this probe may have made.
  RMDir "$INSTDIR"
can_write_done:
FunctionEnd

Function .onInit
  StrCpy $AllUsers 0
  StrCpy $TreeFromRecord 0
  StrCpy $RecordTree ""
  StrCpy $MachineTree ""
  StrCpy $OldRemoved 0
  StrCpy $InstallDone 0

  ; A caller names its tree with --tree-named, because NSIS strips /D= from
  ; $CMDLINE: without the marker a tree named as the default and a double-click
  ; look the same. Read once, here, before anything else uses $R0 and $R1.
  StrCpy $TreeNamed 0
  ${GetParameters} $R0
  StrCpy $R9 0
oninit_tree_named_find:
  StrCpy $R8 $R0 12 $R9
  StrCmp $R8 "" oninit_tree_named_done
  StrCmp $R8 "--tree-named" oninit_tree_named_set
  IntOp $R9 $R9 + 1
  Goto oninit_tree_named_find
oninit_tree_named_set:
  StrCpy $TreeNamed 1
oninit_tree_named_done:

  ; Set by a copy the folder page started elevated: the pages before it were
  ; already answered.
  StrCpy $SkipIntro 0
  StrCpy $FromFolderPage 0
  StrCpy $R9 0
oninit_skip_intro_find:
  StrCpy $R8 $R0 12 $R9
  StrCmp $R8 "" oninit_skip_intro_done
  StrCmp $R8 "--skip-intro" oninit_skip_intro_set
  IntOp $R9 $R9 + 1
  Goto oninit_skip_intro_find
oninit_skip_intro_set:
  StrCpy $SkipIntro 1
oninit_skip_intro_done:

  ; The helper names the tree this update replaces, which is its own tree. Naming
  ; it keeps the installer from falling back to another tree a record names, such
  ; as a second, live install. The value is quoted by the helper; a bare one ends
  ; at the next space.
  StrCpy $R9 0
oninit_uninstall_find:
  StrCpy $R8 $R0 12 $R9
  StrCmp $R8 "" oninit_uninstall_done
  StrCmp $R8 "--uninstall=" oninit_uninstall_set
  IntOp $R9 $R9 + 1
  Goto oninit_uninstall_find
oninit_uninstall_set:
  IntOp $R9 $R9 + 12
  StrCpy $R8 $R0 1 $R9
  StrCmp $R8 "$\"" oninit_uninstall_quoted
  StrCpy $OldTree ""
oninit_uninstall_bare:
  StrCpy $R7 $R0 1 $R9
  StrCmp $R7 "" oninit_uninstall_done
  StrCmp $R7 " " oninit_uninstall_done
  StrCpy $OldTree "$OldTree$R7"
  IntOp $R9 $R9 + 1
  Goto oninit_uninstall_bare
oninit_uninstall_quoted:
  IntOp $R9 $R9 + 1
  StrCpy $OldTree ""
oninit_uninstall_quote_loop:
  StrCpy $R7 $R0 1 $R9
  StrCmp $R7 "" oninit_uninstall_done
  StrCmp $R7 "$\"" oninit_uninstall_done
  StrCpy $OldTree "$OldTree$R7"
  IntOp $R9 $R9 + 1
  Goto oninit_uninstall_quote_loop
oninit_uninstall_done:

  ; /AllUsers and /CurrentUser set the starting tree of a new install; the last
  ; one wins.
  StrCpy $ScopeSwitch -1
  StrCpy $R9 0
oninit_scope_find:
  StrCpy $R8 $R0 9 $R9
  StrCmp $R8 "" oninit_scope_done
  StrCmp $R8 "/AllUsers" oninit_scope_all
  StrCpy $R8 $R0 12 $R9
  StrCmp $R8 "/CurrentUser" oninit_scope_current
  IntOp $R9 $R9 + 1
  Goto oninit_scope_find
oninit_scope_all:
  StrCpy $ScopeSwitch 1
  IntOp $R9 $R9 + 1
  Goto oninit_scope_find
oninit_scope_current:
  StrCpy $ScopeSwitch 0
  IntOp $R9 $R9 + 1
  Goto oninit_scope_find
oninit_scope_done:

  ; A double-click lands on the per-user default. A record that names another
  ; tree is taken instead, this user's own record first and then the machine's:
  ; a second copy beside a live install would be a second OrcaSlicer in Apps &
  ; features, and the entry it would overwrite is the one that install relies
  ; on. A tree the caller named is never retargeted.
  !insertmacro TrimRoot $INSTDIR init

  ; Read after the tree is settled. The record is read even when the caller
  ; named a tree, because it names the copy this run removes before installing
  ; the new one. It only moves $INSTDIR when the caller named none.
  Call GetMachineRoot
  ; Both records can name a live install at once, and the gate below keeps
  ; either tree, so the machine one is recorded on its own.
  StrCmp $MachineRoot "" oninit_machine_tree_done
  IfFileExists "$MachineRoot\${APP_EXE}" 0 oninit_machine_tree_done
  StrCpy $MachineTree $MachineRoot
oninit_machine_tree_done:

  ; This user's own record is only followed when its tree is in this user's
  ; profile. The record is user-writable, and a tree outside the profile would
  ; make this run all-users: it would then elevate and write there with the
  ; administrator token.
  StrCpy $TreeProbe ""
  ReadRegStr $TreeProbe HKCU "${UNINST_KEY}" "InstallLocation"
  !insertmacro TrimRoot $TreeProbe init_user
  StrCmp $TreeProbe "" oninit_record_machine
  !insertmacro InUserProfile record
  StrCmp $0 "1" 0 oninit_record_machine
  IfFileExists "$TreeProbe\${APP_EXE}" 0 oninit_record_machine
  ; Where the record points is the tree this run may remove, whether or not the
  ; caller named a tree of its own.
  StrCpy $RecordTree $TreeProbe
  ; The helper names the old tree itself; the record must not replace it.
  StrCmp $OldTree "" 0 oninit_record_user_named
  StrCpy $OldTree $TreeProbe
oninit_record_user_named:
  StrCmp $TreeNamed "1" oninit_tree_known
  StrCmp $INSTDIR "${PER_USER_DIR}" 0 oninit_tree_known
  StrCpy $INSTDIR $TreeProbe
  StrCpy $TreeFromRecord 1
  Goto oninit_tree_known

oninit_record_machine:
  StrCmp $MachineTree "" oninit_tree_known
  StrCpy $RecordTree $MachineTree
  StrCmp $OldTree "" 0 oninit_record_machine_named
  StrCpy $OldTree $MachineTree
oninit_record_machine_named:
  StrCmp $TreeNamed "1" oninit_tree_known
  StrCmp $INSTDIR "${PER_USER_DIR}" 0 oninit_tree_known
  StrCpy $INSTDIR $MachineTree
  StrCpy $TreeFromRecord 1
oninit_tree_known:

  ; Only a tree a record names holds an install this program may remove. A tree
  ; the helper passed in --uninstall that no record names belongs to someone
  ; else, and an unrecorded tree must never be removed from under it. Either
  ; record's tree is recorded: a per-user and an all-users install can both be
  ; live, and an update of either removes the one it names.
  StrCmp $OldTree $RecordTree oninit_old_recorded
  StrCmp $OldTree $MachineTree oninit_old_recorded
  StrCpy $OldTree ""
oninit_old_recorded:

  ; This covers the default, /D= and a record. A folder typed on the page is
  ; checked by VerifyInstallDir.
  !insertmacro FindTreeDots init $INSTDIR
  StrCmp $0 "1" 0 oninit_dots_done
  SetErrorLevel 2
  !insertmacro TreeDotsMessage $INSTDIR
  Abort
oninit_dots_done:

  ; 1 when the caller's order or a record decides the tree: an uninstall record
  ; named it, the caller named it with /D= or --tree-named, or /D= moved it off
  ; the default. No switch moves such a tree, because an upgrade stays in the tree
  ; its record names - a second copy would sit beside the first - and a tree the
  ; caller named is used as given.
  StrCpy $TreeCalled 0
  StrCmp $TreeFromRecord "1" oninit_tree_called
  StrCmp $TreeNamed "1" oninit_tree_called
  StrCmp $INSTDIR "${PER_USER_DIR}" 0 oninit_tree_called
  Goto oninit_tree_called_done
oninit_tree_called:
  StrCpy $TreeCalled 1
oninit_tree_called_done:

  ; /AllUsers moves a new install to the all-users tree and /CurrentUser to the
  ; per-user one; neither touches a tree the caller or a record chose. $ScopeSwitch
  ; is 1 for /AllUsers, 0 for /CurrentUser.
  StrCmp $ScopeSwitch "-1" oninit_switch_done
  StrCmp $TreeCalled "1" oninit_switch_done
  StrCmp $ScopeSwitch "1" oninit_switch_all
  StrCpy $INSTDIR "${PER_USER_DIR}"
  Goto oninit_switch_done
oninit_switch_all:
  StrCpy $INSTDIR "${ALL_USERS_DIR}"
oninit_switch_done:

  ; A silent run that already holds the administrator token - winget run by
  ; Intune or SCCM as SYSTEM - is installing for the machine. The per-user
  ; default would land in that account's profile, where no user sees it. An
  ; interactive run keeps the per-user default: its folder page shows the scope
  ; and the user chooses.
  StrCmp $ScopeSwitch "-1" oninit_deploy_default_done
  StrCmp $TreeCalled "1" oninit_deploy_default_done
  IfSilent 0 oninit_deploy_default_done
  Call IsElevated
  StrCmp $0 "1" 0 oninit_deploy_default_done
  StrCpy $INSTDIR "${ALL_USERS_DIR}"
oninit_deploy_default_done:

  ; The tree this run starts on. VerifyInstallDir confirms a folder the user
  ; types, but not one the caller or a record already named.
  StrCpy $StartTree $INSTDIR

  ; The old copy this run removes. It is trimmed and scanned like the target,
  ; because the uninstaller runs from it.
  StrCpy $OldNeedsToken 0
  StrCmp $OldTree "" oninit_old_done
  !insertmacro TrimRoot $OldTree old_trim
  ; A tree the machine record names was installed with the administrator token:
  ; the CPack installer always asked for it, so its uninstaller requires it even
  ; when the folder sits inside this user's profile. This is decided before the
  ; target check below: when the record names the target, the section runs that
  ; uninstaller from $INSTDIR and needs the token just the same.
  StrCmp $OldTree $MachineTree 0 oninit_old_token_by_folder
  IfFileExists "$OldTree\${UNINST_EXE}" 0 oninit_old_done
  StrCpy $OldNeedsToken 1
oninit_old_token_by_folder:
  StrCmp $OldTree $INSTDIR oninit_old_done
  !insertmacro FindTreeDots old $OldTree
  StrCmp $0 "1" 0 oninit_old_dots_done
  SetErrorLevel 2
  !insertmacro TreeDotsMessage $OldTree
  Abort
oninit_old_dots_done:
  IfFileExists "$OldTree\${APP_EXE}" 0 oninit_old_done
  StrCpy $TreeProbe $OldTree
  !insertmacro InUserProfile old_token
  StrCmp $0 "1" oninit_old_done
  IfFileExists "$OldTree\${UNINST_EXE}" 0 oninit_old_done
  StrCpy $OldNeedsToken 1
oninit_old_done:

  ; The scope follows the folder. A tree inside this user's profile is a per-user
  ; install: the user's own hive and the user's own shortcuts, no token. Any
  ; other tree - Program Files, or a /D= somewhere shared - is an all-users
  ; install, and it needs the administrator token to write the machine hive.
  Call DecideScope
  Call ElevateIfNeeded
  Call ApplyScopeContext
FunctionEnd

; Takes the administrator token for $INSTDIR when it is needed and this process
; does not hold one: starts an elevated copy of itself with the same arguments and
; leaves, waiting for that copy to end. Called from .onInit, and again when the
; directory page hands over a tree that needs a token.
Function ElevateIfNeeded
  StrCmp $AllUsers "1" elevate_wanted
  ; A machine-wide copy must be removed with the token even when the new target
  ; is per-user.
  StrCmp $OldNeedsToken "1" elevate_wanted
  ; A per-user tree the user cannot write still needs the token to install into;
  ; it stays a per-user install either way.
  Call CanWriteInstDir
  StrCmp $0 "1" elevate_done

elevate_wanted:
  Call IsElevated
  StrCmp $0 "1" elevate_done

  ; This process cannot write the machine hive, so it starts an elevated copy of
  ; itself with the same arguments and leaves. /D= is not part of $CMDLINE, so
  ; the tree it chose is added back, last and unquoted, as NSIS requires.
  ; --tree-named says the tree is already chosen, so the elevated copy neither
  ; retargets it to a record nor takes a switch. A copy started from the folder
  ; page also skips the two pages before it.
  ${GetParameters} $R0
  StrCpy $R0 '$R0 --tree-named'
  StrCmp $FromFolderPage "1" 0 elevate_args_done
  StrCpy $R0 '$R0 --skip-intro'
elevate_args_done:
  StrCpy $2 "$EXEPATH"
  StrCpy $3 '$R0 /D=$INSTDIR'

  ; SHELLEXECUTEINFOW, 60 bytes in this 32-bit program: SEE_MASK_NOCLOSEPROCESS
  ; and SEE_MASK_FLAG_NO_UI, the "runas" verb, SW_SHOWNORMAL. The handle of the
  ; elevated copy is what this one waits on, so nothing has to be written to a
  ; folder both accounts can reach: the prompt may take another account's
  ; credentials, and that account's $TEMP is not this one's.
  System::Call '*(i 60, i 0x440, p $HWNDPARENT, t "runas", t r2, t r3, p 0, i 1, p 0, p 0, p 0, p 0, p 0, p 0, p 0) p .r1'
  System::Call 'shell32::ShellExecuteExW(p r1) i .r0'
  StrCmp $0 "0" elevate_declined_free
  ; hProcess is the 15th field.
  System::Call '*$1(i, i, i, i, i, i, i, i, i, i, i, i, i, i, p .r4)'
  System::Free $1
  StrCmp $4 "0" elevate_lost

  ; This one exits with the code the elevated copy exits with: a caller that
  ; started this installer gets the result of the install, not an early "handed
  ; off". The window is hidden while it waits, and the elevated copy has its own.
  HideWindow
  System::Call 'kernel32::WaitForSingleObject(p r4, i -1) i .r5'
  StrCmp $5 "0" 0 elevate_lost_close
  System::Call 'kernel32::GetExitCodeProcess(p r4, *i .r6)'
  System::Call 'kernel32::CloseHandle(p r4)'
  ; -1 means "no level set" to SetErrorLevel, so a killed copy would read as 0.
  StrCmp $6 "-1" 0 +2
  StrCpy $6 4
  SetErrorLevel $6
  Quit

elevate_lost_close:
  System::Call 'kernel32::CloseHandle(p r4)'
elevate_lost:
  ; The elevated copy started but cannot be followed, so what it did is unknown.
  SetErrorLevel 4
  Quit

elevate_declined_free:
  System::Free $1
elevate_declined:
  ; A declined prompt has changed nothing.
  SetErrorLevel 2
  MessageBox MB_OK|MB_ICONSTOP \
    "Administrator rights were declined, so nothing was changed.$\r$\n$\r$\nRun the installer again and allow it when Windows asks." \
    /SD IDOK
  Abort

elevate_done:
FunctionEnd

; Runs when the directory page is left. The folder chosen here is the whole
; scope decision, so it is decided again: one outside the profile is an
; all-users install, and one this user cannot write needs the token whatever the
; scope is. Either hands over to an elevated copy, as .onInit does, instead of
; stopping the wizard. It also asks before writing into a folder that is not
; empty and holds no OrcaSlicer, because the payload's names replace what is
; there. A silent run has no page and names its tree on the command line, so
; this never runs there.
Function VerifyInstallDir
  ; A folder typed here was not scanned in .onInit.
  !insertmacro FindTreeDots verify_dir $INSTDIR
  StrCmp $0 "1" 0 verify_dir_dots_done
  !insertmacro TreeDotsMessage $INSTDIR
  Abort
verify_dir_dots_done:

  Call DecideScope
  Call ApplyScopeContext

  ; The line above the field says what a shared folder means, but the user may
  ; have typed one without reading it. Ask before the token, and only for a
  ; folder this page changed: the tree the run started on is not a choice made
  ; here, so an unchanged starting folder is not asked about again.
  StrCmp $AllUsers "1" 0 verify_dir_scope_ok
  !insertmacro TrimRoot $INSTDIR verify_scope
  StrCmp $INSTDIR $StartTree verify_dir_scope_ok
  MessageBox MB_YESNO|MB_ICONEXCLAMATION \
    "$INSTDIR is outside your own profile, so OrcaSlicer will be installed for all users on this computer. That needs administrator rights, and each update asks for them again. Only install here if administrators control this folder.$\r$\n$\r$\nInstall for all users here?" \
    /SD IDYES IDYES verify_dir_scope_ok
  Abort
verify_dir_scope_ok:

  StrCpy $FromFolderPage 1
  Call ElevateIfNeeded
  StrCpy $FromFolderPage 0

  IfFileExists "$INSTDIR\${APP_EXE}" verify_dir_done
  FindFirst $0 $1 "$INSTDIR\*.*"
verify_dir_scan:
  StrCmp $1 "" verify_dir_empty
  StrCmp $1 "." verify_dir_next
  StrCmp $1 ".." verify_dir_next
  FindClose $0
  MessageBox MB_YESNO|MB_ICONEXCLAMATION \
    "$INSTDIR is not empty, and it holds no OrcaSlicer install. Files and folders there with the same names as OrcaSlicer's are replaced, and removed again when OrcaSlicer is uninstalled.$\r$\n$\r$\nInstall here anyway?" \
    /SD IDNO IDYES verify_dir_done
  Abort
verify_dir_next:
  FindNext $0 $1
  Goto verify_dir_scan
verify_dir_empty:
  FindClose $0
verify_dir_done:
FunctionEnd

Function DirPageShow
  StrCmp $SkipIntro "1" 0 dir_page_show_done
  GetDlgItem $0 $HWNDPARENT 3
  EnableWindow $0 0
dir_page_show_done:
FunctionEnd

; Abort in a page's pre function skips the page.
Function SkipIntroPage
  StrCmp $SkipIntro "1" 0 skip_intro_show
  Abort
skip_intro_show:
FunctionEnd

; A wizard the user closes without finishing still gives the copy that waits an
; exit code. After the old copy is removed, a cancelled run leaves no application,
; so it is not the "nothing was written" code. MUI2 calls this from its own
; .onUserAbort.
Function OnInstallAbort
  StrCmp $InstallDone "1" on_user_abort_done
  StrCmp $OldRemoved "1" 0 on_user_abort_none
  SetErrorLevel 3
  Goto on_user_abort_done
on_user_abort_none:
  SetErrorLevel 2
on_user_abort_done:
FunctionEnd

; The shortcuts follow the scope: a per-user install puts them in this user's
; own profile, an all-users install in the all-users one.
Function ApplyScopeContext
  SetShellVarContext current
  StrCmp $AllUsers "0" apply_scope_done
  SetShellVarContext all
apply_scope_done:
FunctionEnd

Section "!${APP_NAME}"
  ; An installer that starts while OrcaSlicer runs from $INSTDIR would write
  ; over a mapped executable, and Windows refuses that, so the extraction would
  ; stop partway. The probe opens the executable for appending and closes it
  ; untouched: "a" preserves the contents ("w" would destroy them), and
  ; Windows refuses to open a mapped executable for writing. A rename probe
  ; would not tell, because Windows lets a running executable be renamed. It
  ; closes the window between the helper's own process check and the UAC
  ; consent. An interactive run can retry after closing OrcaSlicer.
  !insertmacro CheckExecutableWritable $INSTDIR\${APP_EXE} target

  ; Whether this run replaces a copy, and whether a desktop shortcut was there:
  ; the old uninstaller below removes the shortcuts, and this run writes them
  ; again. An upgrade keeps the desktop shortcut only when it existed, so one
  ; the user removed does not come back after every update. Both shell contexts
  ; are checked: a CPack-era install ran elevated and used the all-users desktop
  ; wherever its tree sat.
  StrCpy $IsUpgrade 0
  StrCmp $OldTree "" upgrade_check_target
  StrCpy $IsUpgrade 1
  Goto upgrade_known
upgrade_check_target:
  IfFileExists "$INSTDIR\${APP_EXE}" 0 upgrade_known
  StrCpy $IsUpgrade 1
upgrade_known:

  StrCpy $HadDesktopShortcut 0
  SetShellVarContext all
  IfFileExists "$DESKTOP\${APP_NAME}.lnk" desktop_shortcut_found
  SetShellVarContext current
  IfFileExists "$DESKTOP\${APP_NAME}.lnk" desktop_shortcut_found
  Goto desktop_shortcut_known
desktop_shortcut_found:
  StrCpy $HadDesktopShortcut 1
desktop_shortcut_known:
  Call ApplyScopeContext

  ; Every run replaces the old copy from scratch. The recorded tree this run
  ; replaces is removed first when it differs from the target, then the target's
  ; own copy. The uninstaller keeps data_dir and removes the shortcuts and the
  ; entry; the install writes them again below.
  ;
  ; _?= makes the uninstaller run in place instead of copying itself to $TEMP
  ; and returning at once, so ExecWait really waits for the removal. It runs
  ; from the tree it removes, so it cannot delete its own executable; that is
  ; deleted here, after it returns.
  StrCmp $OldTree "" uninstall_target
  StrCmp $OldTree $INSTDIR uninstall_target
  IfFileExists "$OldTree\${APP_EXE}" 0 uninstall_target
  IfFileExists "$OldTree\${UNINST_EXE}" 0 uninstall_target
  ; The same append-open probe as the target's above: Windows refuses to open
  ; a mapped executable for writing, and the uninstaller would stop partway.
  !insertmacro CheckExecutableWritable $OldTree\${APP_EXE} old
  ClearErrors
  ExecWait '"$OldTree\${UNINST_EXE}" /S _?=$OldTree' $0
  IfErrors uninstall_old_blocked
  StrCmp $0 "0" 0 uninstall_old_failed
  ; An uninstaller can exit 0 and still leave the executable, when a running
  ; copy or a scanner holds it.
  IfFileExists "$OldTree\${APP_EXE}" uninstall_old_failed
  Delete "$OldTree\${UNINST_EXE}"
  ; Only an empty folder goes: data_dir keeps the tree alive until it is moved.
  RMDir "$OldTree"
  StrCpy $OldRemoved 1
  Goto uninstall_target

uninstall_target:
  ; Only a tree a record names is uninstalled, so the installer never runs
  ; another folder's uninstall.exe. Either record's tree counts, because a
  ; per-user and an all-users install can both be live; with no record at all
  ; neither tree matches and the tree is left alone.
  StrCmp $INSTDIR $RecordTree uninstall_target_recorded
  StrCmp $INSTDIR $MachineTree uninstall_target_recorded
  Goto uninstalled
uninstall_target_recorded:
  IfFileExists "$INSTDIR\${APP_EXE}" 0 uninstalled
  IfFileExists "$INSTDIR\${UNINST_EXE}" 0 uninstalled
  ClearErrors
  ExecWait '"$INSTDIR\${UNINST_EXE}" /S _?=$INSTDIR' $0
  IfErrors uninstall_target_blocked
  StrCmp $0 "0" 0 uninstall_target_failed
  IfFileExists "$INSTDIR\${APP_EXE}" uninstall_target_failed
  Delete "$INSTDIR\${UNINST_EXE}"
  StrCpy $OldRemoved 1
  Goto uninstalled

uninstall_old_blocked:
  ; It could not start, so the copy in that tree is untouched.
  SetErrorLevel 2
  MessageBox MB_OK|MB_ICONSTOP \
    "The existing OrcaSlicer copy in $OldTree could not be started to remove it.$\r$\n$\r$\nClose OrcaSlicer, then run the installer again. Nothing was changed." \
    /SD IDOK
  Abort

uninstall_old_failed:
  ; It started, so some of that copy's files may already be gone: the tree is
  ; not in the state a "nothing was changed" message describes.
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP \
    "The existing OrcaSlicer copy in $OldTree could not be removed completely, and the new version was not installed.$\r$\n$\r$\nClose any OrcaSlicer window, then run the installer again." \
    /SD IDOK
  Abort

uninstall_target_blocked:
  ; A copy that cannot run leaves the tree as it was, but a run that already
  ; removed the old tree has still changed the machine, so it is not code 2.
  StrCmp $OldRemoved "1" 0 uninstall_target_blocked_kept
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP \
    "The previous OrcaSlicer copy in $OldTree was already removed, and the copy in $INSTDIR could not be started to remove it.$\r$\n$\r$\nClose OrcaSlicer, then run the installer again. The new version is not installed." \
    /SD IDOK
  Abort
uninstall_target_blocked_kept:
  SetErrorLevel 2
  MessageBox MB_OK|MB_ICONSTOP \
    "The previous OrcaSlicer copy in $INSTDIR could not be started to remove it.$\r$\n$\r$\nClose OrcaSlicer, then run the installer again. Nothing was changed." \
    /SD IDOK
  Abort

uninstall_target_failed:
  ; A copy that stopped after its files went is not a clean "nothing was
  ; changed": the tree may be half gone, and the new one is not in place.
  IfFileExists "$INSTDIR\${APP_EXE}" 0 uninstall_target_partly
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP \
    "The previous OrcaSlicer copy in $INSTDIR could not be removed completely, and the new version was not installed.$\r$\n$\r$\nClose any OrcaSlicer window, then run the installer again." \
    /SD IDOK
  Abort
uninstall_target_partly:
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP \
    "The previous OrcaSlicer copy in $INSTDIR was partly removed and the new version was not installed. Run the installer again." \
    /SD IDOK
  Abort

uninstalled:
  CreateDirectory "$INSTDIR"

  ; A move from another tree carries the user's data across, so the install the
  ; user replaces keeps its settings. The rename is instant on one drive; across
  ; drives the folder is made and copied into, and a copy that fails leaves the
  ; old folder where it is.
  StrCmp $OldTree "" uninstalled_carried
  StrCmp $OldTree $INSTDIR uninstalled_carried
  IfFileExists "$OldTree\data_dir" 0 uninstalled_carried
  IfFileExists "$INSTDIR\data_dir" uninstalled_carried
  ClearErrors
  Rename "$OldTree\data_dir" "$INSTDIR\data_dir"
  IfErrors 0 uninstalled_carried
  ClearErrors
  CreateDirectory "$INSTDIR\data_dir"
  CopyFiles /SILENT "$OldTree\data_dir\*.*" "$INSTDIR\data_dir"
uninstalled_carried:

  ; A stage or an .old tree left by an older build's swap is cleared first.
  ; This run writes neither, and anything that cannot be cleared stops the
  ; install before the payload goes into the tree.
  RMDir /r "$INSTDIR\.stage"
  IfFileExists "$INSTDIR\.stage\*.*" old_stuck
  RMDir /r "$INSTDIR\.old"
  IfFileExists "$INSTDIR\.old\*.*" old_stuck

  ; The payload goes straight into the tree, with the executable left for last
  ; so the tree never becomes runnable half-written and a failure leaves no
  ; executable behind. A write that cannot overwrite a file leaves the error
  ; flag set for the test below instead of stopping the run with a dialog.
  SetOutPath "$INSTDIR"
  ClearErrors
  SetOverwrite try
  ; The names the uninstaller removes were written at build time from the stage,
  ; so the list holds the payload and nothing else in the folder. It goes in
  ; first, so a run that stops partway is already described.
  File "/oname=.payload" "${PAYLOAD_LIST}"
  !delfile "${PAYLOAD_LIST}"
  IfErrors install_failed
  ClearErrors
  File /r /x ${APP_EXE} "${STAGE}\*.*"
  IfErrors install_failed
  ClearErrors
  File "/oname=${APP_EXE}" "${STAGE}\${APP_EXE}"
  IfErrors install_failed
  SetOverwrite on
  IfFileExists "$INSTDIR\${APP_EXE}" 0 install_failed

  ; Written after the payload, so a failed extraction never leaves an
  ; uninstaller that names a half-written tree.
  WriteUninstaller "$INSTDIR\${UNINST_EXE}"
  IfErrors install_failed

  ; SetOutPath made the tree the working directory; leave it, so this process
  ; holds no handle on the folder.
  SetOutPath "$TEMP"

installed:

  ; The shortcuts go in this user's profile for a per-user install and the
  ; all-users one otherwise; .onInit set the context either way.
  CreateDirectory "$SMPROGRAMS\${APP_NAME}"
  CreateShortCut "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}"
  ; An upgrade keeps the desktop shortcut only when it was there before: the old
  ; uninstaller removed it, and recreating it would undo the user's removal.
  StrCmp $IsUpgrade "1" 0 installed_desktop
  StrCmp $HadDesktopShortcut "1" 0 installed_desktop_done
installed_desktop:
  CreateShortCut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\${APP_EXE}"
installed_desktop_done:
  ; No uninstall shortcut: Windows recommends that users uninstall from Settings
  ; > Apps. The 2.5.x installer's own Uninstall.lnk is deleted here, or it would
  ; sit beside the new entry, and would be left behind after an uninstall. The
  ; one an earlier build of this branch wrote goes too.
  Delete "$SMPROGRAMS\${APP_NAME}\Uninstall.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk"

  ; An Apps & features entry that names a tree this run replaced, or a tree that
  ; is gone, would be a second OrcaSlicer in the installed-apps list. This user's
  ; own hive is swept first, for either scope, because HKCU is not redirected
  ; between registry views. The CPack-era value that named this tree is this
  ; tree's record too and goes for the same reason: the next update and the next
  ; uninstall must read this install's record, not that one.
  !insertmacro DeleteStaleRecord HKCU install_hkcu

  StrCmp $AllUsers "1" installed_machine installed_user

installed_machine:
  SetRegView 64
  !insertmacro DeleteStaleRecord HKLM install_hklm64
  !insertmacro DeleteLegacyRoot HKLM install64
  SetRegView 32
  !insertmacro DeleteStaleRecord HKLM install_hklm32
  !insertmacro DeleteLegacyRoot HKLM install32

  ; The entry itself goes in the 32-bit view, where every installer so far has
  ; written it: CPack's NSIS installer is a 32-bit program and never calls
  ; SetRegView. The same key name is what makes an upgrade rewrite that entry
  ; instead of adding a second one beside it, whichever of the two wrote first.
  !insertmacro WriteAppsEntry HKLM
  SetRegView 64
  Goto installed_written

installed_user:
  ; A per-user install writes this user's own hive, which Windows does not
  ; redirect between registry views, so no view has to be set.
  !insertmacro WriteAppsEntry HKCU
installed_written:

  SetErrorLevel 0
  StrCpy $InstallDone 1
  Goto section_done

install_failed:
  ; The extraction started, so the tree may already hold part of the payload;
  ; the executable is written last, which is why it is not installed either way.
  StrCmp $OldRemoved "1" 0 install_failed_kept
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP \
    "OrcaSlicer could not be written to $INSTDIR.$\r$\n$\r$\nThe previous version was already removed, so OrcaSlicer is not installed now. Run the installer again." \
    /SD IDOK
  Abort
install_failed_kept:
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP \
    "OrcaSlicer could not be written to $INSTDIR.$\r$\n$\r$\nPart of the new files may be there, but OrcaSlicer is not installed. Run the installer again." \
    /SD IDOK
  Abort

old_stuck:
  ; A stage or .old tree left by an older build could not be cleared. If this
  ; run removed the copy, the new one is still not in place either.
  StrCmp $OldRemoved "1" 0 old_stuck_kept
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP \
    "A previous install left files in $INSTDIR\.stage or $INSTDIR\.old that could not be removed.$\r$\n$\r$\nThe previous version is gone and the new one is not installed. Run the installer again." \
    /SD IDOK
  Abort
old_stuck_kept:
  SetErrorLevel 2
  MessageBox MB_OK|MB_ICONSTOP \
    "A previous install left files in $INSTDIR\.stage or $INSTDIR\.old that could not be removed.$\r$\n$\r$\nThis run changed nothing. If OrcaSlicer does not start, install it again from the release page." \
    /SD IDOK
  Abort

section_done:
SectionEnd

; IsElevated for uninstaller code, which cannot call installer functions.
Function un.IsElevated
  StrCpy $0 0
  ClearErrors
  FileOpen $9 "$WINDIR\${APP_NAME}-uninstall-elevation-test" w
  IfErrors un_is_elevated_done
  FileClose $9
  Delete "$WINDIR\${APP_NAME}-uninstall-elevation-test"
  StrCpy $0 1
un_is_elevated_done:
FunctionEnd

; The same root for uninstaller code, which cannot call installer functions.
Function un.GetMachineRoot
  !insertmacro ReadRecordRoot HKLM $MachineRoot un_machine
FunctionEnd

Function un.onInit
  ; $INSTDIR in an uninstaller is the directory the uninstaller sits in, so the
  ; tree is known; where it is decides the scope, and the scope decides the
  ; shortcut context.
  SetShellVarContext current
  !insertmacro TrimRoot $INSTDIR un

  ; A tree inside this user's profile is a per-user install, and removing it
  ; needs no token.
  StrCpy $TreeProbe $INSTDIR
  !insertmacro InUserProfile uninstall
  StrCmp $0 "1" un_scope_done

  ; Any other tree is shared, but only a record that names this tree makes it
  ; this copy's entry and shortcuts to remove. Removing that entry needs
  ; administrator rights and this program carries the installer's as-invoker
  ; manifest, so an unelevated run hands over to an elevated copy of itself. A
  ; record naming another tree says nothing about this one: taking it for this
  ; tree would delete that install's shortcuts and Apps & features entry while
  ; removing this one.
  Call un.GetMachineRoot
  StrCmp $MachineRoot $INSTDIR un_scope_all
  Goto un_scope_done

un_scope_all:
  SetShellVarContext all
  Call un.IsElevated
  StrCmp $0 "1" un_scope_done
  IfSilent un_silent_elevate
  ClearErrors
  ExecShell "runas" "$INSTDIR\${UNINST_EXE}" "" SW_SHOWNORMAL
  IfErrors un_needs_admin
  Quit

un_silent_elevate:
  ; A quiet uninstall has no window to explain a refusal in, and winget runs
  ; QuietUninstallString from a normal shell. Take the token the way the
  ; installer does, wait for the elevated copy, and relay its exit code.
  ; $EXEPATH, not the uninstaller in the tree: this process is the copy NSIS made
  ; in $TEMP, because a caller that runs the uninstaller without _?= gets one, and
  ; an elevated copy started from the tree would run in place there and could not
  ; delete its own executable. Started from $TEMP with the same _?=, the elevated
  ; copy removes the payload and the uninstaller, and the folder when nothing is
  ; kept in it.
  StrCpy $2 "$EXEPATH"
  StrCpy $3 "/S _?=$INSTDIR"
  ; No un. prefix on the plug-in: the un. name of this function picks the
  ; uninstaller's copy, and the compiler inserts un.Initialize_____Plugins.
  System::Call '*(i 60, i 0x440, p $HWNDPARENT, t "runas", t r2, t r3, p 0, i 1, p 0, p 0, p 0, p 0, p 0, p 0, p 0) p .r1'
  System::Call 'shell32::ShellExecuteExW(p r1) i .r0'
  StrCmp $0 "0" un_silent_declined_free
  ; hProcess is the 15th field.
  System::Call '*$1(i, i, i, i, i, i, i, i, i, i, i, i, i, i, p .r4)'
  System::Free $1
  StrCmp $4 "0" un_silent_lost
  HideWindow
  System::Call 'kernel32::WaitForSingleObject(p r4, i -1) i .r5'
  StrCmp $5 "0" 0 un_silent_lost_close
  StrCpy $6 1
  System::Call 'kernel32::GetExitCodeProcess(p r4, *i .r6)'
  System::Call 'kernel32::CloseHandle(p r4)'
  ; -1 means "no level set" to SetErrorLevel, so a killed copy would read as 0.
  StrCmp $6 "-1" un_silent_killed
  Goto un_silent_exit
un_silent_killed:
  StrCpy $6 1
un_silent_exit:
  SetErrorLevel $6
  Quit

un_silent_lost_close:
  System::Call 'kernel32::CloseHandle(p r4)'
un_silent_lost:
  SetErrorLevel 1
  Quit

un_silent_declined_free:
  System::Free $1
un_silent_declined:
  ; A declined prompt changed nothing.
  SetErrorLevel 1
  Quit

un_needs_admin:
  SetErrorLevel 1
  MessageBox MB_OK|MB_ICONSTOP \
    "Uninstalling the all-users install needs administrator rights.$\r$\n$\r$\nRun uninstall.exe in the OrcaSlicer folder as an administrator." \
    /SD IDOK
  Quit

un_scope_done:
FunctionEnd

Section "Uninstall"
  ; A stage or an .old tree left by an older build's swap is this installer's
  ; too.
  RMDir /r "$INSTDIR\.stage"
  RMDir /r "$INSTDIR\.old"

  ; Only the names the installed payload listed are removed: a data_dir folder
  ; or a file the user keeps in the tree is not the uninstaller's. The list is
  ; made from the stage when the installer was built; a tree without one
  ; removes everything but data_dir.
  StrCpy $PayloadLeft 0
  IfFileExists "$INSTDIR\.payload" 0 un_no_payload
  FileOpen $9 "$INSTDIR\.payload" r
  IfErrors un_no_payload
  un_payload_loop:
    FileRead $9 $R1
    StrCmp $R1 "" un_payload_done
    ${TrimNewLines} $R1 $R1
    StrCmp $R1 "" un_payload_loop
    !insertmacro CheckPayloadName $R1 un_payload
    StrCmp $PayloadSafe "0" un_payload_loop
    RMDir /r "$INSTDIR\$R1"
    Delete "$INSTDIR\$R1"
    ; An uninstaller running in place with _?= cannot be removed here, and does
    ; not count as left behind; the copy the silent path elevates from $TEMP is
    ; deleted by the two lines above.
    StrCmp $R1 "${UNINST_EXE}" un_payload_loop
    IfFileExists "$INSTDIR\$R1" un_payload_left
    IfFileExists "$INSTDIR\$R1\*.*" un_payload_left
    Goto un_payload_loop
  un_payload_left:
    StrCpy $PayloadLeft 1
    Goto un_payload_loop
  un_payload_done:
  FileClose $9
  ; A list with a name still in the tree stays, so a rerun removes what is left
  ; and not the user's files: without it, the fallback removes everything but
  ; data_dir.
  StrCmp $PayloadLeft "0" 0 un_tree_done
  Delete "$INSTDIR\.payload"
  Goto un_tree_done

un_no_payload:
  ; Collected before deleting, because removing entries while the folder is
  ; enumerated can skip some.
  StrCpy $R2 0
  FindFirst $R0 $R1 "$INSTDIR\*.*"
  un_all_collect:
    StrCmp $R1 "" un_all_collected
    StrCmp $R1 "." un_all_collect_next
    StrCmp $R1 ".." un_all_collect_next
    StrCmp $R1 "data_dir" un_all_collect_next
    Push $R1
    IntOp $R2 $R2 + 1
  un_all_collect_next:
    FindNext $R0 $R1
    Goto un_all_collect
  un_all_collected:
  FindClose $R0
  un_all_delete:
    StrCmp $R2 0 un_all_done
    Pop $R1
    IntOp $R2 $R2 - 1
    RMDir /r "$INSTDIR\$R1"
    Delete "$INSTDIR\$R1"
    Goto un_all_delete
  un_all_done:

un_tree_done:
  ; Succeeds only when nothing else is left, so an unknown file keeps the tree.
  RMDir "$INSTDIR"

  ; A record this tree does not own says nothing about it: deleting that
  ; install's entry, its shortcuts or its Start-menu folder while removing a
  ; copied or unrecorded tree would strip a live install. $R9 says whether a
  ; record named this tree.
  StrCpy $R9 0
  StrCmp $MachineRoot $INSTDIR un_machine_record
  StrCpy $R0 ""
  ReadRegStr $R0 HKCU "${UNINST_KEY}" "InstallLocation"
  !insertmacro TrimRoot $R0 un_entry
  StrCmp $R0 $INSTDIR un_user_record
  Goto un_records_done

un_user_record:
  StrCpy $R9 1
  DeleteRegKey HKCU "${UNINST_KEY}"
  Goto un_records_done

un_machine_record:
  StrCpy $R9 1
  ; The entry, in the view this script writes and every installer before it
  ; wrote, plus anything the other view left for this tree or for a tree that is
  ; gone. A key naming another live tree stays.
  SetRegView 64
  !insertmacro DeleteStaleRecord HKLM un_all_hklm64
  SetRegView 32
  !insertmacro DeleteStaleRecord HKLM un_all_hklm32

  ; The CPack-era installer wrote its tree only into the legacy value, in the
  ; 32-bit view; a value that names this tree is this tree's record.
  !insertmacro DeleteLegacyRoot HKLM un_all32
  SetRegView 64
  !insertmacro DeleteLegacyRoot HKLM un_all64

  ; And the per-user entry, if this account has one for the same tree.
  !insertmacro DeleteStaleRecord HKCU un_all_hkcu
un_records_done:

  StrCmp $R9 "1" 0 un_recorded
  Delete "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\Uninstall.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk"
  RMDir  "$SMPROGRAMS\${APP_NAME}"
  Delete "$DESKTOP\${APP_NAME}.lnk"
un_recorded:
SectionEnd
