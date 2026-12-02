Unicode true

!ifndef VERSION
    !define VERSION "0.1.0"
!endif
!ifndef VERSION4
    !define VERSION4 "0.1.0.0"
!endif
!ifndef DIST_DIR
    !error "DIST_DIR is required"
!endif
!ifndef OUT_DIR
    !define OUT_DIR "."
!endif
!ifndef ICON_FILE
    !define ICON_FILE "jocasta.ico"
!endif

Name "Jocasta"
Caption "Jocasta ${VERSION}"
OutFile "${OUT_DIR}\Jocasta-${VERSION}-Setup.exe"
InstallDir "$PROGRAMFILES64\Jocasta"
InstallDirRegKey HKLM "Software\Jocasta" "InstallDir"
RequestExecutionLevel admin
SetCompressor /SOLID lzma
Icon "${ICON_FILE}"
UninstallIcon "${ICON_FILE}"

VIProductVersion "${VERSION4}"
VIAddVersionKey "ProductName" "Jocasta"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "CompanyName" "QuantaMath"
VIAddVersionKey "FileDescription" "Jocasta document library"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "AGPL-3.0-or-later; see licenses"

Page directory
Page instfiles
UninstPage uninstConfirm
UninstPage instfiles

Section "Jocasta (required)" SEC_MAIN
    SectionIn RO
    SetOutPath "$INSTDIR"
    File /r "${DIST_DIR}\*"

    WriteUninstaller "$INSTDIR\Uninstall.exe"

    CreateDirectory "$SMPROGRAMS\Jocasta"
    CreateShortcut "$SMPROGRAMS\Jocasta\Jocasta.lnk" "$INSTDIR\jocasta.exe" "" "$INSTDIR\jocasta.ico"
    CreateShortcut "$SMPROGRAMS\Jocasta\Uninstall Jocasta.lnk" "$INSTDIR\Uninstall.exe"
    CreateShortcut "$DESKTOP\Jocasta.lnk" "$INSTDIR\jocasta.exe" "" "$INSTDIR\jocasta.ico"

    WriteRegStr HKLM "Software\Jocasta" "InstallDir" "$INSTDIR"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta" "DisplayName" "Jocasta"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta" "DisplayVersion" "${VERSION}"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta" "Publisher" "QuantaMath"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta" "DisplayIcon" "$INSTDIR\jocasta.exe"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta" "InstallLocation" "$INSTDIR"
    WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta" "NoModify" 1
    WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta" "NoRepair" 1
SectionEnd

Section "Uninstall"
    Delete "$DESKTOP\Jocasta.lnk"
    RMDir /r "$SMPROGRAMS\Jocasta"
    RMDir /r "$INSTDIR"
    DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Jocasta"
    DeleteRegKey HKLM "Software\Jocasta"
SectionEnd
