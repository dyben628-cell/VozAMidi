cmake_minimum_required(VERSION 3.22)
project(VozAMidi VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
include(FetchContent)
FetchContent_Declare(JUCE
  GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
  GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(VozAMidi
  PRODUCT_NAME "Voz a MIDI"
  COMPANY_NAME "Joseph Tineo"
  PLUGIN_MANUFACTURER_CODE Mies
  PLUGIN_CODE Vzmd
  FORMATS VST3 Standalone
  NEEDS_MIDI_OUTPUT TRUE
  MICROPHONE_PERMISSION_ENABLED TRUE)

juce_add_binary_data(Recursos SOURCES interfaz.png)
target_sources(VozAMidi PRIVATE Plugin.cpp)
target_compile_definitions(VozAMidi PUBLIC
  JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_USE_MP3AUDIOFORMAT=1)
target_link_libraries(VozAMidi
  PRIVATE Recursos juce::juce_audio_utils
  PUBLIC juce::juce_recommended_config_flags)
