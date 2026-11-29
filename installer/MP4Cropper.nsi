; MP4Cropper setup. Build it with installer\build-installer.bat.
Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma

!define MUI_ICON "..\src\app.ico"
!define MUI_UNICON "..\src\app.ico"

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"

!searchparse /file "..\src\Version.h" `#define MP4CROPPER_VERSION_STRING "` VERSION `"`

Name "MP4Cropper"
OutFile "..\bin\MP4Cropper-${VERSION}-Setup.exe"
InstallDir "$LOCALAPPDATA\Programs\MP4Cropper"
InstallDirRegKey HKCU "Software\MP4Cropper" "InstallDir"
RequestExecutionLevel user
BrandingText "MiraNova Studio"
Icon "..\src\app.ico"
UninstallIcon "..\src\app.ico"

!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "MP4Cropper Setup"
!define MUI_WELCOMEPAGE_TEXT "This installs MP4Cropper ${VERSION} for the current user.$\r$\n$\r$\nMP4Cropper trims an MP4 and can save that range with or without audio. The original file is left untouched."
!define MUI_FINISHPAGE_RUN "$INSTDIR\MP4Cropper.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Launch MP4Cropper"
!define MUI_FINISHPAGE_TITLE "MP4Cropper is installed"
!define MUI_FINISHPAGE_TEXT "MP4Cropper ${VERSION} is ready to use."

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "MP4Cropper"
VIAddVersionKey "CompanyName" "MiraNova Studio"
VIAddVersionKey "LegalCopyright" "Copyright (C) 2026 MiraNova Studio"
VIAddVersionKey "FileDescription" "MP4Cropper Setup"
VIAddVersionKey "FileVersion" "${VERSION}.0"
VIAddVersionKey "ProductVersion" "${VERSION}"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_OK|MB_ICONSTOP "MP4Cropper requires 64-bit Windows."
    Abort
  ${EndIf}
FunctionEnd

Section "MP4Cropper"
  SetOutPath "$INSTDIR"
  File "..\bin\x64\Release\MP4Cropper.exe"
  File "redist\vcruntime140.dll"
  File "redist\vcruntime140_1.dll"
  File "redist\msvcp140.dll"
  File "..\LICENSE"

  WriteUninstaller "$INSTDIR\Uninstall.exe"
  ; A shortcut directly in Programs is easy for Windows Search to miss. A folder
  ; plus App Paths is what Start search and the Run dialog actually enumerate.
  Delete "$SMPROGRAMS\MP4Cropper.lnk"
  CreateDirectory "$SMPROGRAMS\MP4Cropper"
  CreateShortcut "$SMPROGRAMS\MP4Cropper\MP4Cropper.lnk" "$INSTDIR\MP4Cropper.exe" "" "$INSTDIR\MP4Cropper.exe" 0
  CreateShortcut "$DESKTOP\MP4Cropper.lnk" "$INSTDIR\MP4Cropper.exe" "" "$INSTDIR\MP4Cropper.exe" 0

  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\App Paths\MP4Cropper.exe" "" "$INSTDIR\MP4Cropper.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\App Paths\MP4Cropper.exe" "Path" "$INSTDIR"

  WriteRegStr HKCU "Software\MP4Cropper" "InstallDir" "$INSTDIR"

  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "DisplayName" "MP4Cropper"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "Publisher" "MiraNova Studio"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "DisplayIcon" "$INSTDIR\MP4Cropper.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "UninstallString" "$\"$INSTDIR\Uninstall.exe$\""
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "NoModify" 1
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper" "EstimatedSize" "$0"

  ; SHCNE_CREATE so the new shortcut is indexed, then SHCNE_ASSOCCHANGED to refresh search.
  System::Call 'shell32::SHChangeNotify(i 0x00000002, i 0x2005, w "$SMPROGRAMS\MP4Cropper\MP4Cropper.lnk", p 0)'
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0x1000, p 0, p 0)'
SectionEnd

Section "Uninstall"
  Delete "$INSTDIR\MP4Cropper.exe"
  Delete "$INSTDIR\vcruntime140.dll"
  Delete "$INSTDIR\vcruntime140_1.dll"
  Delete "$INSTDIR\msvcp140.dll"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\Uninstall.exe"
  Delete "$SMPROGRAMS\MP4Cropper\MP4Cropper.lnk"
  RMDir "$SMPROGRAMS\MP4Cropper"
  Delete "$SMPROGRAMS\MP4Cropper.lnk"
  Delete "$DESKTOP\MP4Cropper.lnk"
  RMDir "$INSTDIR"

  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\MP4Cropper"
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\App Paths\MP4Cropper.exe"
  DeleteRegKey HKCU "Software\MP4Cropper"
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0x1000, p 0, p 0)'
SectionEnd
