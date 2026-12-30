cmake_minimum_required(VERSION 3.22)

# The version is written into the plug-in binary (VST3 class info and the
# Windows version resource); keep it in step with installer/InnoSetup.iss.
project(IAMDeaf VERSION 2.13.0)

# Link the MSVC runtime statically, so the plug-in loads on machines without
# the Visual C++ redistributable. This initialises MSVC_RUNTIME_LIBRARY on
# every target created below and is ignored by non-MSVC compilers. A value
# passed with -DCMAKE_MSVC_RUNTIME_LIBRARY=... on the command line is kept.
if(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/JUCE/CMakeLists.txt")
    message(FATAL_ERROR
        "JUCE was not found in ${CMAKE_CURRENT_SOURCE_DIR}/JUCE.\n"
        "JUCE is not vendored; clone version 9.0.7 into the repository root:\n"
        "  git clone --branch 9.0.7 --depth 1 https://github.com/juce-framework/JUCE.git JUCE")
endif()

add_subdirectory(JUCE)

juce_add_plugin(IAMDeaf
    COMPANY_NAME              "Cannabit"
    PLUGIN_MANUFACTURER_CODE  StdP
    PLUGIN_CODE               IAdf
    FORMATS                   VST3
    VST3_CATEGORIES           Fx Dynamics
    PRODUCT_NAME              "I Am Deaf")

target_sources(IAMDeaf
    PRIVATE
        Source/PluginProcessor.cpp
        Source/PluginEditor.cpp)

target_compile_features(IAMDeaf PRIVATE cxx_std_17)

target_compile_definitions(IAMDeaf
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

# juce_audio_utils pulls in the audio processors, GUI, graphics, core and
# events modules automatically (inter-module dependencies are resolved by JUCE).
target_link_libraries(IAMDeaf
    PRIVATE
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

# ---------------------------------------------------------------------------
# Headless test host: loads the built VST3 binary, feeds it test audio and
# measures the ducking behaviour. Not part of the plugin deliverables.
# ---------------------------------------------------------------------------
juce_add_console_app(TestHost
    PRODUCT_NAME "I Am Deaf Test Host")

target_sources(TestHost
    PRIVATE
        TestHost/Main.cpp)

target_compile_features(TestHost PRIVATE cxx_std_17)

# The VST3 host support in juce_audio_processors_headless is compiled as part
# of this target, so the define has to be set here (see DemoRunner example).
target_compile_definitions(TestHost
    PRIVATE
        JUCE_PLUGINHOST_VST3=1)

target_link_libraries(TestHost
    PRIVATE
        juce::juce_audio_processors_headless
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

# The host loads the plug-in binary at run time, so building TestHost has to
# (re)build the VST3 first; otherwise the checks can run against a stale bundle.
add_dependencies(TestHost IAMDeaf_VST3)

# `ctest` runs the host against the bundle of the configuration under test.
enable_testing()

add_test(NAME TestHost
    COMMAND TestHost "$<GENEX_EVAL:$<TARGET_PROPERTY:IAMDeaf_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>")
