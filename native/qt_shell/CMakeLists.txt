cmake_minimum_required(VERSION 3.24)
project(leaflet_qt LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets PrintSupport)

add_executable(leaflet-qt WIN32
    src/main.cpp
    src/native_profile.h
    src/native_profile.cpp
    src/raster_pool.h
    src/raster_pool.cpp
    src/native_editor.h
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
    src/window_chrome.h
    src/window_chrome.cpp
    src/home_page.h
    src/home_page.cpp
    src/dx12_canvas.h
    src/dx12_canvas.cpp
    src/main_window.h
    src/main_window.cpp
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
    shell32
    user32
    kernel32
    dwmapi
)

if(MSVC)
    target_compile_definitions(leaflet-qt PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(leaflet-qt PRIVATE /W4 /permissive- /utf-8)
endif()
