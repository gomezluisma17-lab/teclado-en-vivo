; Instalador de Selah Keys (se compila en GitHub Actions)
Unicode true
!include "MUI2.nsh"
!ifndef VERSION
  !define VERSION "2.0.0"
!endif
!ifndef SRCDIR
  !define SRCDIR "..\build\TecladoEnVivo_artefacts\Release"
!endif
!define APPNAME "Selah Keys"
!define EXE "Selah Keys.exe"
!define UNKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\SelahKeys"
Name "${APPNAME}"
OutFile "..\out\Instalar-Selah-Keys-${VERSION}.exe"
InstallDir "$LOCALAPPDATA\Programs\${APPNAME}"
InstallDirRegKey HKCU "Software\SelahKeys" "InstallDir"
RequestExecutionLevel user
SetCompressor /SOLID lzma
!define MUI_ICON "icon.ico"
!define MUI_UNICON "icon.ico"
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Abrir Selah Keys"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "Spanish"
VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=${LANG_SPANISH} "ProductName" "${APPNAME}"
VIAddVersionKey /LANG=${LANG_SPANISH} "FileDescription" "Instalador de ${APPNAME}"
VIAddVersionKey /LANG=${LANG_SPANISH} "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_SPANISH} "CompanyName" "Luis"
VIAddVersionKey /LANG=${LANG_SPANISH} "LegalCopyright" "AGPLv3"

Section "Instalar"
  nsExec::Exec 'taskkill /IM "${EXE}" /F'
  ; Reemplaza la versión anterior "Teclado en Vivo" (tus ajustes y plugins escaneados se conservan)
  nsExec::Exec 'taskkill /IM "Teclado en Vivo.exe" /F'
  Delete "$DESKTOP\Teclado en Vivo.lnk"
  Delete "$SMPROGRAMS\Teclado en Vivo.lnk"
  RMDir /r "$LOCALAPPDATA\Programs\Teclado en Vivo"
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\TecladoEnVivo"
  DeleteRegKey HKCU "Software\TecladoEnVivo"
  SetOutPath "$INSTDIR"
  File /r "${SRCDIR}\*.*"
  WriteUninstaller "$INSTDIR\Desinstalar.exe"
  CreateShortCut "$DESKTOP\${APPNAME}.lnk" "$INSTDIR\${EXE}"
  CreateShortCut "$SMPROGRAMS\${APPNAME}.lnk" "$INSTDIR\${EXE}"
  WriteRegStr HKCU "Software\SelahKeys" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "${UNKEY}" "DisplayName" "${APPNAME}"
  WriteRegStr HKCU "${UNKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNKEY}" "Publisher" "Luis"
  WriteRegStr HKCU "${UNKEY}" "DisplayIcon" "$INSTDIR\${EXE}"
  WriteRegStr HKCU "${UNKEY}" "UninstallString" '"$INSTDIR\Desinstalar.exe"'
  WriteRegDWORD HKCU "${UNKEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNKEY}" "NoRepair" 1
SectionEnd

Section "Uninstall"
  nsExec::Exec 'taskkill /IM "${EXE}" /F'
  Delete "$DESKTOP\${APPNAME}.lnk"
  Delete "$SMPROGRAMS\${APPNAME}.lnk"
  RMDir /r "$INSTDIR"
  DeleteRegKey HKCU "${UNKEY}"
  DeleteRegKey HKCU "Software\SelahKeys"
SectionEnd
