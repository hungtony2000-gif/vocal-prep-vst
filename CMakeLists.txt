cmake_minimum_required(VERSION 3.22)
project(VocalPrep VERSION 4.2.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_subdirectory(JUCE)

juce_add_plugin(VocalPrep
    COMPANY_NAME "HungAudio"
    PLUGIN_MANUFACTURER_CODE Hung
    PLUGIN_CODE Vprp
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    FORMATS VST3 Standalone
    PRODUCT_NAME "VocalPrep"
)

target_sources(VocalPrep PRIVATE
    src/VocalPrepPlugin.cpp
)

target_compile_options(VocalPrep PUBLIC
    $<$<CXX_COMPILER_ID:MSVC>:/utf-8>
)

target_compile_definitions(VocalPrep PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
)

target_link_libraries(VocalPrep
    PRIVATE
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
)
