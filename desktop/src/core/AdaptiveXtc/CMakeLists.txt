target_sources(xtc_core PRIVATE
    R14BoundedXtcRenderer.cpp R14BoundedXtcRenderer.h
    BeatBacchXtcRenderer.cpp BeatBacchXtcRenderer.h
    ReverberantXtcRenderer.cpp ReverberantXtcRenderer.h)
if(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    set_property(SOURCE R14BoundedXtcRenderer.cpp TARGET_DIRECTORY xtc_core
        APPEND PROPERTY COMPILE_OPTIONS /arch:AVX2)
endif()

if(BUILD_TESTING)
    add_executable(R14BoundedXtcRendererTest
        "${CMAKE_SOURCE_DIR}/tests/R14BoundedXtcRendererTest.cpp")
    set_target_properties(R14BoundedXtcRendererTest PROPERTIES CXX_STANDARD 17)
    target_link_libraries(R14BoundedXtcRendererTest PRIVATE xtc_core)
    # Optional local parity run. Public builds need no research files.
    if(R14_REFERENCE_DIR)
        target_include_directories(R14BoundedXtcRendererTest PRIVATE "${R14_REFERENCE_DIR}")
        target_compile_definitions(R14BoundedXtcRendererTest PRIVATE
            R14_REFERENCE_BANK="${R14_REFERENCE_DIR}/pp6.f32")
        if(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
            target_compile_options(R14BoundedXtcRendererTest PRIVATE /arch:AVX2)
        endif()
    endif()
    xtc_register_smoke_test(R14BoundedXtcRendererTest)
    set_tests_properties(R14BoundedXtcRendererTest PROPERTIES RUN_SERIAL TRUE)
    # The desktop project defines its aggregate check after this subdirectory.
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL
        add_dependencies sparc_public_check R14BoundedXtcRendererTest)
endif()
