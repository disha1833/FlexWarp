cmake_minimum_required(VERSION 3.22)

project(FlexWarp VERSION 1.0.2 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Keep Signalsmith Stretch and FFT fast even in RelWithDebInfo/Debug
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# JUCE 8
set(JUCE_ENABLE_MODULE_SOURCE_GROUPS ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/JUCE)

# Core DSP library (compiled with high optimization, also linked by unit tests)
add_library(FlexWarpDSP STATIC
    Source/dsp/WarpTypes.h
    Source/dsp/TransientDetector.h
    Source/dsp/TransientDetector.cpp
    Source/dsp/AsymmetricWarpEngine.h
    Source/dsp/AsymmetricWarpEngine.cpp
    Source/dsp/MetronomeClick.h
)

set_target_properties(FlexWarpDSP PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(FlexWarpDSP PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/signalsmith-stretch
)

target_link_libraries(FlexWarpDSP PUBLIC
    juce::juce_audio_basics
    juce::juce_dsp
    juce::juce_core
)

target_compile_definitions(FlexWarpDSP PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    NOMINMAX
)

if (MSVC)
    target_compile_options(FlexWarpDSP PRIVATE /O2 /utf-8)
else()
    target_compile_options(FlexWarpDSP PRIVATE -O3)
endif()

# Main VST3 + Standalone Plugin Target
juce_add_plugin(FlexWarp
    COMPANY_NAME "FlexWarp Audio"
    BUNDLE_ID "com.flexwarpaudio.FlexWarp"
    PLUGIN_MANUFACTURER_CODE FlxW
    PLUGIN_CODE FxWp
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD FALSE
    PLUGIN_NAME "FlexWarp"
    PRODUCT_NAME "FlexWarp"
    FORMATS VST3 Standalone
    VST3_CATEGORIES Fx Tools
)

target_sources(FlexWarp PRIVATE
    Source/PluginProcessor.h
    Source/PluginProcessor.cpp
    Source/PluginEditor.h
    Source/PluginEditor.cpp
    Source/platform/EdisonDropSupport.h
    Source/platform/EdisonDropSupport.cpp
    Source/ui/FlexLookAndFeel.h
    Source/ui/WaveformTimeline.h
    Source/ui/WaveformTimeline.cpp
)

if (MSVC)
    target_compile_options(FlexWarp PRIVATE /utf-8)
endif()

target_include_directories(FlexWarp PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/signalsmith-stretch
)

target_compile_definitions(FlexWarp PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_MODAL_LOOPS_PERMITTED=1
)

target_link_libraries(FlexWarp PRIVATE
    FlexWarpDSP
    juce::juce_audio_utils
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_gui_extra
    juce::juce_gui_basics
    juce::juce_graphics
    juce::juce_events
    juce::juce_data_structures
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags
)

# Standalone DSP verification test binary
enable_testing()
add_executable(FlexWarpTests
    Tests/DspTests.cpp
)

target_link_libraries(FlexWarpTests PRIVATE
    FlexWarpDSP
    juce::juce_audio_formats
)

add_test(NAME FlexWarpDspSuite COMMAND FlexWarpTests)
