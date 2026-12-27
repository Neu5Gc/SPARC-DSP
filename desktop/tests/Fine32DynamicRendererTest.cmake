# x64 Native Tools prompt, on an AVX2/FMA/F16C machine:
# cmake -P tests/Fine32DynamicRendererTest.cmake
cmake_minimum_required(VERSION 3.20)
find_program(compiler cl REQUIRED)
set(core "${CMAKE_CURRENT_LIST_DIR}/../src/core/Spatialization")
string(RANDOM LENGTH 16 suffix)
set(work "$ENV{TEMP}/Fine32-${suffix}")
file(MAKE_DIRECTORY "${work}")
set(failed "")
foreach(runtime MT MTd)
    foreach(mode scalar avx2)
        set(flags "")
        if(mode STREQUAL avx2)
            set(flags /arch:AVX2)
        endif()
        message(STATUS "${runtime} ${mode}")
        execute_process(COMMAND "${compiler}" /nologo /std:c++17 /EHsc /O2 /fp:precise /W4
            /DNDEBUG /D_ITERATOR_DEBUG_LEVEL=0 /D_CRT_SECURE_NO_WARNINGS /${runtime} ${flags}
            "/I${core}" "${core}/Fine32DynamicRenderer.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/Fine32DynamicRendererTest.cpp" /Fe:Fine32.exe
            WORKING_DIRECTORY "${work}" RESULT_VARIABLE rc)
        if(rc STREQUAL "0")
            execute_process(COMMAND "${work}/Fine32.exe" WORKING_DIRECTORY "${work}"
                            RESULT_VARIABLE rc TIMEOUT 120)
        endif()
        if(NOT rc STREQUAL "0")
            string(APPEND failed " ${runtime}/${mode}(${rc})")
        endif()
    endforeach()
endforeach()
file(REMOVE_RECURSE "${work}")
if(failed)
    message(FATAL_ERROR "Fine32 failed${failed}")
endif()
