@echo off
setlocal EnableDelayedExpansion
pushd "%~dp0.." || exit /b 1

set "PY_EXE=python"
if exist "%CD%\.venv\Scripts\python.exe" set "PY_EXE=%CD%\.venv\Scripts\python.exe"

set "QT_DIR=%LEAFLET_QT_DIR%"
if not defined QT_DIR (
    set "QT_TMP=%TEMP%\leaflet_qt_dir.txt"
    "!PY_EXE!" -c "import pathlib; c=[d/'msvc2022_64' for d in pathlib.Path('build/qt-sdk').glob('6.*') if (d/'msvc2022_64/lib/cmake/Qt6/Qt6Config.cmake').is_file()]; print(max(c, key=lambda p: tuple(int(x) for x in p.parent.name.split('.'))).resolve() if c else '')" >"!QT_TMP!" 2>nul
    if errorlevel 1 python -c "import pathlib; c=[d/'msvc2022_64' for d in pathlib.Path('build/qt-sdk').glob('6.*') if (d/'msvc2022_64/lib/cmake/Qt6/Qt6Config.cmake').is_file()]; print(max(c, key=lambda p: tuple(int(x) for x in p.parent.name.split('.'))).resolve() if c else '')" >"!QT_TMP!" 2>nul
    if errorlevel 1 if exist "%LOCALAPPDATA%\Python\bin\python.exe" (
        "%LOCALAPPDATA%\Python\bin\python.exe" -c "import pathlib; c=[d/'msvc2022_64' for d in pathlib.Path('build/qt-sdk').glob('6.*') if (d/'msvc2022_64/lib/cmake/Qt6/Qt6Config.cmake').is_file()]; print(max(c, key=lambda p: tuple(int(x) for x in p.parent.name.split('.'))).resolve() if c else '')" >"!QT_TMP!" 2>nul
    )
    if exist "!QT_TMP!" (
        set /p QT_DIR=<"!QT_TMP!"
        del /F /Q "!QT_TMP!" >nul 2>nul
    )
)
if not defined QT_DIR (
    for /d %%D in ("%CD%\build\qt-sdk\6.*") do (
        if exist "%%D\msvc2022_64\lib\cmake\Qt6\Qt6Config.cmake" set "QT_DIR=%%D\msvc2022_64"
    )
)
if not defined QT_DIR (
    for /d %%D in ("C:\Qt\6.*") do (
        if exist "%%D\msvc2022_64\lib\cmake\Qt6\Qt6Config.cmake" set "QT_DIR=%%D\msvc2022_64"
    )
)
if not defined QT_DIR (
    echo Qt 6 MSVC 64-bit SDK not found. Set LEAFLET_QT_DIR or install into build\qt-sdk.
    popd
    exit /b 1
)
echo Using Qt SDK: %QT_DIR%

set "VS_ROOT="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VS_ROOT=%%I"
    )
)
if not defined VS_ROOT (
    for %%P in (
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
        "C:\Program Files\Microsoft Visual Studio\2022\BuildTools"
        "C:\Program Files\Microsoft Visual Studio\2022\Community"
        "C:\Program Files\Microsoft Visual Studio\2022\Professional"
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise"
    ) do (
        if exist "%%~P\VC\Auxiliary\Build\vcvars64.bat" if not defined VS_ROOT set "VS_ROOT=%%~P"
    )
)
if not defined VS_ROOT (
    echo Visual Studio C++ x64 toolset not found.
    popd
    exit /b 1
)

call "%VS_ROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || (
    echo vcvars64.bat failed.
    popd
    exit /b 1
)
set "VSLANG=1033"

set "MUPDF_SDK=%LEAFLET_MUPDF_SDK%"
if not defined MUPDF_SDK (
    set "MUPDF_TMP=%TEMP%\leaflet_mupdf_sdk.txt"
    "!PY_EXE!" -c "import pathlib, pymupdf; print(pathlib.Path(pymupdf.__file__).parent / 'mupdf-devel')" >"!MUPDF_TMP!" 2>nul
    if errorlevel 1 python -c "import pathlib, pymupdf; print(pathlib.Path(pymupdf.__file__).parent / 'mupdf-devel')" >"!MUPDF_TMP!" 2>nul
    if errorlevel 1 if exist "%LOCALAPPDATA%\Python\bin\python.exe" (
        "%LOCALAPPDATA%\Python\bin\python.exe" -c "import pathlib, pymupdf; print(pathlib.Path(pymupdf.__file__).parent / 'mupdf-devel')" >"!MUPDF_TMP!" 2>nul
    )
    if exist "!MUPDF_TMP!" (
        set /p MUPDF_SDK=<"!MUPDF_TMP!"
        del /F /Q "!MUPDF_TMP!" >nul 2>nul
    )
    if defined MUPDF_SDK if not exist "!MUPDF_SDK!\include\mupdf\functions.h" set "MUPDF_SDK="
)
if defined MUPDF_SDK (
    echo Using MuPDF SDK: !MUPDF_SDK!
) else (
    echo Warning: MuPDF SDK not found; leaflet-editor target will be skipped.
)

