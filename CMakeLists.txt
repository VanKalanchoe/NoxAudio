cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vendors/vcpkg/scripts/buildsystems/vcpkg.cmake")
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/vendors/vcpkg/scripts/buildsystems/vcpkg.cmake" CACHE STRING "Vcpkg toolchain file")
endif()

project(NoxAudio VERSION 0.1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_GENERATOR MATCHES "Visual Studio")
    set(CMAKE_VS_GLOBALS "UseMultiToolTask=true" "EnforceProcessCountAcrossBuilds=true")
endif()
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/MP>)
endif()

option(NOXAUDIO_BUILD_TESTS "Build standalone NoxAudio verification tests" ON)
option(NOXAUDIO_BUILD_TOOLS "Build the NoxAudio command-line tools (NoxSongRender)" ON)

# -----------------------------------------------------------------------------
# Third-Party Dependencies
# -----------------------------------------------------------------------------
find_package(Threads REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(yaml-cpp CONFIG REQUIRED)

# miniaudio (header + stb_vorbis in extras/)
set(NOXAUDIO_MINIAUDIO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendors/miniaudio" CACHE PATH "Path to miniaudio")
if(NOT EXISTS "${NOXAUDIO_MINIAUDIO_DIR}/miniaudio.h")
    message(FATAL_ERROR "miniaudio not found in '${NOXAUDIO_MINIAUDIO_DIR}'. Run scripts/install_dependencies.bat (Windows) or scripts/install_dependencies.sh (macOS) first.")
endif()

# Steam Audio SDK (phonon.h + phonon.lib / phonon.dll / libphonon.dylib)
set(NOXAUDIO_STEAMAUDIO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendors/steamaudio" CACHE PATH "Path to Steam Audio SDK")
if(NOT EXISTS "${NOXAUDIO_STEAMAUDIO_DIR}/include/phonon.h")
    message(FATAL_ERROR "Steam Audio SDK not found in '${NOXAUDIO_STEAMAUDIO_DIR}'. Run scripts/install_dependencies.bat (Windows) or scripts/install_dependencies.sh (macOS) first.")
endif()

if(WIN32)
    set(NOXAUDIO_PHONON_LIB "${NOXAUDIO_STEAMAUDIO_DIR}/lib/windows-x64/phonon.lib")
    set(NOXAUDIO_PHONON_DLL "${NOXAUDIO_STEAMAUDIO_DIR}/lib/windows-x64/phonon.dll")
elseif(APPLE)
    set(NOXAUDIO_PHONON_LIB "${NOXAUDIO_STEAMAUDIO_DIR}/lib/osx/libphonon.dylib")
else()
    set(NOXAUDIO_PHONON_LIB "${NOXAUDIO_STEAMAUDIO_DIR}/lib/linux-x64/libphonon.so")
endif()

if(NOT EXISTS "${NOXAUDIO_PHONON_LIB}")
    message(FATAL_ERROR "Steam Audio library not found at '${NOXAUDIO_PHONON_LIB}'. Run scripts/install_dependencies.bat (Windows) or scripts/install_dependencies.sh (macOS) first.")
endif()

add_library(SteamAudio::Phonon SHARED IMPORTED)
set_target_properties(SteamAudio::Phonon PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${NOXAUDIO_STEAMAUDIO_DIR}/include"
)
if(WIN32)
    set_target_properties(SteamAudio::Phonon PROPERTIES
        IMPORTED_IMPLIB "${NOXAUDIO_PHONON_LIB}"
        IMPORTED_LOCATION "${NOXAUDIO_PHONON_DLL}"
    )
else()
    set_target_properties(SteamAudio::Phonon PROPERTIES
        IMPORTED_LOCATION "${NOXAUDIO_PHONON_LIB}"
    )
endif()

# -----------------------------------------------------------------------------
# NoxAudio Static Library
# -----------------------------------------------------------------------------
file(GLOB_RECURSE NOXAUDIO_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/NoxAudio/*.h"
)
file(GLOB_RECURSE NOXAUDIO_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
)

add_library(NoxAudio STATIC ${NOXAUDIO_HEADERS} ${NOXAUDIO_SOURCES})
add_library(NoxAudio::Core ALIAS NoxAudio)
add_library(NoxAudio::NoxAudio ALIAS NoxAudio)

target_include_directories(NoxAudio
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${NOXAUDIO_MINIAUDIO_DIR}"
)

target_compile_features(NoxAudio PUBLIC cxx_std_20)
target_compile_definitions(NoxAudio
    PUBLIC
        GLM_FORCE_EXPLICIT_CTOR
        GLM_FORCE_RADIANS
        GLM_FORCE_DEPTH_ZERO_TO_ONE
        GLM_ENABLE_EXPERIMENTAL
    PRIVATE
        MA_NO_ENCODING
        MA_NO_GENERATION
        MA_NO_ENGINE
        MA_NO_NODE_GRAPH
        MA_NO_RESOURCE_MANAGER
        $<$<BOOL:${APPLE}>:MA_NO_RUNTIME_LINKING>
        $<$<BOOL:${WIN32}>:NOMINMAX>
        $<$<BOOL:${WIN32}>:WIN32_LEAN_AND_MEAN>
        _CRT_SECURE_NO_WARNINGS
)

target_link_libraries(NoxAudio
    PUBLIC
        glm::glm
        SteamAudio::Phonon
    PRIVATE
        yaml-cpp::yaml-cpp
        Threads::Threads
        $<$<BOOL:${WIN32}>:avrt>
)

if(APPLE)
    target_link_libraries(NoxAudio PUBLIC
        "-framework CoreFoundation"
        "-framework CoreAudio"
        "-framework AudioToolbox"
    )
elseif(UNIX)
    target_link_libraries(NoxAudio PRIVATE dl m)
endif()

# -----------------------------------------------------------------------------
# Standalone Verification Tests
# -----------------------------------------------------------------------------
if(NOXAUDIO_BUILD_TESTS)
    enable_testing()
    add_executable(NoxAudioTest tests/NoxAudioTest/main.cpp)
    target_link_libraries(NoxAudioTest PRIVATE NoxAudio::Core)
    target_compile_features(NoxAudioTest PRIVATE cxx_std_20)

    if(WIN32 AND EXISTS "${NOXAUDIO_PHONON_DLL}")
        add_custom_command(TARGET NoxAudioTest POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${NOXAUDIO_PHONON_DLL}"
                "$<TARGET_FILE_DIR:NoxAudioTest>"
        )
    elseif(APPLE AND EXISTS "${NOXAUDIO_PHONON_LIB}")
        set_target_properties(NoxAudioTest PROPERTIES
            BUILD_RPATH "@loader_path;${NOXAUDIO_STEAMAUDIO_DIR}/lib/osx"
            INSTALL_RPATH "@loader_path"
        )
        add_custom_command(TARGET NoxAudioTest POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${NOXAUDIO_PHONON_LIB}"
                "$<TARGET_FILE_DIR:NoxAudioTest>"
        )
    elseif(UNIX AND EXISTS "${NOXAUDIO_PHONON_LIB}")
        set_target_properties(NoxAudioTest PROPERTIES
            BUILD_RPATH "$ORIGIN;${NOXAUDIO_STEAMAUDIO_DIR}/lib/linux-x64"
            INSTALL_RPATH "$ORIGIN"
        )
        add_custom_command(TARGET NoxAudioTest POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${NOXAUDIO_PHONON_LIB}"
                "$<TARGET_FILE_DIR:NoxAudioTest>"
        )
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md")
        add_custom_command(TARGET NoxAudioTest POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
                "$<TARGET_FILE_DIR:NoxAudioTest>/THIRD_PARTY_NOTICES.md"
        )
    endif()
    if(EXISTS "${NOXAUDIO_STEAMAUDIO_DIR}/THIRDPARTY.md")
        add_custom_command(TARGET NoxAudioTest POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${NOXAUDIO_STEAMAUDIO_DIR}/THIRDPARTY.md"
                "$<TARGET_FILE_DIR:NoxAudioTest>/STEAMAUDIO_THIRDPARTY.md"
        )
    endif()

    add_test(NAME NoxAudioTest COMMAND NoxAudioTest)
endif()

# -----------------------------------------------------------------------------
# Command-Line Tools
# -----------------------------------------------------------------------------
# NoxSongRender: renders the demo songs or a MIDI file to a WAV with the built-in instruments (NoxAudio/Music.h).
function(noxaudio_copy_runtime target)
    if(WIN32 AND EXISTS "${NOXAUDIO_PHONON_DLL}")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${NOXAUDIO_PHONON_DLL}" "$<TARGET_FILE_DIR:${target}>")
    elseif(APPLE AND EXISTS "${NOXAUDIO_PHONON_LIB}")
        set_target_properties(${target} PROPERTIES
            BUILD_RPATH "@loader_path;${NOXAUDIO_STEAMAUDIO_DIR}/lib/osx" INSTALL_RPATH "@loader_path")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${NOXAUDIO_PHONON_LIB}" "$<TARGET_FILE_DIR:${target}>")
    elseif(UNIX AND EXISTS "${NOXAUDIO_PHONON_LIB}")
        set_target_properties(${target} PROPERTIES
            BUILD_RPATH "$ORIGIN;${NOXAUDIO_STEAMAUDIO_DIR}/lib/linux-x64" INSTALL_RPATH "$ORIGIN")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${NOXAUDIO_PHONON_LIB}" "$<TARGET_FILE_DIR:${target}>")
    endif()
endfunction()

if(NOXAUDIO_BUILD_TOOLS)
    add_executable(NoxSongRender tools/NoxSongRender/main.cpp)
    target_link_libraries(NoxSongRender PRIVATE NoxAudio::Core)
    target_compile_features(NoxSongRender PRIVATE cxx_std_20)
    noxaudio_copy_runtime(NoxSongRender)
endif()
