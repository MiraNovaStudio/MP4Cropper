@echo off
setlocal EnableExtensions
cd /d "%~dp0.."

if not exist "bin\x64\Release\VideoCropper.exe" (
  echo Build Release ^| x64 first. bin\x64\Release\VideoCropper.exe was not found.
  exit /b 1
)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo vswhere was not found. Install Visual Studio with the Desktop development with C++ workload.
  exit /b 1
)

set "VSINSTALL="
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%I"
if not defined VSINSTALL (
  echo Visual Studio C++ tools were not found.
  exit /b 1
)

set "REDIST="
for /d %%D in ("%VSINSTALL%\VC\Redist\MSVC\*") do (
  if exist "%%~D\x64\Microsoft.VC145.CRT\vcruntime140.dll" set "REDIST=%%~D\x64\Microsoft.VC145.CRT"
  if exist "%%~D\x64\Microsoft.VC143.CRT\vcruntime140.dll" set "REDIST=%%~D\x64\Microsoft.VC143.CRT"
)
if not defined REDIST (
  echo Could not find vcruntime140.dll in the Visual Studio redistributable folder.
  exit /b 1
)

if not exist "installer\redist" mkdir "installer\redist"
copy /Y "%REDIST%\vcruntime140.dll" "installer\redist\" >nul
copy /Y "%REDIST%\vcruntime140_1.dll" "installer\redist\" >nul
copy /Y "%REDIST%\msvcp140.dll" "installer\redist\" >nul
if errorlevel 1 (
  echo Failed to copy the Visual C++ runtime DLLs.
  exit /b 1
)

set "MAKENSIS="
if exist "%ProgramFiles(x86)%\NSIS\makensis.exe" set "MAKENSIS=%ProgramFiles(x86)%\NSIS\makensis.exe"
if not defined MAKENSIS if exist "%ProgramFiles%\NSIS\makensis.exe" set "MAKENSIS=%ProgramFiles%\NSIS\makensis.exe"
if not defined MAKENSIS if exist "%LOCALAPPDATA%\Temp\nsis\nsis-3.13\makensis.exe" set "MAKENSIS=%LOCALAPPDATA%\Temp\nsis\nsis-3.13\makensis.exe"
if not defined MAKENSIS (
  for /f "delims=" %%M in ('where makensis 2^>nul') do set "MAKENSIS=%%M"
)
if not defined MAKENSIS (
  echo NSIS was not found. Install it from https://nsis.sourceforge.io/ and run this script again.
  exit /b 1
)

echo Building installer with %MAKENSIS%
"%MAKENSIS%" "%~dp0VideoCropper.nsi"
exit /b %ERRORLEVEL%