set "CMAKE_EXE="
set "NINJA_EXE="
set "VS_CMAKE=%VS_ROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake"
if exist "%VS_CMAKE%\CMake\bin\cmake.exe" set "CMAKE_EXE=%VS_CMAKE%\CMake\bin\cmake.exe"
if exist "%VS_CMAKE%\Ninja\ninja.exe" set "NINJA_EXE=%VS_CMAKE%\Ninja\ninja.exe"
if not defined CMAKE_EXE set "CMAKE_EXE=cmake"

set "BUILD_DIR=%CD%\build\qt-shell-build"
set "OUT_DIR=%CD%\native\bin\qt_shell"
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"

if defined NINJA_EXE (
    "%CMAKE_EXE%" -S "%CD%\native\qt_shell" -B "%BUILD_DIR%" -G Ninja ^
        -DCMAKE_MAKE_PROGRAM="%NINJA_EXE%" ^
        -DCMAKE_BUILD_TYPE=Release ^
        -DCMAKE_DISABLE_FIND_PACKAGE_WrapVulkanHeaders=ON ^
        -DCMAKE_PREFIX_PATH="%QT_DIR%" ^
        -DLEAFLET_MUPDF_SDK="!MUPDF_SDK!" || (popd & exit /b 1)
    "!PY_EXE!" -m tools.build.fix_ninja_deps_prefix "%BUILD_DIR%\CMakeFiles\rules.ninja" 2>nul
    if errorlevel 1 python -m tools.build.fix_ninja_deps_prefix "%BUILD_DIR%\CMakeFiles\rules.ninja" 2>nul
    if errorlevel 1 if exist "%LOCALAPPDATA%\Python\bin\python.exe" (
        "%LOCALAPPDATA%\Python\bin\python.exe" -m tools.build.fix_ninja_deps_prefix "%BUILD_DIR%\CMakeFiles\rules.ninja" || (popd & exit /b 1)
    )
) else (
    "%CMAKE_EXE%" -S "%CD%\native\qt_shell" -B "%BUILD_DIR%" -G "NMake Makefiles" ^
        -DCMAKE_BUILD_TYPE=Release ^
        -DCMAKE_DISABLE_FIND_PACKAGE_WrapVulkanHeaders=ON ^
        -DCMAKE_PREFIX_PATH="%QT_DIR%" ^
        -DLEAFLET_MUPDF_SDK="!MUPDF_SDK!" || (popd & exit /b 1)
)

"%CMAKE_EXE%" --build "%BUILD_DIR%" --config Release || (popd & exit /b 1)

