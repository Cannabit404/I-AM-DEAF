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
        JUCE_VST3_CAN_REPLACE_VST2=0)