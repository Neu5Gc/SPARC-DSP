# Run from an x64 MSVC developer prompt:
# cmake -P tests/RobustPoseTrackerTest.cmake
cmake_minimum_required(VERSION 3.20)
find_program(compiler cl REQUIRED)
set(core "${CMAKE_CURRENT_LIST_DIR}/../src/core/HeadTracking")
string(RANDOM LENGTH 12 suffix)
set(work "$ENV{TEMP}/RobustPoseTracker-${suffix}")
file(MAKE_DIRECTORY "${work}")
foreach(runtime MT MTd)
    execute_process(
        COMMAND "${compiler}" /nologo /std:c++17 /EHsc /utf-8 /W4 /O2 /${runtime}
                /DNDEBUG /D_ITERATOR_DEBUG_LEVEL=0 "/I${core}"
                "${CMAKE_CURRENT_LIST_DIR}/RobustPoseTrackerTest.cpp"
                "${core}/RobustPoseTracker.cpp" /Fe:RobustPoseTrackerTest.exe
        WORKING_DIRECTORY "${work}" RESULT_VARIABLE result)
    if(result STREQUAL "0")
        execute_process(COMMAND "${work}/RobustPoseTrackerTest.exe"
                        WORKING_DIRECTORY "${work}" RESULT_VARIABLE result TIMEOUT 60)
    endif()
    if(NOT result STREQUAL "0")
        break()
    endif()
endforeach()
file(REMOVE_RECURSE "${work}")
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "RobustPoseTracker /${runtime} failed (${result})")
endif()
