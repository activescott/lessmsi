cmake_minimum_required(VERSION 3.16)
project(lessmsi VERSION 3.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LESSMSI_BUILD_TESTS "Build automated test suite" ON)
option(LESSMSI_BUILD_GUI "Build native Win32 GUI (Windows only)" ON)

# Zero-dependency static runtime linkage on Windows (single portable EXE, fixes #225, #139, #83)
if(MINGW)
    add_link_options(-static -static-libgcc -static-libstdc++)
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601)
elseif(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601 _CRT_SECURE_NO_WARNINGS)
endif()

# Core cross-platform C/C++ library (zero external DLL dependencies)
add_library(lessmsi_core STATIC
    src/core/utf_util.cpp
    src/core/cfbf.cpp
    src/core/msi_db.cpp
    src/core/cab_reader.cpp
    src/core/msi_extractor.cpp
)

target_include_directories(lessmsi_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
    target_compile_options(lessmsi_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(lessmsi_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# CLI executable (cross-platform: Linux, Windows, macOS)
add_executable(lessmsi
    src/cli/main.cpp
    $<$<BOOL:${WIN32}>:resources/lessmsi_cli.rc>
)
target_link_libraries(lessmsi PRIVATE lessmsi_core)
if(WIN32)
    target_link_libraries(lessmsi PRIVATE shell32)
endif()
if(MSVC)
    target_link_options(lessmsi PRIVATE /MANIFEST:NO)
endif()

# Native Win32 GUI + Explorer Shortcut Helper (Windows targets only)
if(WIN32 AND LESSMSI_BUILD_GUI)
    add_executable(lessmsi-gui WIN32
        src/gui/main_gui.cpp
        resources/lessmsi_gui.rc
    )
    target_link_libraries(lessmsi-gui PRIVATE
        lessmsi_core
        comctl32
        comdlg32
        shell32
        shlwapi
        dwmapi
        uxtheme
        ole32
        gdi32
        user32
        advapi32
    )
    if(MINGW)
        target_link_options(lessmsi-gui PRIVATE -municode)
    elseif(MSVC)
        target_link_options(lessmsi-gui PRIVATE /MANIFEST:NO)
    endif()

    add_executable(AddWindowsExplorerShortcut
        src/explorer_helper/main.cpp
        resources/explorer_helper.rc
    )
    target_link_libraries(AddWindowsExplorerShortcut PRIVATE
        lessmsi_core
        advapi32
        shell32
    )
    if(MINGW)
        target_link_options(AddWindowsExplorerShortcut PRIVATE -municode)
    endif()
endif()

# Automated Test Suite
if(LESSMSI_BUILD_TESTS)
    enable_testing()
    add_executable(lessmsi_tests
        tests/test_main.cpp
    )
    target_link_libraries(lessmsi_tests PRIVATE lessmsi_core)
    target_compile_definitions(lessmsi_tests PRIVATE
        LESSMSI_TEST_FILES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/TestFiles"
        LESSMSI_CLI_PATH="$<TARGET_FILE:lessmsi>"
    )
    add_test(NAME lessmsi_unit_and_fixture_tests COMMAND lessmsi_tests)
endif()
