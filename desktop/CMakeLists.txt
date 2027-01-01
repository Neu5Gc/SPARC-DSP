cmake_minimum_required(VERSION 3.22)

project(SPARCDSP VERSION 0.8.0 LANGUAGES C CXX)

set(SPARC_VERSION_SUFFIX "" CACHE STRING "Pre-release suffix appended to the numeric project version")
if (SPARC_VERSION_SUFFIX STREQUAL "")
    set(SPARC_VERSION_STRING "${PROJECT_VERSION}")
else()
    set(SPARC_VERSION_STRING "${PROJECT_VERSION}-${SPARC_VERSION_SUFFIX}")
endif()

# Smoke executables are regular targets so they can also be run directly during
# focused debugging. Register them with CTest as well, keeping their working
# directory at the repository root because several use built-in local fixtures.
include(CTest)

function(xtc_register_smoke_test target_name)
    if (BUILD_TESTING)
        add_test(NAME ${target_name} COMMAND $<TARGET_FILE:${target_name}>)
        set_tests_properties(${target_name} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            # Concurrency regressions must fail instead of holding validation forever.
            TIMEOUT 180
            LABELS "smoke"
        )
    endif()
endfunction()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (MSVC)
    add_compile_options(/utf-8)
endif()

option(SPARC_PUBLIC_RELEASE "Build the public SPARC DSP product surface" ON)
option(SPARC_ENABLE_ASIO "Compile Steinberg ASIO support into SPARC DSP" OFF)
# Kept only for existing release-script safety checks. No private implementation
# is built; a stale ON cache must not silently pass the release guard.
option(XTC_ENABLE_PRIVATE_STATIC "Retired setting; must remain OFF" OFF)
if (XTC_ENABLE_PRIVATE_STATIC)
    message(FATAL_ERROR "Private Static has been removed. Set XTC_ENABLE_PRIVATE_STATIC=OFF.")
endif()
set(SPARC_REQUIRED_JUCE_VERSION "8.0.12")

if (SPARC_PUBLIC_RELEASE AND SPARC_ENABLE_ASIO)
    message(FATAL_ERROR
        "A public release cannot include ASIO support. "
        "Configure a developer build with SPARC_PUBLIC_RELEASE=OFF instead."
    )
endif()

message(STATUS "SPARC DSP version: ${SPARC_VERSION_STRING}")
message(STATUS "SPARC public release: ${SPARC_PUBLIC_RELEASE}")
message(STATUS "ASIO support: ${SPARC_ENABLE_ASIO}")

set(_sparc_default_juce_dir "")
if (DEFINED ENV{JUCE_DIR} AND NOT "$ENV{JUCE_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{JUCE_DIR}" _sparc_default_juce_dir)
elseif (EXISTS "${CMAKE_SOURCE_DIR}/third_party/JUCE/CMakeLists.txt")
    set(_sparc_default_juce_dir "${CMAKE_SOURCE_DIR}/third_party/JUCE")
endif()
set(JUCE_DIR "${_sparc_default_juce_dir}" CACHE PATH "Path to the JUCE root or JUCE CMake package")
unset(_sparc_default_juce_dir)

if (JUCE_DIR AND EXISTS "${JUCE_DIR}/CMakeLists.txt")
    file(STRINGS "${JUCE_DIR}/CMakeLists.txt" _sparc_juce_project_line
        REGEX "^[ \t]*project\\(JUCE[ \t]+VERSION[ \t]+[0-9]+\\.[0-9]+\\.[0-9]+")
    string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" SPARC_JUCE_VERSION "${_sparc_juce_project_line}")
    unset(_sparc_juce_project_line)
    if (NOT SPARC_JUCE_VERSION STREQUAL SPARC_REQUIRED_JUCE_VERSION)
        message(FATAL_ERROR
            "SPARC DSP requires JUCE ${SPARC_REQUIRED_JUCE_VERSION}; "
            "JUCE_DIR provides '${SPARC_JUCE_VERSION}'."
        )
    endif()
    add_subdirectory("${JUCE_DIR}" JUCE)
elseif (JUCE_DIR)
    list(APPEND CMAKE_PREFIX_PATH "${JUCE_DIR}")
    find_package(JUCE ${SPARC_REQUIRED_JUCE_VERSION} EXACT CONFIG REQUIRED)
    set(SPARC_JUCE_VERSION "${JUCE_VERSION}")
else()
    find_package(JUCE ${SPARC_REQUIRED_JUCE_VERSION} EXACT CONFIG QUIET)
    if (NOT JUCE_FOUND)
        message(FATAL_ERROR
            "JUCE ${SPARC_REQUIRED_JUCE_VERSION} was not found. Set the JUCE_DIR "
            "environment variable, pass -DJUCE_DIR=<path>, or vendor JUCE under "
            "third_party/JUCE."
        )
    endif()
    set(SPARC_JUCE_VERSION "${JUCE_VERSION}")
endif()

set(SPARC_JUCE_VERSION "${SPARC_JUCE_VERSION}" CACHE INTERNAL "JUCE version verified for this build" FORCE)
message(STATUS "JUCE version: ${SPARC_JUCE_VERSION}")

