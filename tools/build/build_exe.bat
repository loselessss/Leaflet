@echo off
pushd "%~dp0..\.." || exit /b 1
chcp 65001 >nul
REM Build pure-native dist\Leaflet\Leaflet.exe without PyInstaller.

echo === Creating icons ===
python -m tools.build.make_icons || goto :err

echo === Building Direct2D renderer ===
call native\build_d2d_renderer.bat || goto :err

echo === Building DirectX 12 compute tile renderer ===
call native\build_dx12_tiles.bat || goto :err

echo === Building Windows PDF thumbnail provider ===
call native\build_pdf_thumbnail.bat || goto :err

echo === Building Rust GPU scene compiler ===
python native\build_path_packer.py || goto :err

echo === Building native MuPDF input adapter ===
python native\build_mupdf_path.py || goto :err

echo === Preparing HWPX preview engine ===
python -m tools.build.prepare_rhwp || goto :err

echo === Preparing verified offline OCR models ===
python -m tools.build.prepare_ocr_models || goto :err

echo === Building native Qt 6 shell, editor worker, and OCR worker ===
call native\build_qt_shell.bat || goto :err

echo === Staging pure-native distribution ===
python -m tools.build.stage_release || goto :err

echo.
python -m tools.build.verify_qt_package || goto :err

echo Complete: dist\Leaflet\Leaflet.exe
echo Next: run tools/build/build_installer.bat to create the installer.
popd
goto :eof

:err
echo.
echo *** Build failed ***
popd
exit /b 1
