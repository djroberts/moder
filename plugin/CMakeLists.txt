juce_add_plugin(Moder
    PRODUCT_NAME "Moder"
    COMPANY_NAME "Gargoyle"
    BUNDLE_ID "com.gargoyle.moder"
    PLUGIN_MANUFACTURER_CODE Grgl
    VST3_CATEGORIES Instrument Synth
    PLUGIN_CODE Mdr1
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    COPY_PLUGIN_AFTER_BUILD ${MODER_COPY_PLUGIN}
    FORMATS AU VST3 Standalone)

target_sources(Moder PRIVATE
    src/PluginProcessor.cpp
    src/PluginEditor.cpp
    src/SourceManager.cpp
    src/LibraryIndex.cpp
    src/ModDestinations.cpp
    src/DxLibrary.cpp
    src/PdLibrary.cpp
    src/ui/DxBrowser.cpp
    src/ui/ModerLookAndFeel.cpp
    src/ui/Knob.cpp
    src/ui/VoicingPanel.cpp
    src/ui/EnvelopeDisplay.cpp
    src/ui/WaveDisplay.cpp
    src/ui/ZoneEditor.cpp
    src/ui/SpectralEditor.cpp
    src/ui/WaveChainEditor.cpp
    src/ui/FmEditor.cpp
    src/ui/GranularEditor.cpp
    src/ui/NoiseView.cpp
    src/ui/SculptEditor.cpp
    src/ui/OscPanel.cpp
    src/ui/Vco64Table.cpp
    src/ui/PdEditor.cpp
    src/ui/FmPanel.cpp
    src/ui/CurveEditor.cpp
    src/ui/LanePanel.cpp
    src/ui/ModUI.cpp
    src/ui/LfoPanel.cpp
    src/ui/BusPanel.cpp
    src/ui/RoutingView.cpp
    src/ui/ModSeqPanel.cpp
    src/ui/ArpSeqPanel.cpp
    src/ui/EnvSeqPanel.cpp
    src/fx/Effects.cpp)

target_compile_definitions(Moder PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    MODER_PRESET_DIR="${MODER_PRESET_DIR}")

# -Wswitch-enum (from JUCE's recommended flags) fires even on switches with a `default:`; the engine
# uses defaults deliberately for large enums. Plain -Wswitch still catches unhandled values otherwise.
# Linked after juce_recommended_warning_flags so it comes later on the command line and wins.
add_library(moder_warning_overrides INTERFACE)
target_compile_options(moder_warning_overrides INTERFACE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wno-switch-enum>)

target_link_libraries(Moder
    PRIVATE
        moder_engine
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
        moder_warning_overrides)