copy /Y "%BUILD_DIR%\leaflet-qt.exe" "%OUT_DIR%\leaflet-qt.exe" >nul || (popd & exit /b 1)
if exist "%BUILD_DIR%\leaflet-editor.exe" (
    copy /Y "%BUILD_DIR%\leaflet-editor.exe" "%OUT_DIR%\leaflet-editor.exe" >nul || (popd & exit /b 1)
    if defined MUPDF_SDK if exist "!MUPDF_SDK!\..\mupdfcpp64.dll" (
        copy /Y "!MUPDF_SDK!\..\mupdfcpp64.dll" "%OUT_DIR%\mupdfcpp64.dll" >nul || (popd & exit /b 1)
    )
)
if exist "%BUILD_DIR%\leaflet-ocr.exe" (
    set "OCR_OUT=%OUT_DIR%\ocr"
    if not exist "!OCR_OUT!" mkdir "!OCR_OUT!"
    if not exist "!OCR_OUT!\models" mkdir "!OCR_OUT!\models"
    copy /Y "%BUILD_DIR%\leaflet-ocr.exe" "!OCR_OUT!\leaflet-ocr.exe" >nul || (popd & exit /b 1)
    REM ocr\leaflet-ocr.exe shares ..\Qt6Core.dll and ..\mupdfcpp64.dll from the parent directory.
    if exist "!OCR_OUT!\Qt6Core.dll" del /F /Q "!OCR_OUT!\Qt6Core.dll" >nul 2>nul
    if exist "!OCR_OUT!\mupdfcpp64.dll" del /F /Q "!OCR_OUT!\mupdfcpp64.dll" >nul 2>nul
    set "ORT_CAPI_DIR=%LEAFLET_ORT_DIR%"
    if not defined ORT_CAPI_DIR (
        set "ORT_TMP=%TEMP%\leaflet_ort_dir.txt"
        "!PY_EXE!" -c "import pathlib, onnxruntime; print(pathlib.Path(onnxruntime.__file__).parent / 'capi')" >"!ORT_TMP!" 2>nul
        if errorlevel 1 python -c "import pathlib, onnxruntime; print(pathlib.Path(onnxruntime.__file__).parent / 'capi')" >"!ORT_TMP!" 2>nul
        if errorlevel 1 if exist "%LOCALAPPDATA%\Python\bin\python.exe" (
            "%LOCALAPPDATA%\Python\bin\python.exe" -c "import pathlib, onnxruntime; print(pathlib.Path(onnxruntime.__file__).parent / 'capi')" >"!ORT_TMP!" 2>nul
        )
        if exist "!ORT_TMP!" (
            set /p ORT_CAPI_DIR=<"!ORT_TMP!"
            del /F /Q "!ORT_TMP!" >nul 2>nul
        )
        if defined ORT_CAPI_DIR if not exist "!ORT_CAPI_DIR!\onnxruntime.dll" set "ORT_CAPI_DIR="
    )
    if defined ORT_CAPI_DIR (
        copy /Y "!ORT_CAPI_DIR!\onnxruntime.dll" "!OCR_OUT!\onnxruntime.dll" >nul || (popd & exit /b 1)
        if exist "!ORT_CAPI_DIR!\onnxruntime_providers_shared.dll" (
            copy /Y "!ORT_CAPI_DIR!\onnxruntime_providers_shared.dll" "!OCR_OUT!\onnxruntime_providers_shared.dll" >nul || (popd & exit /b 1)
        )
    ) else (
        echo Warning: onnxruntime.dll not found; copy it into !OCR_OUT! manually.
    )
    set "OCR_MODEL_DIR=%RAPIDOCR_MODEL_DIR%"
    if not defined OCR_MODEL_DIR if exist "%CD%\build\ocr-models\korean_PP-OCRv5_rec_mobile.onnx" set "OCR_MODEL_DIR=%CD%\build\ocr-models"
    if not defined OCR_MODEL_DIR (
        set "MDL_TMP=%TEMP%\leaflet_ocr_models.txt"
        "!PY_EXE!" -c "import pathlib, rapidocr; print(pathlib.Path(rapidocr.__file__).parent / 'models')" >"!MDL_TMP!" 2>nul
        if errorlevel 1 python -c "import pathlib, rapidocr; print(pathlib.Path(rapidocr.__file__).parent / 'models')" >"!MDL_TMP!" 2>nul
        if errorlevel 1 if exist "%LOCALAPPDATA%\Python\bin\python.exe" (
            "%LOCALAPPDATA%\Python\bin\python.exe" -c "import pathlib, rapidocr; print(pathlib.Path(rapidocr.__file__).parent / 'models')" >"!MDL_TMP!" 2>nul
        )
        if exist "!MDL_TMP!" (
            set /p OCR_MODEL_DIR=<"!MDL_TMP!"
            del /F /Q "!MDL_TMP!" >nul 2>nul
        )
        if defined OCR_MODEL_DIR if not exist "!OCR_MODEL_DIR!\korean_PP-OCRv5_rec_mobile.onnx" set "OCR_MODEL_DIR="
    )
    if not defined OCR_MODEL_DIR if exist "%LOCALAPPDATA%\sPDF\models\korean_PP-OCRv5_rec_mobile.onnx" set "OCR_MODEL_DIR=%LOCALAPPDATA%\sPDF\models"
    if defined OCR_MODEL_DIR (
        for %%M in (PP-OCRv6_det_small.onnx ch_ppocr_mobile_v2.0_cls_mobile.onnx korean_PP-OCRv5_rec_mobile.onnx) do (
            if exist "!OCR_MODEL_DIR!\%%M" copy /Y "!OCR_MODEL_DIR!\%%M" "!OCR_OUT!\models\%%M" >nul || (popd & exit /b 1)
        )
    ) else (
        echo Warning: offline OCR models not found; copy them into !OCR_OUT!\models manually.
    )
)
"%QT_DIR%\bin\windeployqt.exe" --release --force --no-translations --no-opengl-sw --no-system-d3d-compiler --no-system-dxc-compiler --no-compiler-runtime "%OUT_DIR%\leaflet-qt.exe" || (popd & exit /b 1)
if exist "%OUT_DIR%\dxcompiler.dll" del /F /Q "%OUT_DIR%\dxcompiler.dll"
if exist "%OUT_DIR%\dxil.dll" del /F /Q "%OUT_DIR%\dxil.dll"

echo Built and deployed: %OUT_DIR%\leaflet-qt.exe
popd
exit /b 0
