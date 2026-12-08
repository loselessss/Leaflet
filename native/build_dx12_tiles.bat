@echo off
setlocal
set "DX12_TARGET=%~dp0bin\dx12-tile-target"

rem Run from an x64 Native Tools command prompt with Cargo on PATH.
cargo build --release --locked --manifest-path "%~dp0dx12_experiment\Cargo.toml" --target-dir "%DX12_TARGET%"
if errorlevel 1 exit /b %errorlevel%
copy /Y "%DX12_TARGET%\release\leaflet_dx12_experiment.dll" "%~dp0bin\leaflet_dx12_experiment.dll" >nul
if errorlevel 1 exit /b %errorlevel%
if defined LEAFLET_DSTORAGE_SDK (
  copy /Y "%LEAFLET_DSTORAGE_SDK%\native\bin\x64\dstorage.dll" "%~dp0bin\dstorage.dll" >nul || exit /b 1
  copy /Y "%LEAFLET_DSTORAGE_SDK%\native\bin\x64\dstoragecore.dll" "%~dp0bin\dstoragecore.dll" >nul || exit /b 1
  copy /Y "%LEAFLET_DSTORAGE_SDK%\LICENSE.txt" "%~dp0bin\DirectStorage-LICENSE.txt" >nul || exit /b 1
  copy /Y "%LEAFLET_DSTORAGE_SDK%\NOTICES.txt" "%~dp0bin\DirectStorage-NOTICES.txt" >nul || exit /b 1
)
exit /b %errorlevel%
