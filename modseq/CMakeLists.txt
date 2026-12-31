# ModSeq - tempo-synced modulation sequencer effect (VST3, VSTGUI, VST3 SDK)

add_library(modseq_core STATIC
    source/modseq_core.h
    source/modseq_core.cpp
    source/modseq_engine.h
    source/modseq_engine.cpp
    source/parameters.h
    source/host_state.h
)
target_compile_features(modseq_core PUBLIC cxx_std_17)
target_include_directories(modseq_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/source")

set(modseq_plugin_sources
    source/pluginids.h
    source/processor.h
    source/processor.cpp
    source/controller.h
    source/controller.cpp
    source/editor.h
    source/editor.cpp
    source/entry.cpp
    "${CMAKE_SOURCE_DIR}/external/vst3sdk/public.sdk/source/main/moduleinit.cpp"
)
if(SMTG_WIN)
    list(APPEND modseq_plugin_sources "${CMAKE_SOURCE_DIR}/external/vst3sdk/public.sdk/source/main/dllmain.cpp")
elseif(SMTG_MAC)
    list(APPEND modseq_plugin_sources "${CMAKE_SOURCE_DIR}/external/vst3sdk/public.sdk/source/main/macmain.cpp")
elseif(SMTG_LINUX)
    list(APPEND modseq_plugin_sources "${CMAKE_SOURCE_DIR}/external/vst3sdk/public.sdk/source/main/linuxmain.cpp")
endif()

smtg_add_vst3plugin(modseq PACKAGE_NAME "IceBreaker" SOURCES_LIST ${modseq_plugin_sources})
smtg_target_configure_version_file(modseq)
target_compile_features(modseq PRIVATE cxx_std_17)
target_include_directories(modseq PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/source")
target_link_libraries(modseq PRIVATE modseq_core sdk vstgui_support)

if(SMTG_WIN)
    target_compile_definitions(modseq PRIVATE NOMINMAX _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(modseq PRIVATE shell32)
endif()

# Offline DSP / core verification executable (no VST3 SDK or GUI dependency)
add_executable(modseq_tests tests/modseq_tests.cpp)
target_compile_features(modseq_tests PRIVATE cxx_std_17)
target_link_libraries(modseq_tests PRIVATE modseq_core)
target_include_directories(modseq_tests PRIVATE "${CMAKE_SOURCE_DIR}/external/vst3sdk")
if(SMTG_WIN)
    target_compile_definitions(modseq_tests PRIVATE NOMINMAX _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
endif()


