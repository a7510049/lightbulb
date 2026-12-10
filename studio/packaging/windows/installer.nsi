; Lightbulb Studio setup for Windows 10/11. Built by build_installer.sh with makensis
; (Linux or Windows). Installs for the current user only, so it needs no administrator rights:
;   %LOCALAPPDATA%\Programs\Lightbulb Studio
; Studio updates itself by downloading this setup and running it with /S /RUN after it closes:
; /S installs without windows, /RUN starts Studio again afterwards.

Unicode true
ManifestDPIAware true
RequestExecutionLevel user
SetCompressor /SOLID lzma

!include "MUI2.nsh"
!include "FileFunc.nsh"

!define APP "Lightbulb Studio"
!define REG "Software\Lightbulb Studio"
!define UNINST "Software\Microsoft\Windows\CurrentVersion\Uninstall\LightbulbStudio"

Name "${APP}"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\Lightbulb Studio"
InstallDirRegKey HKCU "${REG}" "InstallDir"
BrandingText "${APP} ${VERSION}"
VIProductVersion "${VIVERSION}"
VIAddVersionKey "ProductName" "${APP}"
VIAddVersionKey "FileDescription" "${APP} setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "GPL-2.0"

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\lightbulb-studio.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Start ${APP}"
; The finish page's second box makes the desktop shortcut.
!define MUI_FINISHPAGE_SHOWREADME ""
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Add a desktop shortcut"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION DesktopShortcut

!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; Waits until the file in $2 can be written, i.e. the program has closed.
Function WaitForClose
  StrCpy $0 0
  loop:
    IfFileExists "$2" 0 done
    ClearErrors
    FileOpen $1 "$2" a
    IfErrors busy
    FileClose $1
    Goto done
  busy:
    IntOp $0 $0 + 1
    IntCmp $0 60 0 wait 0
    IfSilent 0 +2
      Abort "${APP} is still running."
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "${APP} is still running. Close it, then press Retry." IDRETRY retry
    Abort
  retry:
    StrCpy $0 0
  wait:
    Sleep 250
    Goto loop
  done:
FunctionEnd

Function DesktopShortcut
  CreateShortcut "$DESKTOP\${APP}.lnk" "$INSTDIR\lightbulb-studio.exe"
FunctionEnd

Section "${APP}"
  SetOutPath "$INSTDIR"
  StrCpy $2 "$INSTDIR\lightbulb-studio.exe"
  Call WaitForClose
  StrCpy $2 "$INSTDIR\lightbulb-vdng.exe"
  Call WaitForClose
  File "${BUILD}/lightbulb-studio.exe"
  File "${BUILD}/lightbulb-vdng.exe"
  File /oname=LICENSE.txt "${LICENSE}"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  CreateShortcut "$SMPROGRAMS\${APP}.lnk" "$INSTDIR\lightbulb-studio.exe"

  WriteRegStr HKCU "${REG}" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "${UNINST}" "DisplayName" "${APP}"
  WriteRegStr HKCU "${UNINST}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST}" "DisplayIcon" "$INSTDIR\lightbulb-studio.exe"
  WriteRegStr HKCU "${UNINST}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINST}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegStr HKCU "${UNINST}" "URLInfoAbout" "https://github.com/LoredCast/lightbulb"
  WriteRegDWORD HKCU "${UNINST}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "${UNINST}" "EstimatedSize" "$0"
SectionEnd

Function .onInstSuccess
  IfSilent 0 done
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/RUN" $1
  IfErrors done
  Exec '"$INSTDIR\lightbulb-studio.exe"'
  done:
FunctionEnd

; Settings, logs and downloads in %APPDATA% stay, as with any update.
Section "Uninstall"
  StrCpy $2 "$INSTDIR\lightbulb-studio.exe"
  Call un.WaitForClose
  Delete "$INSTDIR\lightbulb-studio.exe"
  Delete "$INSTDIR\lightbulb-studio.exe.old"
  Delete "$INSTDIR\lightbulb-vdng.exe"
  Delete "$INSTDIR\LICENSE.txt"
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"
  Delete "$SMPROGRAMS\${APP}.lnk"
  Delete "$DESKTOP\${APP}.lnk"
  DeleteRegKey HKCU "${UNINST}"
  DeleteRegKey HKCU "${REG}"
SectionEnd

Function un.WaitForClose
  StrCpy $0 0
  loop:
    IfFileExists "$2" 0 done
    ClearErrors
    FileOpen $1 "$2" a
    IfErrors busy
    FileClose $1
    Goto done
  busy:
    IntOp $0 $0 + 1
    IntCmp $0 20 0 wait 0
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "${APP} is still running. Close it, then press Retry." IDRETRY retry
    Abort
  retry:
    StrCpy $0 0
  wait:
    Sleep 250
    Goto loop
  done:
FunctionEnd
