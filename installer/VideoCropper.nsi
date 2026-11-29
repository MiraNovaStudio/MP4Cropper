; VideoCropper setup. Build it with installer\build-installer.bat.
Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma

!define MUI_ICON "..\src\app.ico"
!define MUI_UNICON "..\src\app.ico"

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"

!searchparse /file "..\src\Version.h" `#define VIDEOCROPPER_VERSION_STRING "` VERSION `"`

Name "VideoCropper"
OutFile "..\bin\VideoCropper-${VERSION}-Setup.exe"
InstallDir "$LOCALAPPDATA\Programs\VideoCropper"
InstallDirRegKey HKCU "Software\VideoCropper" "InstallDir"
RequestExecutionLevel user
BrandingText "MiraNova Studio"
Icon "..\src\app.ico"
UninstallIcon "..\src\app.ico"

!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "VideoCropper Setup"
!define MUI_WELCOMEPAGE_TEXT "This installs VideoCropper ${VERSION} for the current user.$\r$\n$\r$\nVideoCropper trims an MP4 and can save that range with or without audio. The original file is left untouched."
!define MUI_FINISHPAGE_RUN "$INSTDIR\VideoCropper.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Launch VideoCropper"
!define MUI_FINISHPAGE_TITLE "VideoCropper is installed"
!define MUI_FINISHPAGE_TEXT "VideoCropper ${VERSION} is ready to use."

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "VideoCropper"
VIAddVersionKey "CompanyName" "MiraNova Studio"
VIAddVersionKey "LegalCopyright" "Copyright (C) 2026 MiraNova Studio"
VIAddVersionKey "FileDescription" "VideoCropper Setup"
VIAddVersionKey "FileVersion" "${VERSION}.0"
VIAddVersionKey "ProductVersion" "${VERSION}"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_OK|MB_ICONSTOP "VideoCropper requires 64-bit Windows."
    Abort
  ${EndIf}
FunctionEnd

Section "VideoCropper"
  SetOutPath "$INSTDIR"
  File "..\bin\x64\Release\VideoCropper.exe"
  File "redist\vcruntime140.dll"
  File "redist\vcruntime140_1.dll"
  File "redist\msvcp140.dll"
  File "..\LICENSE"

  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateShortcut "$SMPROGRAMS\VideoCropper.lnk" "$INSTDIR\VideoCropper.exe" "" "$INSTDIR\VideoCropper.exe" 0
  CreateShortcut "$DESKTOP\VideoCropper.lnk" "$INSTDIR\VideoCropper.exe" "" "$INSTDIR\VideoCropper.exe" 0

  WriteRegStr HKCU "Software\VideoCropper" "InstallDir" "$INSTDIR"

  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "DisplayName" "VideoCropper"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "Publisher" "MiraNova Studio"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "DisplayIcon" "$INSTDIR\VideoCropper.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "UninstallString" "$\"$INSTDIR\Uninstall.exe$\""
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "NoModify" 1
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper" "EstimatedSize" "$0"
SectionEnd

Section "Uninstall"
  Delete "$INSTDIR\VideoCropper.exe"
  Delete "$INSTDIR\vcruntime140.dll"
  Delete "$INSTDIR\vcruntime140_1.dll"
  Delete "$INSTDIR\msvcp140.dll"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\Uninstall.exe"
  Delete "$SMPROGRAMS\VideoCropper.lnk"
  Delete "$DESKTOP\VideoCropper.lnk"
  RMDir "$INSTDIR"

  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCropper"
  DeleteRegKey HKCU "Software\VideoCropper"
SectionEnd
