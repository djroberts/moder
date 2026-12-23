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
    src/ModDestinations.cpp
    src/ui/ModerLookAndFeel.cpp
    src/ui/Knob.cpp
    src/ui/VoicingPanel.cpp
    src/ui/EnvelopeDisplay.cpp
    src/ui/WaveDisplay.cpp
    src/ui/NoiseView.cpp
    src/ui/SculptEditor.cpp
    src/ui/OscPanel.cpp
    src/ui/FmPanel.cpp
    src/ui/CurveEditor.cpp
    src/ui/LanePanel.cpp
    src/ui/ModUI.cpp
    src/ui/LfoPanel.cpp
    src/ui/BusPanel.cpp
    src/ui/SeqPanel.cpp
    src/fx/Effects.cpp)

target_compile_definitions(Moder PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    MODER_PRESET_DIR="${MODER_PRESET_DIR}")

target_link_libraries(Moder
    PRIVATE
        moder_engine
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)
