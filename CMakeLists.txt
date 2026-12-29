cmake_minimum_required(VERSION 3.22)

project(IAMDeaf VERSION 1.0.0)

add_subdirectory(JUCE)

juce_add_plugin(IAMDeaf
    COMPANY_NAME              "Standardprojekt"
    PLUGIN_MANUFACTURER_CODE  StdP
    PLUGIN_CODE               IAdf
    FORMATS                   VST3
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