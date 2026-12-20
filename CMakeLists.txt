cmake_minimum_required(VERSION 3.20)
project(SparcDsp LANGUAGES CXX)

add_library(sparc_dsp STATIC
    src/core/Measurements/ImpulseTailConditioning.cpp
    src/core/Measurements/MicrophoneCorrection.cpp
    src/core/Measurements/RoomCorrectionTargetCurve.cpp
    src/core/Measurements/BrirVoicing.cpp
    src/core/Measurements/BinauralMimoMetrics.cpp
    src/core/Measurements/BinauralLowBandMimo.cpp
    src/core/Measurements/EtcEnvelope.cpp
    src/core/Spatialization/BrirPeakCorrespondence.cpp
    src/core/Listening/Listening.cpp
    src/core/HeadTracking/YawCellSelector.cpp)
target_compile_features(sparc_dsp PUBLIC cxx_std_20)
target_include_directories(sparc_dsp PUBLIC src/core)
add_library(SPARC::dsp ALIAS sparc_dsp)

# A parent project only needs the library. Do not register tests or load fixtures there.
if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    return()
endif()

add_executable(sparc_curve tools/curve/main.cpp)
target_link_libraries(sparc_curve PRIVATE sparc_dsp)

function(check_sample name expected)
    set(path "${CMAKE_CURRENT_SOURCE_DIR}/assets/ResponseDefaults/${name}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(SHA256 "${path}" actual)
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "Unexpected sample contents for ${name}")
    endif()
endfunction()
check_sample(Anechoic/default_anechoic.wav 25f625d1a0843c79ac353328e414a41f8374f6467a4c8867f1ac7c9dbc251659)
check_sample(Bass/default_bass.wav 06bd4c0271a8af479b249ab9600ff56537be981574ef6d71547effb185cbda0e)
check_sample(Bass/iosr_fc_left_untrimmed.wav 7498fe67c4d34f799f1c4404d4169087851ac9b5e640a86289be14dd5113484a)
add_executable(sparc_decay tools/decay/main.cpp)
target_link_libraries(sparc_decay PRIVATE sparc_dsp)

include(CTest)
if(BUILD_TESTING)
    add_executable(object_scene_test tests/object_scene.cpp)
    target_link_libraries(object_scene_test PRIVATE sparc_dsp)
    add_test(NAME object_scene COMMAND object_scene_test)
    add_executable(mat21_input_test tests/mat21.cpp)
    target_link_libraries(mat21_input_test PRIVATE sparc_dsp)
    add_test(NAME mat21_input COMMAND mat21_input_test)
endif()
add_subdirectory(src/core/Listening)
if(BUILD_TESTING)
    add_executable(sweep_test tests/sweep.cpp)
    target_link_libraries(sweep_test PRIVATE sparc_dsp)
    add_test(NAME sweep_alignment COMMAND sweep_test)

    add_test(NAME measured_decay COMMAND sparc_decay WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME csv_contract COMMAND "${CMAKE_COMMAND}"
        "-DCURVE=$<TARGET_FILE:sparc_curve>" "-DDECAY=$<TARGET_FILE:sparc_decay>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_csv.cmake"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_executable(mic_test tests/microphone.cpp)
    target_link_libraries(mic_test PRIVATE sparc_dsp)
    add_test(NAME microphone_correction COMMAND mic_test)

    add_executable(target_curve_test tools/measurement_target_curve_smoke/main.cpp)
    target_link_libraries(target_curve_test PRIVATE sparc_dsp)
    add_test(NAME target_curve COMMAND target_curve_test)
    add_executable(core_test tests/core.cpp)
    target_link_libraries(core_test PRIVATE sparc_dsp)
    add_test(NAME core COMMAND core_test)
    add_executable(binaural_lowband_mimo_test tests/binaural_lowband_mimo_test.cpp)
    target_link_libraries(binaural_lowband_mimo_test PRIVATE sparc_dsp)
    add_test(NAME binaural_lowband_mimo COMMAND binaural_lowband_mimo_test
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_executable(arrival_test tests/arrivals.cpp)
    target_link_libraries(arrival_test PRIVATE sparc_dsp)
    add_test(NAME direct_arrivals COMMAND arrival_test)

    add_test(NAME export_curve COMMAND sparc_curve -1 0)
    set_tests_properties(export_curve PROPERTIES PASS_REGULAR_EXPRESSION "1000,0")
    add_test(NAME invalid_tilt COMMAND sparc_curve -4 0)
    set_tests_properties(invalid_tilt PROPERTIES WILL_FAIL TRUE)
endif()

if(BUILD_TESTING)
    find_package(Python3 3.8 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        set(yaw_player)
        if(TARGET sparc_listen)
            set(yaw_player "$<TARGET_FILE:sparc_listen>")
        endif()
        add_test(NAME measured_yaw_export
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/prepare_yaw.py"
                    ${yaw_player})
    else()
        message(WARNING "Python 3.8+ unavailable. The measured yaw export test will not run.")
    endif()
endif()
