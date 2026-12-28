cmake_minimum_required(VERSION 3.26)

project(Moder VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MODER_BUILD_PLUGIN "Build the JUCE plugin (fetches JUCE)" ON)
option(MODER_BUILD_TESTS "Build engine unit tests" ON)
option(MODER_COPY_PLUGIN "Copy built plugins to the system plugin folders" OFF)
option(MODER_COPY_PRESETS "Copy presets/ to the user presets folder on build" ON)

# Where presets (wavetables etc.) are installed for the user. Override with -DMODER_PRESET_DIR=...
if(WIN32)
    set(_moder_home "$ENV{USERPROFILE}")
else()
    set(_moder_home "$ENV{HOME}")
endif()
set(MODER_PRESET_DIR "${_moder_home}/Documents/Moder/Presets" CACHE PATH "User preset install location")

# DSP engine: pure C++, no framework dependencies.
add_subdirectory(engine)

if(MODER_COPY_PRESETS)
    # The bundled folder used to be "wavetables". Copying onto it on a case-insensitive filesystem
    # would keep the old name, so rename an installed lowercase folder first (via a temp name).
    file(GLOB _moder_installed RELATIVE "${MODER_PRESET_DIR}" "${MODER_PRESET_DIR}/*")
    if("wavetables" IN_LIST _moder_installed AND NOT "Wavetables" IN_LIST _moder_installed)
        file(RENAME "${MODER_PRESET_DIR}/wavetables" "${MODER_PRESET_DIR}/wavetables.moder-rename")
        file(RENAME "${MODER_PRESET_DIR}/wavetables.moder-rename" "${MODER_PRESET_DIR}/Wavetables")
        message(STATUS "Renamed ${MODER_PRESET_DIR}/wavetables to Wavetables")
    endif()
    # The generated "Weird" wavetable folder is now "Misc"; move an installed one so it isn't left behind.
    set(_moder_wt "${MODER_PRESET_DIR}/Wavetables/Moder")
    if(IS_DIRECTORY "${_moder_wt}/Weird" AND NOT EXISTS "${_moder_wt}/Misc")
        file(RENAME "${_moder_wt}/Weird" "${_moder_wt}/Misc")
        message(STATUS "Renamed ${_moder_wt}/Weird to Misc")
    endif()
    add_custom_target(moder_presets ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "${MODER_PRESET_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                "${CMAKE_SOURCE_DIR}/presets" "${MODER_PRESET_DIR}"
        COMMENT "Copying presets to ${MODER_PRESET_DIR}")
endif()

if(MODER_BUILD_PLUGIN)
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 9.0.7
        GIT_SHALLOW ON)
    FetchContent_MakeAvailable(JUCE)
    add_subdirectory(plugin)
endif()

# After the plugin, so the plugin test can link against its target.
if(MODER_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
