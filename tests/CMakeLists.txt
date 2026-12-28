add_executable(moder_engine_tests EngineTests.cpp)
target_link_libraries(moder_engine_tests PRIVATE moder_engine)
target_compile_definitions(moder_engine_tests PRIVATE MODER_TEST_PRESETS_DIR="${CMAKE_SOURCE_DIR}/presets")
add_test(NAME moder_engine_tests COMMAND moder_engine_tests)

# Headless test of the real plugin processor (needs the JUCE plugin target).
if(TARGET Moder)
    add_executable(moder_plugin_tests PluginTests.cpp)
    target_link_libraries(moder_plugin_tests PRIVATE Moder)
    # JUCE modules are compiled into the plugin's shared-code target; reuse its includes/defines
    # instead of compiling JUCE a second time.
    target_include_directories(moder_plugin_tests PRIVATE $<TARGET_PROPERTY:Moder,INCLUDE_DIRECTORIES>)
    target_compile_definitions(moder_plugin_tests PRIVATE $<TARGET_PROPERTY:Moder,COMPILE_DEFINITIONS>)
    target_compile_definitions(moder_plugin_tests PRIVATE MODER_TEST_PRESETS_DIR="${CMAKE_SOURCE_DIR}/presets")
    # main() keeps many whole processors on its stack (~1 MB each): more than the default 8 MB main-thread stack
    if(APPLE)
        target_link_options(moder_plugin_tests PRIVATE "LINKER:-stack_size,0x4000000")
    elseif(UNIX)
        target_link_options(moder_plugin_tests PRIVATE "LINKER:-z,stacksize=67108864")
    endif()
    add_test(NAME moder_plugin_tests COMMAND moder_plugin_tests)
endif()

# Factory patch generator (tools/patchgen): moder_patchgen presets/Patches. See docs/PATCHES.md.
if(TARGET Moder)
    add_executable(moder_patchgen ${CMAKE_SOURCE_DIR}/tools/patchgen/PatchGen.cpp)
    target_link_libraries(moder_patchgen PRIVATE Moder)
    target_include_directories(moder_patchgen PRIVATE $<TARGET_PROPERTY:Moder,INCLUDE_DIRECTORIES>)
    target_compile_definitions(moder_patchgen PRIVATE $<TARGET_PROPERTY:Moder,COMPILE_DEFINITIONS>)
endif()
