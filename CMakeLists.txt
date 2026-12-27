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

add_library(GTAIV.ModernUnlock SHARED
    src/dllmain.cpp
    src/core/logger.cpp
    src/core/config.cpp
    src/core/pattern.cpp
    src/core/hook.cpp
    src/core/crash_handler.cpp
    src/game/game_vars.cpp
    src/patches/boot_diagnostics.cpp
    src/patches/vram_memory.cpp
    src/patches/framerate_unlock.cpp
)

set_target_properties(GTAIV.ModernUnlock PROPERTIES
    PREFIX ""
    OUTPUT_NAME "GTAIV.ModernUnlock"
    SUFFIX ".asi"
)

target_include_directories(GTAIV.ModernUnlock PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(GTAIV.ModernUnlock PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)

if(MSVC)
    target_compile_options(GTAIV.ModernUnlock PRIVATE /W4 /EHsc /MP)
    target_link_options(GTAIV.ModernUnlock PRIVATE /DYNAMICBASE:NO)
else()
    target_compile_options(GTAIV.ModernUnlock PRIVATE
        -Wall -Wextra -Wno-missing-field-initializers
        $<$<CONFIG:Release>:-DNDEBUG>
    )
    target_link_options(GTAIV.ModernUnlock PRIVATE
        -static-libgcc -static-libstdc++ -static
        $<$<CONFIG:Release>:-s>
    )
endif()

target_link_libraries(GTAIV.ModernUnlock PRIVATE
    d3d9
    dxgi
    version
    psapi
    user32
    kernel32
    advapi32
)

add_custom_command(TARGET GTAIV.ModernUnlock POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/config/GTAIV.ModernUnlock.ini"
        "$<TARGET_FILE_DIR:GTAIV.ModernUnlock>/GTAIV.ModernUnlock.ini"
    COMMENT "Copying default GTAIV.ModernUnlock.ini alongside .asi"
)

option(BUILD_TESTS "Build offline unit tests" OFF)
if(BUILD_TESTS)
    enable_testing()

    add_executable(GTAIV.ModernUnlock.Tests
        tests/unit_tests.cpp
        src/core/config.cpp
        src/core/logger.cpp
        src/core/pattern.cpp
        src/core/hook.cpp
    )

    set_target_properties(GTAIV.ModernUnlock.Tests PROPERTIES
        OUTPUT_NAME "GTAIV.ModernUnlock.Tests"
    )

    target_include_directories(GTAIV.ModernUnlock.Tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    target_compile_definitions(GTAIV.ModernUnlock.Tests PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
        _WIN32_WINNT=0x0A00
        WINVER=0x0A00
    )

    if(MSVC)
        target_compile_options(GTAIV.ModernUnlock.Tests PRIVATE /W4 /EHsc /MP)
    else()
        target_compile_options(GTAIV.ModernUnlock.Tests PRIVATE
            -Wall -Wextra -Wno-missing-field-initializers
            $<$<CONFIG:Release>:-DNDEBUG>
        )
        target_link_options(GTAIV.ModernUnlock.Tests PRIVATE
            -static-libgcc -static-libstdc++ -static
            $<$<CONFIG:Release>:-s>
        )
    endif()

    target_link_libraries(GTAIV.ModernUnlock.Tests PRIVATE
        user32
        kernel32
    )

    add_test(NAME GTAIV.ModernUnlock.Tests COMMAND GTAIV.ModernUnlock.Tests)
endif()
