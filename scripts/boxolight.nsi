; BoxoLight installer. Built by scripts/build-win-installer.sh:
;   makensis -DVERSION=... -DSRCDIR=... -DOUTFILE=... boxolight.nsi

Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel admin

!include "MUI2.nsh"
!include "x64.nsh"

!define APPNAME "BoxoLight"
!define UNINSTKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}"

Name "${APPNAME}"
OutFile "${OUTFILE}"
InstallDir "$PROGRAMFILES64\${APPNAME}"
BrandingText "${APPNAME} ${VERSION}"

VIProductVersion "${VIVERSION}"
VIAddVersionKey "ProductName" "${APPNAME}"
VIAddVersionKey "CompanyName" "Boxolith"
VIAddVersionKey "FileDescription" "${APPNAME} installer"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "GPLv3"

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\BoxoLight.exe"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

; The first one is used when the system speaks neither
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "Russian"

; Stops what may be running from this folder so its files can be replaced
!macro StopRunning
    IfFileExists "$INSTDIR\BoxoLight.exe" 0 no_running_copy
        nsExec::Exec '"$INSTDIR\BoxoLight.exe" --host-stop'
        Sleep 2500
    no_running_copy:
    nsExec::Exec 'taskkill /F /IM BoxoLight.exe'
    ; The streaming service of the previous copy must not outlive it: its files
    ; are about to be replaced. Only the one that runs from our folder.
    nsExec::Exec `powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-Process sunshine -ErrorAction SilentlyContinue | Where-Object { $$_.Path -like '$INSTDIR\*' } | Stop-Process -Force"`
    Sleep 500
!macroend

Function .onInit
    ${IfNot} ${RunningX64}
        MessageBox MB_ICONSTOP "BoxoLight needs 64-bit Windows."
        Abort
    ${EndIf}
    SetRegView 64

    ; An installed copy is updated where it is. The folder is remembered in
    ; the 64-bit part of the registry, which InstallDirRegKey cannot read - so
    ; it is read here. A folder given on the command line (/D=) wins: this is
    ; how BoxoLight updates itself.
    StrCmp $INSTDIR "$PROGRAMFILES64\${APPNAME}" 0 folder_known
        ReadRegStr $0 HKLM "Software\Boxolith\${APPNAME}" "InstallDir"
        StrCmp $0 "" folder_known
        StrCpy $INSTDIR $0
    folder_known:
FunctionEnd

; An update runs silently (BoxoLight starts "Setup.exe /S" itself) and has no
; finish page to start the program from. Explorer starts it without our
; administrator rights.
Function .onInstSuccess
    IfSilent 0 +2
        Exec '"$WINDIR\explorer.exe" "$INSTDIR\BoxoLight.exe"'
FunctionEnd

Function un.onInit
    SetRegView 64
FunctionEnd

Section "BoxoLight"
    SectionIn RO
    SetShellVarContext all

    !insertmacro StopRunning

    ; Leftovers of the previous version
    RMDir /r "$INSTDIR\qml"
    RMDir /r "$INSTDIR\sunshine\assets"

    SetOutPath "$INSTDIR"
    File /r "${SRCDIR}\*.*"

    WriteUninstaller "$INSTDIR\Uninstall.exe"

    CreateShortCut "$SMPROGRAMS\${APPNAME}.lnk" "$INSTDIR\BoxoLight.exe"
    CreateShortCut "$DESKTOP\${APPNAME}.lnk" "$INSTDIR\BoxoLight.exe"

    WriteRegStr HKLM "Software\Boxolith\${APPNAME}" "InstallDir" "$INSTDIR"
    WriteRegStr HKLM "${UNINSTKEY}" "DisplayName" "${APPNAME}"
    WriteRegStr HKLM "${UNINSTKEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKLM "${UNINSTKEY}" "Publisher" "Boxolith"
    WriteRegStr HKLM "${UNINSTKEY}" "DisplayIcon" "$INSTDIR\BoxoLight.exe"
    WriteRegStr HKLM "${UNINSTKEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKLM "${UNINSTKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegDWORD HKLM "${UNINSTKEY}" "NoModify" 1
    WriteRegDWORD HKLM "${UNINSTKEY}" "NoRepair" 1

    ; Host mode accepts connections: the stream (Sunshine) and the clipboard (BoxoLight)
    nsExec::Exec 'netsh advfirewall firewall delete rule name="BoxoLight"'
    nsExec::Exec 'netsh advfirewall firewall delete rule name="BoxoLight Sunshine"'
    nsExec::Exec 'netsh advfirewall firewall delete rule name="BoxoLight Host"'
    nsExec::Exec 'netsh advfirewall firewall add rule name="BoxoLight" dir=in action=allow program="$INSTDIR\BoxoLight.exe" enable=yes profile=any'
    ; The host engine keeps a few files next to itself and runs as the user
    IfFileExists "$INSTDIR\sunshine\sunshine.exe" 0 no_bundled_host
        CreateDirectory "$INSTDIR\sunshine\config"
        nsExec::Exec 'icacls "$INSTDIR\sunshine\config" /grant *S-1-5-32-545:(OI)(CI)M'
        nsExec::Exec 'netsh advfirewall firewall add rule name="BoxoLight Host" dir=in action=allow program="$INSTDIR\sunshine\sunshine.exe" enable=yes profile=any'
    no_bundled_host:
SectionEnd

Section "Uninstall"
    SetShellVarContext all

    !insertmacro StopRunning

    nsExec::Exec 'netsh advfirewall firewall delete rule name="BoxoLight"'
    nsExec::Exec 'netsh advfirewall firewall delete rule name="BoxoLight Sunshine"'
    nsExec::Exec 'netsh advfirewall firewall delete rule name="BoxoLight Host"'

    Delete "$SMPROGRAMS\${APPNAME}.lnk"
    Delete "$DESKTOP\${APPNAME}.lnk"
    DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "BoxoLightHost"
    DeleteRegKey HKLM "${UNINSTKEY}"
    DeleteRegKey HKLM "Software\Boxolith\${APPNAME}"

    RMDir /r "$INSTDIR"
SectionEnd
