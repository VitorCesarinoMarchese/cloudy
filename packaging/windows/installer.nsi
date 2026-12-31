; Installs for the current user only, so Windows does not ask for an administrator.
Unicode true
!include MUI2.nsh
!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\Cloudy"
Name "Cloudy"
OutFile "${OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\Cloudy"
RequestExecutionLevel user
SetCompressor /SOLID lzma
!define MUI_ICON "${FILES}\cloudy.ico"
!define MUI_UNICON "${FILES}\cloudy.ico"
!define MUI_FINISHPAGE_RUN "$INSTDIR\cloudy.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Open Cloudy"
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
VIProductVersion "${NUMBERS}" ; Windows takes no words such as beta here.
VIAddVersionKey "ProductName" "Cloudy"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "FileDescription" "Cloudy installer"
VIAddVersionKey "CompanyName" "Vitor Cesarino Marchese"
VIAddVersionKey "LegalCopyright" "See the licenses folder"

Section
  SetOutPath "$INSTDIR"
  File /r "${FILES}\*.*"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  CreateShortcut "$SMPROGRAMS\Cloudy.lnk" "$INSTDIR\cloudy.exe" "" "$INSTDIR\cloudy.ico"
  WriteRegStr HKCU "${UNINSTALL}" "DisplayName" "Cloudy"
  WriteRegStr HKCU "${UNINSTALL}" "DisplayIcon" "$INSTDIR\cloudy.ico"
  WriteRegStr HKCU "${UNINSTALL}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL}" "Publisher" "Vitor Cesarino Marchese"
  WriteRegStr HKCU "${UNINSTALL}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL}" "NoRepair" 1
SectionEnd

; Names each file, so that nothing else in the folder can be deleted. Keeps the codes.
Section "Uninstall"
  Delete "$INSTDIR\cloudy.exe"
  Delete "$INSTDIR\cloudy-host.exe"
  Delete "$INSTDIR\cloudy-client.exe"
  Delete "$INSTDIR\cloudy-keygen.exe"
  Delete "$INSTDIR\cloudy-link.exe"
  Delete "$INSTDIR\cloudy.ico"
  Delete "$INSTDIR\licenses\*.txt"
  RMDir "$INSTDIR\licenses"
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"
  Delete "$SMPROGRAMS\Cloudy.lnk"
  DeleteRegKey HKCU "${UNINSTALL}"
SectionEnd
