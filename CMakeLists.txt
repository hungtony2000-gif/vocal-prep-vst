cmake_minimum_required(VERSION 3.22)
project(VocalPrep VERSION 4.5.0)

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

if(WIN32)
    set(ASIO_SDK_DIR "${CMAKE_SOURCE_DIR}/third_party/asiosdk/common" CACHE PATH "ASIO SDK common headers")
    option(REQUIRE_ASIO "Require the Steinberg ASIO headers for karaoke" OFF)
    set(karaoke_asio 0)
    if(EXISTS "${ASIO_SDK_DIR}/iasiodrv.h")
        set(karaoke_asio 1)
    elseif(REQUIRE_ASIO)
        message(FATAL_ERROR "Missing ${ASIO_SDK_DIR}/iasiodrv.h. Set ASIO_SDK_DIR to the Steinberg SDK common header directory.")
    else()
        message(WARNING "Missing ${ASIO_SDK_DIR}/iasiodrv.h. Karaoke will use Windows Audio Shared only.")
    endif()

    juce_add_plugin(VocalPrepKaraoke
        COMPANY_NAME "HungAudio"
        PLUGIN_MANUFACTURER_CODE Hung
        PLUGIN_CODE Vpka
        PRODUCT_NAME "VocalPrep Karaoke"
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT FALSE
        NEEDS_MIDI_OUTPUT FALSE
        FORMATS Standalone
        COPY_PLUGIN_AFTER_BUILD FALSE)
    target_sources(VocalPrepKaraoke PRIVATE src/Karaoke.cpp
        Source/DSP/VocalChannelStrip.cpp
        Source/DSP/BeatGlueProcessor.cpp
        Source/DSP/BeatKeyDetector.cpp
        Source/DSP/VocalAutoTuneProcessor.cpp
        Source/DSP/SystemBeatInput.cpp)
    target_compile_features(VocalPrepKaraoke PRIVATE cxx_std_20)
    target_link_libraries(VocalPrepKaraoke PRIVATE Mmdevapi)
    target_link_libraries(VocalPrepKaraoke PRIVATE juce::juce_audio_utils juce::juce_dsp PUBLIC juce::juce_recommended_config_flags)
    target_compile_options(VocalPrepKaraoke PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    target_compile_definitions(VocalPrepKaraoke PUBLIC
        VOCALPREP_KARAOKE_MODE=1 JUCE_ASIO=${karaoke_asio} JUCE_ASIO_USE_EXTERNAL_SDK=${karaoke_asio}
        JUCE_WASAPI=1 JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    if(karaoke_asio)
        target_include_directories(VocalPrepKaraoke PRIVATE "${ASIO_SDK_DIR}")
    endif()
    set_target_properties(VocalPrepKaraoke_Standalone PROPERTIES OUTPUT_NAME VocalPrepKaraoke)
    # JUCE modules compile into this target. No prebuilt /MD code or neural runtime is linked.
    set_target_properties(VocalPrepKaraoke VocalPrepKaraoke_Standalone PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    add_executable(KaraokeTests EXCLUDE_FROM_ALL tests/KaraokeTests.cpp)
    foreach(target VocalPrepKaraoke_Standalone KaraokeTests)
        target_compile_options(${target} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    endforeach()
    target_compile_features(KaraokeTests PRIVATE cxx_std_20)
    target_include_directories(KaraokeTests PRIVATE src JUCE/modules)
    target_link_libraries(KaraokeTests PRIVATE VocalPrepKaraoke)
    set_target_properties(KaraokeTests PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
