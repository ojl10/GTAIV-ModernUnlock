cmake_minimum_required(VERSION 3.20)
project(GTAIV_ModernUnlock LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "GTAIV.ModernUnlock targets Windows 32-bit (x86) only.")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR
        "GTA IV (GTAIV.exe) is a 32-bit (x86) executable, so this ASI plugin MUST be built as 32-bit.\n"
        "  MSVC:  cmake -B build -A Win32\n"
        "  MinGW: Use an i686/mingw32 toolchain (e.g. i686-w64-mingw32-g++).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The default settings file is also built into the mod, which writes it when there is none.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/config/GTAIV.ModernUnlock.ini" MODERNUNLOCK_DEFAULT_INI)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS config/GTAIV.ModernUnlock.ini)
configure_file(src/core/default_ini.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/default_ini.hpp" @ONLY)

set(MODERNUNLOCK_SOURCES
    src/core/config.cpp
    src/core/crash_handler.cpp
    src/core/hook.cpp
    src/core/logger.cpp
    src/core/paths.cpp
    src/core/pattern.cpp
    src/game/frame_clock.cpp
    src/game/game_vars.cpp
    src/game/scripts.cpp
    src/patches/adaptive_streaming.cpp
    src/patches/boot_diagnostics.cpp
    src/patches/companion.cpp
    src/patches/framerate_unlock.cpp
    src/patches/highfps_extra.cpp
    src/patches/vram_memory.cpp
    src/recorder/analysis.cpp
    src/recorder/recorder.cpp
    src/recorder/report.cpp
    src/runtime/exit_watch.cpp
    src/runtime/frame_limiter.cpp
    src/runtime/frame_loop.cpp
    src/runtime/memory_watch.cpp
    src/runtime/overlay.cpp
    src/runtime/pacing.cpp
    src/runtime/service.cpp
)

# Settings shared by the mod and its tests
add_library(ModernUnlockOptions INTERFACE)
target_include_directories(ModernUnlockOptions INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)
target_compile_definitions(ModernUnlockOptions INTERFACE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)
target_link_libraries(ModernUnlockOptions INTERFACE d3d9 dxgi version psapi user32 gdi32 kernel32 advapi32)
if(MSVC)
    target_compile_options(ModernUnlockOptions INTERFACE /W4 /EHsc /MP)
else()
    target_compile_options(ModernUnlockOptions INTERFACE -Wall -Wextra -Wno-missing-field-initializers)
    target_link_options(ModernUnlockOptions INTERFACE
        -static-libgcc -static-libstdc++ -static
        $<$<CONFIG:Release>:-s>
    )
endif()

add_library(ModernUnlockCore OBJECT ${MODERNUNLOCK_SOURCES})
target_link_libraries(ModernUnlockCore PUBLIC ModernUnlockOptions)

add_library(GTAIV.ModernUnlock SHARED src/dllmain.cpp)
target_link_libraries(GTAIV.ModernUnlock PRIVATE ModernUnlockCore)
set_target_properties(GTAIV.ModernUnlock PROPERTIES
    PREFIX ""
    OUTPUT_NAME "GTAIV.ModernUnlock"
    SUFFIX ".asi"
)
if(MSVC)
    target_link_options(GTAIV.ModernUnlock PRIVATE /DYNAMICBASE:NO)
endif()

add_custom_command(TARGET GTAIV.ModernUnlock POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/config/GTAIV.ModernUnlock.ini"
        "$<TARGET_FILE_DIR:GTAIV.ModernUnlock>/GTAIV.ModernUnlock.ini"
    COMMENT "Copying default GTAIV.ModernUnlock.ini alongside .asi"
)

option(BUILD_TESTS "Build offline tests" OFF)
set(GTAIV_EXE "" CACHE FILEPATH "GTAIV.exe 1.2.0.59, to check the patches against (optional)")
if(BUILD_TESTS)
    enable_testing()

    function(modernunlock_test name)
        add_executable(${name} ${ARGN})
        target_link_libraries(${name} PRIVATE ModernUnlockCore)
    endfunction()

    modernunlock_test(GTAIV.ModernUnlock.Tests tests/unit_tests.cpp)
    add_test(NAME UnitTests COMMAND GTAIV.ModernUnlock.Tests)

    modernunlock_test(GTAIV.ModernUnlock.FeatureTests tests/feature_tests.cpp)
    add_test(NAME FeatureTests COMMAND GTAIV.ModernUnlock.FeatureTests)

    # Needs a graphics card, so it is not part of the automatic run.
    modernunlock_test(GTAIV.ModernUnlock.Preview tests/preview.cpp)

    modernunlock_test(GTAIV.ModernUnlock.ExeTests tests/exe_tests.cpp)
    if(GTAIV_EXE)
        add_test(NAME ExeTests COMMAND GTAIV.ModernUnlock.ExeTests "${GTAIV_EXE}")
    endif()
endif()
