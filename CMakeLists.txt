cmake_minimum_required(VERSION 3.25.0)

project(icebreaker
    VERSION 1.0.0
    DESCRIPTION \"ICE BREAKER (beta) - tempo-synced modulation sequencer VST3 effect\"
    LANGUAGES C CXX
)

set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL \"\" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES ON CACHE BOOL \"\" FORCE)
set(SMTG_ENABLE_VSTGUI_SUPPORT ON CACHE BOOL \"\" FORCE)
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL \"\" FORCE)
set(SMTG_CREATE_MODULE_INFO ON CACHE BOOL \"\" FORCE)
set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL \"\" FORCE)

add_subdirectory(external/vst3sdk)

# ICE BREAKER (modseq) - tempo-synced modulation sequencer effect
add_subdirectory(modseq)
