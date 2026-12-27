# Configure with -DCMAKE_PROJECT_SPARCDSP_INCLUDE=<absolute path to this file>.
function(add_audio_fix_regression)
    add_executable(audio_fix_regression
        tests/AudioFixRegression.cpp
        apps/measurement/Audio/MeasurementAudioEngine.cpp
        apps/processor/Audio/Loopback/WasapiLoopbackCapture.cpp
        apps/processor/Audio/Routing/OutputChainProcessor.cpp
        apps/processor/Audio/Routing/OutputMimoRuntime.cpp
        apps/processor/Audio/Routing/RoutingDsp.cpp
        apps/processor/Audio/Routing/TrOutputProcessor.cpp)
    target_link_libraries(audio_fix_regression PRIVATE sparc_spatial_runtime sparc_virtual_avr ole32 uuid)
    xtc_apply_common_definitions(audio_fix_regression)
    add_test(NAME desktop_audio_fix COMMAND audio_fix_regression)
endfunction()
cmake_language(DEFER CALL add_audio_fix_regression)
