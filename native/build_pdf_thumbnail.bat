@echo off
setlocal
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
)
if not defined VCVARS set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
  echo Visual Studio C++ x64 build tools not found.
  exit /b 1
)
call "%VCVARS%" >nul
if errorlevel 1 exit /b %errorlevel%
if not exist "%~dp0bin" mkdir "%~dp0bin"
cl /nologo /std:c++20 /EHsc /O2 /MT /LD /W4 /WX /DUNICODE /D_UNICODE ^
  /I"%WindowsSdkDir%Include\%WindowsSDKVersion%cppwinrt" ^
  /Fo"%~dp0bin\pdf_thumbnail.obj" "%~dp0pdf_thumbnail.cpp" ^
  /link /OUT:"%~dp0bin\leaflet_pdf_thumbnail.dll" /IMPLIB:"%~dp0bin\leaflet_pdf_thumbnail.lib" ^
  /DEF:"%~dp0pdf_thumbnail.def" ^
  ole32.lib shcore.lib windowsapp.lib windowscodecs.lib gdi32.lib
exit /b %errorlevel%
