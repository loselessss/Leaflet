cmake_minimum_required(VERSION 3.24)
project(leaflet_qt LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets PrintSupport Network)

set(LEAFLET_VERSION_STR "1.45.1")
set(LEAFLET_META_PY "${CMAKE_CURRENT_SOURCE_DIR}/../../pdfeditor/meta.py")
if(EXISTS "${LEAFLET_META_PY}")
    file(READ "${LEAFLET_META_PY}" LEAFLET_META_TEXT)
    if(LEAFLET_META_TEXT MATCHES "APP_VERSION[ \t]*=[ \t]*\"([0-9]+\\.[0-9]+\\.[0-9]+)\"")
        set(LEAFLET_VERSION_STR "${CMAKE_MATCH_1}")
    endif()
endif()
string(REPLACE "." ";" LEAFLET_VER_PARTS "${LEAFLET_VERSION_STR}")
list(GET LEAFLET_VER_PARTS 0 LEAFLET_VER_MAJOR)
list(GET LEAFLET_VER_PARTS 1 LEAFLET_VER_MINOR)
list(GET LEAFLET_VER_PARTS 2 LEAFLET_VER_PATCH)
set(LEAFLET_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/spdf.ico")
file(TO_CMAKE_PATH "${LEAFLET_ICON_PATH}" LEAFLET_ICON_PATH)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/leaflet.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/leaflet.rc"
    @ONLY
)

add_executable(leaflet-qt WIN32
    "${CMAKE_CURRENT_BINARY_DIR}/leaflet.rc"
    src/main.cpp
    src/native_profile.h
    src/native_profile.cpp
    src/raster_pool.h
    src/raster_pool.cpp
    src/annotation_dialog.h
    src/form_popup.h
    src/form_popup.cpp
    src/hwpx_editor_dialog.h
    src/hwpx_editor_dialog.cpp
    src/i18n.h
    src/signature_dialog.h
    src/signature_dialog.cpp
    src/pdf_tools_dialogs.h
    src/ocr_dialog.h
    src/ocr_dialog.cpp
    src/page_organizer_dialog.h
    src/native_editor.h
    src/native_editor.cpp
    src/d2d_api.h
    src/d2d_api.cpp
    src/pdf_bridge.h
    src/pdf_bridge.cpp
    src/scene_service.h
    src/scene_service.cpp
    src/fluent_icons.h
    src/fluent_icons.cpp
    src/fluent_theme.h
    src/fluent_theme.cpp
    src/settings_store.h
    src/settings_store.cpp
    src/updater.h
    src/updater.cpp
    src/window_chrome.h
    src/window_chrome.cpp
    src/windows_save_dialog.h
    src/windows_save_dialog.cpp
    src/windows_share.h
    src/windows_share.cpp
    src/home_page.h
    src/home_page.cpp
    src/dx12_canvas.h
    src/dx12_canvas.cpp
    src/reader_tab.h
    src/reader_tab.cpp
    src/print_dialog.cpp
    src/app_dialogs.cpp
    src/main_window.h
    src/main_window.cpp
    src/native_self_test.cpp
)

target_include_directories(leaflet-qt PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/../d2d_renderer"
)

target_link_libraries(leaflet-qt PRIVATE
    psapi
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::PrintSupport
    Qt6::Network
    shell32
    user32
    kernel32
    advapi32
    dwmapi
    runtimeobject
    ole32
    uuid
)

if(MSVC)
    target_compile_definitions(leaflet-qt PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN
        LEAFLET_APP_VERSION="${LEAFLET_VERSION_STR}"
    )
    target_compile_options(leaflet-qt PRIVATE /W4 /permissive- /utf-8)
endif()

# Headless native PDF editor / tool worker (replaces Python leaflet-editor.exe)
if(DEFINED LEAFLET_MUPDF_SDK AND EXISTS "${LEAFLET_MUPDF_SDK}/include/mupdf/functions.h")
    set(LEAFLET_WORKER_DESC "Leaflet PDF Editor Worker")
    set(LEAFLET_WORKER_INTERNAL "leaflet-editor")
    set(LEAFLET_WORKER_FILENAME "leaflet-editor.exe")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/src/leaflet_worker.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/leaflet_editor.rc"
        @ONLY
    )

    add_executable(leaflet-editor
        "${CMAKE_CURRENT_BINARY_DIR}/leaflet_editor.rc"
        src/editor_worker/editor_worker_main.cpp
        src/editor_worker/editor_pdf_ops.h
        src/editor_worker/editor_pdf_ops.cpp
    )

    target_include_directories(leaflet-editor PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${LEAFLET_MUPDF_SDK}/include"
    )

    target_link_libraries(leaflet-editor PRIVATE
        Qt6::Core
        Qt6::Gui
        "${LEAFLET_MUPDF_SDK}/lib/mupdfcpp64.lib"
        delayimp.lib
        kernel32
    )

    if(MSVC)
        target_compile_definitions(leaflet-editor PRIVATE
            NOMINMAX WIN32_LEAN_AND_MEAN
        )
        target_compile_options(leaflet-editor PRIVATE /W4 /permissive- /utf-8)
        target_link_options(leaflet-editor PRIVATE /DELAYLOAD:mupdfcpp64.dll)
    endif()

    # Headless native OCR worker (ONNX Runtime C API + MuPDF direct render)
    set(LEAFLET_WORKER_DESC "Leaflet OCR Worker")
    set(LEAFLET_WORKER_INTERNAL "leaflet-ocr")
    set(LEAFLET_WORKER_FILENAME "leaflet-ocr.exe")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/src/leaflet_worker.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/leaflet_ocr.rc"
        @ONLY
    )

    add_executable(leaflet-ocr
        "${CMAKE_CURRENT_BINARY_DIR}/leaflet_ocr.rc"
        src/ocr_worker/ocr_worker_main.cpp
        src/ocr_worker/ocr_image_ops.h
        src/ocr_worker/ocr_image_ops.cpp
        src/ocr_worker/ocr_onnx_engine.h
        src/ocr_worker/ocr_onnx_engine.cpp
    )

    target_include_directories(leaflet-ocr PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${LEAFLET_MUPDF_SDK}/include"
    )

    target_link_libraries(leaflet-ocr PRIVATE
        Qt6::Core
        "${LEAFLET_MUPDF_SDK}/lib/mupdfcpp64.lib"
        delayimp.lib
        kernel32
    )

    if(MSVC)
        target_compile_definitions(leaflet-ocr PRIVATE
            NOMINMAX WIN32_LEAN_AND_MEAN QT_NO_VERSION_TAGGING
        )
        target_compile_options(leaflet-ocr PRIVATE /W4 /permissive- /utf-8)
        target_link_options(leaflet-ocr PRIVATE /DELAYLOAD:mupdfcpp64.dll /DELAYLOAD:Qt6Core.dll)
    endif()
else()
    message(WARNING "LEAFLET_MUPDF_SDK not set or missing mupdf/functions.h; skipping leaflet-editor and leaflet-ocr targets")
endif()
