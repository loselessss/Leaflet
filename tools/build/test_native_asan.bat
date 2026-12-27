@echo off
setlocal EnableDelayedExpansion
pushd "%~dp0..\.." || exit /b 1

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

set "PY_EXE=%CD%\.venv\Scripts\python.exe"
if not exist "%PY_EXE%" set "PY_EXE=python"

set "MUPDF_TMP=%TEMP%\leaflet_asan_mupdf.txt"
"%PY_EXE%" -c "import pathlib, pymupdf; print(pathlib.Path(pymupdf.__file__).parent)" >"%MUPDF_TMP%" 2>nul
if errorlevel 1 (
    echo Failed to locate PyMuPDF directory via %PY_EXE%.
    del /F /Q "%MUPDF_TMP%" >nul 2>nul
    popd
    exit /b 1
)
set /p MUPDF_DIR=<"%MUPDF_TMP%"
del /F /Q "%MUPDF_TMP%" >nul 2>nul
set "MUPDF_SDK=%MUPDF_DIR%\mupdf-devel"

set "ASAN_DIR=%CD%\build\asan"
if not exist "%ASAN_DIR%" mkdir "%ASAN_DIR%"

echo Building ASan bridge DLL into %ASAN_DIR%...
cl /nologo /std:c++17 /EHsc /Zi /Od /W4 /WX /LD /fsanitize=address ^
    /I"%MUPDF_SDK%\include" ^
    "%CD%\native\mupdf_path.cpp" ^
    /Fo"%ASAN_DIR%\mupdf_path_asan.obj" ^
    /Fd"%ASAN_DIR%\mupdf_path_asan.pdb" ^
    /link "%MUPDF_SDK%\lib\mupdfcpp64.lib" ^
    /OUT:"%ASAN_DIR%\leaflet_mupdf_path_asan.dll" ^
    /IMPLIB:"%ASAN_DIR%\mupdf_path_asan.lib" || (
    echo ASan build failed.
    popd
    exit /b 1
)

set "ASAN_RT="
if exist "!VCToolsInstallDir!bin\Hostx64\x64\clang_rt.asan_dynamic-x86_64.dll" (
    set "ASAN_RT=!VCToolsInstallDir!bin\Hostx64\x64\clang_rt.asan_dynamic-x86_64.dll"
)
if not defined ASAN_RT (
    echo clang_rt.asan_dynamic-x86_64.dll not found under !VCToolsInstallDir!
    popd
    exit /b 1
)
copy /Y "!ASAN_RT!" "!ASAN_DIR!\clang_rt.asan_dynamic-x86_64.dll" >nul || (popd & exit /b 1)
copy /Y "!MUPDF_DIR!\mupdfcpp64.dll" "!ASAN_DIR!\mupdfcpp64.dll" >nul || (popd & exit /b 1)

set "LEAFLET_BRIDGE_DLL=%ASAN_DIR%\leaflet_mupdf_path_asan.dll"
set "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1:abort_on_error=1"

echo Running crash guard tests under AddressSanitizer...
"%PY_EXE%" -m unittest ^
    tests.test_native_crash_guard.NativeCrashGuardTests.test_mupdf_bridge_all_exports_on_stress_synthetic_pdfs ^
    tests.test_native_crash_guard.NativeCrashGuardTests.test_mupdf_bridge_real_corpus_no_crash ^
    -v
set "TEST_EXIT=%ERRORLEVEL%"

popd
exit /b %TEST_EXIT%
