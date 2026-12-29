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