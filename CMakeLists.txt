cmake_minimum_required(VERSION 3.16)
project(lessmsi VERSION 3.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LESSMSI_BUILD_TESTS "Build automated test suite" ON)
option(LESSMSI_BUILD_GUI "Build native Win32 GUI, Shell Namespace Extension, Service & msi.dll Shim (Windows only)" ON)
option(LESSMSI_BUILD_SHARED "Build C ABI shared library (liblessmsi / lessmsi.dll)" ON)

find_package(Threads REQUIRED)

# Global UTF-8 source & execution charset across ALL targets (prevents MSVC CP1252 mojibake)
if(MSVC)
    add_compile_options(/utf-8)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601 _CRT_SECURE_NO_WARNINGS)
else()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-finput-charset=UTF-8 -fexec-charset=UTF-8)
    endif()
    if(MINGW)
        # Zero-dependency static runtime linkage on Windows (fixes #225, #139, #83)
        add_link_options(-static -static-libgcc -static-libstdc++)
        add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601)
    endif()
endif()

set(LESSMSI_CORE_SOURCES
    src/core/utf_util.cpp
    src/core/hash_json.cpp
    src/core/cfbf.cpp
    src/core/msi_db.cpp
    src/core/cab_reader.cpp
    src/core/msi_extractor.cpp
    src/core/msi_inspector.cpp
    src/core/msi_editor.cpp
    src/core/msi_installer.cpp
    src/core/nse_core.cpp
    src/core/lessmsi_c.cpp
)

# Core cross-platform C/C++ static library (zero external DLL dependencies)
add_library(lessmsi_core STATIC ${LESSMSI_CORE_SOURCES})
set_target_properties(lessmsi_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(lessmsi_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(lessmsi_core PUBLIC Threads::Threads)
if(WIN32)
    target_link_libraries(lessmsi_core PUBLIC ole32 shell32 advapi32 user32 uuid)
endif()

if(MSVC)
    target_compile_options(lessmsi_core PRIVATE /W4)
else()
    target_compile_options(lessmsi_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# C ABI Shared Library (liblessmsi.so / liblessmsi.dylib / lessmsi.dll) for FFI (#69)
if(LESSMSI_BUILD_SHARED)
    add_library(lessmsi_shared SHARED src/core/lessmsi_c.cpp)
    set_target_properties(lessmsi_shared PROPERTIES
        OUTPUT_NAME "lessmsi"
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
    )
    if(WIN32)
        set_target_properties(lessmsi_shared PROPERTIES PREFIX "")
    endif()
    target_compile_definitions(lessmsi_shared PRIVATE LESSMSI_BUILD_SHARED=1)
    target_link_libraries(lessmsi_shared PRIVATE lessmsi_core)
endif()

# CLI executable (cross-platform: Linux, macOS, Windows)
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

# Drop-in msiexec.exe compatible Direct Installer CLI (cross-platform: Linux, macOS, Windows)
add_executable(lessmsi-exec
    src/exec/lessmsi_exec.cpp
    $<$<BOOL:${WIN32}>:resources/lessmsi_exec.rc>
)
target_link_libraries(lessmsi-exec PRIVATE lessmsi_core)
if(WIN32)
    target_link_libraries(lessmsi-exec PRIVATE shell32)
endif()
if(MSVC)
    target_link_options(lessmsi-exec PRIVATE /MANIFEST:NO)
endif()

# Native Win32 GUI, Explorer Helper, Shell Namespace Extension, Service & msi.dll Shim (Windows targets only)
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

    # Windows Explorer Shell Namespace Extension DLL (browse .msi/.msm/.msp as virtual folders)
    add_library(lessmsi-nse SHARED
        src/nse/lessmsi_nse.cpp
        src/nse/lessmsi_nse.def
        resources/lessmsi_nse.rc
    )
    set_target_properties(lessmsi-nse PROPERTIES
        OUTPUT_NAME "lessmsi-nse"
        PREFIX ""
    )
    target_link_libraries(lessmsi-nse PRIVATE
        lessmsi_core
        ole32
        oleaut32
        shell32
        shlwapi
        uuid
        advapi32
        user32
        gdi32
    )
    if(MINGW)
        target_link_options(lessmsi-nse PRIVATE -Wl,--kill-at -Wl,--enable-stdcall-fixup)
    endif()

    # Windows Direct Installer Service (msiserver serialized named-pipe queue replacement)
    add_executable(lessmsi-service
        src/service/lessmsi_service.cpp
        resources/lessmsi_service.rc
    )
    target_link_libraries(lessmsi-service PRIVATE
        lessmsi_core
        advapi32
        shell32
    )
    if(MINGW)
        target_link_options(lessmsi-service PRIVATE -municode)
    endif()

    # Drop-in app-local msi.dll C-API replacement shim (rename to msi.dll beside apps / Wine)
    add_library(lessmsi-msi SHARED
        src/msi_shim/lessmsi_msi_shim.cpp
        src/msi_shim/lessmsi_msi_shim.def
        resources/lessmsi_msi_shim.rc
    )
    set_target_properties(lessmsi-msi PROPERTIES
        OUTPUT_NAME "lessmsi-msi"
        PREFIX ""
    )
    target_link_libraries(lessmsi-msi PRIVATE
        lessmsi_core
        advapi32
        ole32
        shell32
        user32
    )
    if(MINGW)
        target_link_options(lessmsi-msi PRIVATE -Wl,--kill-at -Wl,--enable-stdcall-fixup)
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