if(NOT WIN32 OR NOT SPARC_PUBLIC_RELEASE)
    message(FATAL_ERROR "This target is the Windows public application.")
endif()
set(XTC_COMMON_JUCE_LIBS
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_events
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_cryptography
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

function(xtc_apply_common_definitions target_name)
    target_compile_definitions(${target_name}
        PRIVATE
            JUCE_WEB_BROWSER=0
            JUCE_USE_CURL=0
            JUCE_PLUGINHOST_VST3=1
            JUCE_ASIO=$<IF:$<BOOL:${SPARC_ENABLE_ASIO}>,1,0>
            JUCE_STRICT_REFCOUNTEDPOINTER=1
            SPARC_DSP_VERSION_STRING="${SPARC_VERSION_STRING}"
            SPARC_PUBLIC_RELEASE=$<IF:$<BOOL:${SPARC_PUBLIC_RELEASE}>,1,0>
    )
endfunction()

option(SPARC_GUARD_REVIEW_APP "Isolate the app profile and disable dialogs in unattended review builds" OFF)
if(BUILD_TESTING AND MSVC AND SPARC_GUARD_REVIEW_APP)
    add_compile_definitions(SPARC_GUARD_REVIEW_APP=1)
endif()

add_subdirectory(src/core)
add_subdirectory(src/core/AdaptiveXtc)
add_subdirectory(apps/processor/Audio/VirtualAvr)
add_subdirectory(apps/processor)

if(BUILD_TESTING)
    add_executable(AvrDecoderTest tools/virtual_avr_input_smoke/truehd_main.cpp)
    target_link_libraries(AvrDecoderTest PRIVATE sparc_virtual_avr)
    target_compile_definitions(AvrDecoderTest PRIVATE SPARC_AVR_TEST_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME desktop_avr_decoders COMMAND AvrDecoderTest)
    add_executable(desktop_receiver_test tests/ReceiverTest.cpp tests/RenderTest.cpp tests/XtcTest.cpp tests/TrackerInstallTest.cpp)
    target_link_libraries(desktop_receiver_test PRIVATE sparc_virtual_avr sparc_spatial_runtime)
    target_sources(desktop_receiver_test PRIVATE tests/ListeningRoomProjectionTest.cpp)
    add_test(NAME desktop_listening_room COMMAND desktop_receiver_test --listening-room)
    target_sources(desktop_receiver_test PRIVATE tests/BinauralBrirTest.cpp)
    add_test(NAME desktop_binaural_brir COMMAND desktop_receiver_test --binaural-brir)
    xtc_apply_common_definitions(desktop_receiver_test)
    target_include_directories(desktop_receiver_test PRIVATE ../src/core ../tests)
    target_sources(desktop_receiver_test PRIVATE tests/InputMonitorTest.cpp)
    add_test(NAME desktop_input_monitor COMMAND desktop_receiver_test --input-monitor)
    add_test(NAME desktop_receiver COMMAND desktop_receiver_test)
    add_test(NAME desktop_tracker_install COMMAND desktop_receiver_test --tracker)
    target_sources(desktop_receiver_test PRIVATE tests/NativeMimoTest.cpp)
    add_test(NAME desktop_native_mimo COMMAND desktop_receiver_test --native-mimo)
    set_tests_properties(desktop_native_mimo PROPERTIES TIMEOUT 240)
    target_sources(desktop_receiver_test PRIVATE tests/LoaderBoundaryTest.cpp)
    add_test(NAME desktop_loader_boundaries COMMAND desktop_receiver_test --loader-boundaries)
    set_tests_properties(desktop_loader_boundaries PROPERTIES TIMEOUT 60)
    add_test(NAME desktop_xtc COMMAND desktop_receiver_test --xtc)
    set(rd_tests DspBoundaryTest RobustPoseTrackerTest DualPathUpmixerTest Fine32DynamicRendererTest
                 AnchorXtcRendererTest UnifiedRdPipelineTest
                 NearfieldDistanceProcessorTest BeatBacchXtcRendererTest
                 DynamicVirtualRoomProcessorTest BayesianHrtfSelectorTest
                 AutoRoomCalibratorTest ReverberantXtcRendererTest
                 LowLatencyPartitionedConvolverTest UnifiedNextGenPipelineTest
                 SpeakerProtectionProcessorTest HeadphoneHpTfProcessorTest VocalLockUpmixerTest
                 MasterFlagshipXtcRendererTest BrirQualityVerifierTest FrontalExternalizationProcessorTest
                 BlindBrirQualityVerifierTest SpeakerHeadphoneBridgeTest MultiRateXtcRendererTest
                 AsymmetricRoomXtcRendererTest MultiListener3PersonXtcRendererTest MasterFlagshipV2RendererTest)
    foreach(test IN LISTS rd_tests)
        add_executable(${test} tests/${test}.cpp)
        set_target_properties(${test} PROPERTIES CXX_STANDARD 17)
        target_include_directories(${test} PRIVATE src/core/HeadTracking
            src/core/Spatialization src/core/Xtc/Adaptive)
        target_link_libraries(${test} PRIVATE xtc_core)
        xtc_register_smoke_test(${test})
    endforeach()
    add_executable(PoseSessionTest tests/PoseSessionTest.cpp)
    target_link_libraries(PoseSessionTest PRIVATE sparc_spatial_runtime ole32 uuid)
    xtc_apply_common_definitions(PoseSessionTest)
    add_test(NAME desktop_pose_session_v2 COMMAND PoseSessionTest)
    add_executable(HybridRoomTest tests/HybridRoomTest.cpp)
    target_link_libraries(HybridRoomTest PRIVATE sparc_spatial_runtime ole32 uuid)
    xtc_apply_common_definitions(HybridRoomTest)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME desktop_hybrid_room COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/HybridRoomRegression.py" "$<TARGET_FILE:HybridRoomTest>" "${SPARC_AUDIO_GUARDRAIL}")
    add_executable(MultiHpIemTest tests/MultiHpIemTest.cpp)
    target_link_libraries(MultiHpIemTest PRIVATE sparc_spatial_runtime ole32 uuid)
    xtc_apply_common_definitions(MultiHpIemTest)
    set(SPARC_AUDIO_GUARDRAIL "" CACHE FILEPATH "Optional external audio-guardrail/guardrail.py")
    if(SPARC_AUDIO_GUARDRAIL)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_test(NAME desktop_multi_hp_iem_bridge COMMAND ${CMAKE_COMMAND}
            "-Dtest=$<TARGET_FILE:MultiHpIemTest>" "-Dpython=${Python3_EXECUTABLE}"
            "-Dguard=${SPARC_AUDIO_GUARDRAIL}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/MultiHpGuard.cmake")
    else()
        add_test(NAME desktop_multi_hp_iem_bridge COMMAND MultiHpIemTest)
    endif()
    add_executable(PcmBoundaryTest tests/PcmBoundaryTest.cpp)
    target_compile_features(PcmBoundaryTest PRIVATE cxx_std_20)
    add_test(NAME desktop_pcm_boundaries COMMAND PcmBoundaryTest)
    add_test(NAME desktop_dsp_transitions COMMAND DspBoundaryTest --clean)
    # Fine32 writes its standalone parity fixture relative to the working directory.
    set_tests_properties(Fine32DynamicRendererTest PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(${rd_tests} PROPERTIES RUN_SERIAL TRUE)
    add_executable(desktop_mimo_siso_test tests/MimoSisoTest.cpp
        apps/processor/Audio/Routing/OutputChainProcessor.cpp
        apps/processor/Audio/Routing/OutputMimoRuntime.cpp
        apps/processor/Audio/Routing/RoutingDsp.cpp
        apps/processor/Audio/Routing/TrOutputProcessor.cpp)
    target_link_libraries(desktop_mimo_siso_test PRIVATE sparc_spatial_runtime sparc_virtual_avr ole32 uuid)
    xtc_apply_common_definitions(desktop_mimo_siso_test)
    add_test(NAME desktop_mimo_siso COMMAND desktop_mimo_siso_test)
    add_test(NAME raw_brir_output_eq COMMAND desktop_mimo_siso_test --raw-brir)
    add_test(NAME adaptive_bass_banks COMMAND desktop_mimo_siso_test --adaptive-bass)
    add_test(NAME workbench-route-context-check COMMAND ${CMAKE_COMMAND}
        "-Dapp=$<TARGET_FILE:SPARCDSP>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/WorkbenchRoute.cmake")
    set_tests_properties(workbench-route-context-check PROPERTIES RUN_SERIAL TRUE TIMEOUT 450)
    if(MSVC)
        foreach(test IN ITEMS AvrDecoderTest PoseSessionTest HybridRoomTest MultiHpIemTest PcmBoundaryTest desktop_receiver_test desktop_mimo_siso_test R14BoundedXtcRendererTest ${rd_tests})
            target_sources(${test} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/WindowsTestErrorMode.cpp")
        endforeach()
        if(SPARC_GUARD_REVIEW_APP)
            target_sources(SPARCDSP PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/WindowsTestErrorMode.cpp")
            add_test(NAME project-dirty-review COMMAND ${CMAKE_COMMAND}
                "-Dapp=$<TARGET_FILE:SPARCDSP>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/ProjectDirtyReview.cmake")
            add_test(NAME project-device-startup COMMAND ${CMAKE_COMMAND}
                "-Dapp=$<TARGET_FILE:SPARCDSP>" -DdeviceReview=ON -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/ProjectDirtyReview.cmake")
            set_tests_properties(project-dirty-review project-device-startup PROPERTIES RUN_SERIAL TRUE TIMEOUT 90)
        endif()
    endif()
    add_custom_target(sparc_public_check DEPENDS AvrDecoderTest PcmBoundaryTest SPARCDSP desktop_receiver_test desktop_mimo_siso_test ${rd_tests})
endif()
