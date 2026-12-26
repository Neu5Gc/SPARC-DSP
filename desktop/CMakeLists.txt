cmake_minimum_required(VERSION 3.22)

# Core Audio process taps (system sound capture) need macOS 14.2. Without this the app would
# only start on the macOS version of the build machine. Ignored on other systems.
set(CMAKE_OSX_DEPLOYMENT_TARGET "14.2" CACHE STRING "Oldest macOS version that can run SPARC DSP")

project(SPARCDSP VERSION 0.7.11 LANGUAGES C CXX)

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
        "This source tree does not support ASIO. Set SPARC_ENABLE_ASIO=OFF."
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

if((NOT WIN32 AND NOT APPLE) OR NOT SPARC_PUBLIC_RELEASE)
    message(FATAL_ERROR "This target supports the Windows and macOS public application.")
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

add_subdirectory(src/core)
add_subdirectory(apps/processor/Audio/VirtualAvr)
add_subdirectory(apps/processor)

if(BUILD_TESTING)
    add_executable(desktop_receiver_test tests/ReceiverTest.cpp tests/RenderTest.cpp tests/XtcTest.cpp tests/TrackerInstallTest.cpp)
    target_link_libraries(desktop_receiver_test PRIVATE sparc_virtual_avr sparc_spatial_runtime)
    target_sources(desktop_receiver_test PRIVATE tests/BinauralBrirTest.cpp)
    add_test(NAME desktop_binaural_brir COMMAND desktop_receiver_test --binaural-brir)
    xtc_apply_common_definitions(desktop_receiver_test)
    # The app's tree first: some headers exist in both and differ.
    target_include_directories(desktop_receiver_test PRIVATE src/core ../src/core ../tests)
    target_sources(desktop_receiver_test PRIVATE tests/InputMonitorTest.cpp)
    add_test(NAME desktop_input_monitor COMMAND desktop_receiver_test --input-monitor)
    add_test(NAME desktop_receiver COMMAND desktop_receiver_test)
    add_test(NAME desktop_tracker_install COMMAND desktop_receiver_test --tracker)
    target_sources(desktop_receiver_test PRIVATE tests/NativeMimoTest.cpp)
    add_test(NAME desktop_native_mimo COMMAND desktop_receiver_test --native-mimo)
    set_tests_properties(desktop_native_mimo PROPERTIES TIMEOUT 240)
    add_test(NAME desktop_xtc COMMAND desktop_receiver_test --xtc)

    # Regression tests for the application classes. They link the application's own object files
    # (all but its entry point), so they check what ships and nothing is compiled twice.
    # One suite per file: tests/app/EngineTest.cpp is run as desktop_app_engine.
    file(GLOB sparc_app_test_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/app/*Test.cpp")
    set(sparc_app_objects "$<FILTER:$<TARGET_OBJECTS:SPARCDSP>,INCLUDE,\\.(o|obj)$>")
    add_executable(desktop_app_test tests/app/AppTestMain.cpp ${sparc_app_test_sources}
        "$<FILTER:${sparc_app_objects},EXCLUDE,/Main(\\.cpp)?\\.(o|obj)$>")
    add_dependencies(desktop_app_test SPARCDSP)
    target_compile_definitions(desktop_app_test PRIVATE $<TARGET_PROPERTY:SPARCDSP,COMPILE_DEFINITIONS>)
    target_compile_options(desktop_app_test PRIVATE $<TARGET_PROPERTY:SPARCDSP,COMPILE_OPTIONS>)
    target_include_directories(desktop_app_test PRIVATE tests/app
        $<TARGET_PROPERTY:SPARCDSP,INCLUDE_DIRECTORIES> src/core ../src/core ../tests)
    # LINK_ONLY keeps JUCE's module sources from being added to this target again.
    add_library(sparc_app_test_links INTERFACE)
    foreach(library IN ITEMS xtc_core sparc_spatial_runtime sparc_virtual_avr ${XTC_COMMON_JUCE_LIBS})
        target_link_libraries(sparc_app_test_links INTERFACE "$<LINK_ONLY:${library}>")
    endforeach()
    if(WIN32)
        target_link_libraries(sparc_app_test_links INTERFACE ole32 uuid)
    endif()
    target_link_libraries(desktop_app_test PRIVATE sparc_app_test_links)
    set(sparc_app_test_home "${CMAKE_CURRENT_BINARY_DIR}/app-test-home")
    file(MAKE_DIRECTORY "${sparc_app_test_home}")
    # On macOS the slowest suites are split so that one of them cannot hold up a parallel ctest
    # run. Shards of a suite run at the same time, so each has its own home. CFFIXED_USER_HOME
    # does not move %APPDATA%: on Windows the shards would share one profile, so there every
    # suite stays a single test.
    set(sparc_app_sharded_suites)
    if(APPLE)
        set(sparc_app_sharded_suites roomui xtcpage persistence measureui routingui spatialui spatial)
    endif()
    set(sparc_app_shard_total 4)
    math(EXPR sparc_app_shard_last "${sparc_app_shard_total} - 1")
    foreach(test_source IN LISTS sparc_app_test_sources)
        get_filename_component(suite "${test_source}" NAME_WE)
        string(REGEX REPLACE "Test$" "" suite "${suite}")
        string(TOLOWER "${suite}" suite)
        set(shards none)
        if(suite IN_LIST sparc_app_sharded_suites)
            set(shards RANGE ${sparc_app_shard_last})
        endif()
        foreach(shard ${shards})
            set(test_id ${suite})
            set(shard_arguments)
            if(NOT shard STREQUAL "none")
                set(test_id ${suite}_${shard})
                set(shard_arguments --shard ${shard}/${sparc_app_shard_total})
            endif()
            file(MAKE_DIRECTORY "${sparc_app_test_home}/${test_id}")
            add_test(NAME desktop_app_${test_id} COMMAND desktop_app_test --suite ${suite} ${shard_arguments})
            set_tests_properties(desktop_app_${test_id} PROPERTIES
                WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 600
                ENVIRONMENT "CFFIXED_USER_HOME=${sparc_app_test_home}/${test_id}")
        endforeach()
    endforeach()
    if(APPLE)
        add_executable(desktop_macos_port_test
            tests/MacOsPortTest.cpp
            apps/processor/Audio/Loopback/WasapiLoopbackCapture.cpp
            apps/processor/Audio/Loopback/CoreAudioProcessTap.mm)
        set_source_files_properties(apps/processor/Audio/Loopback/CoreAudioProcessTap.mm
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_include_directories(desktop_macos_port_test PRIVATE apps/processor)
        target_link_libraries(desktop_macos_port_test PRIVATE xtc_core ${XTC_COMMON_JUCE_LIBS})
        xtc_apply_common_definitions(desktop_macos_port_test)
        add_test(NAME desktop_macos_port COMMAND desktop_macos_port_test --bundle-resources "$<TARGET_BUNDLE_CONTENT_DIR:SPARCDSP>/Resources")
        set_tests_properties(desktop_macos_port PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            ENVIRONMENT "CFFIXED_USER_HOME=${sparc_app_test_home}")
        add_custom_target(sparc_public_check DEPENDS SPARCDSP desktop_receiver_test desktop_app_test desktop_macos_port_test)
    else()
        add_custom_target(sparc_public_check DEPENDS SPARCDSP desktop_receiver_test desktop_app_test)
    endif()
endif()
