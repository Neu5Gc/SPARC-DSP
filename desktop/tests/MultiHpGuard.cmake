# In the integration checkout also protect the agreed single-model baseline.
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../.git")
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --verify --quiet "3989a75^{commit}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}" RESULT_VARIABLE present OUTPUT_QUIET)
    if(present STREQUAL "0")
        execute_process(COMMAND "${GIT_EXECUTABLE}" diff --exit-code 3989a75 --
            ../src/core/Spatialization/SpatialPostEq.cpp
            WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}" RESULT_VARIABLE changed)
        if(NOT changed STREQUAL "0")
            message(FATAL_ERROR "Single-model SpatialPostEq.cpp differs from the RC baseline")
        endif()
    endif()
endif()

# Keep generated fixtures out of the source tree and unrelated test runs.
string(RANDOM LENGTH 12 suffix)
set(dir "${CMAKE_CURRENT_BINARY_DIR}/iem-${suffix}")
file(MAKE_DIRECTORY "${dir}")
execute_process(COMMAND "${test}" --render WORKING_DIRECTORY "${dir}" RESULT_VARIABLE result)
if(result STREQUAL "0")
    execute_process(COMMAND "${python}" -B "${guard}" --profile general --block 128
        --candidate iem.wav --reference iem-ref.wav --rt-log iem.csv --json check.json --no-html
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE result)
endif()
if(result STREQUAL "0")
    file(READ "${dir}/check.json" report)
    string(JSON status GET "${report}" status)
endif()
file(REMOVE_RECURSE "${dir}")
if(NOT result STREQUAL "0" OR NOT status STREQUAL "PASS")
    message(FATAL_ERROR "IEM bridge regression or audio guard failed (${result} ${status})")
endif()
