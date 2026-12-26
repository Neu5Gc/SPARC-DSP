# From an x64 MSVC developer prompt: cmake -P tests/AnchorXtcRendererTest.cmake
cmake_minimum_required(VERSION 3.20)
set(core "${CMAKE_CURRENT_LIST_DIR}/../src/core/Xtc/Adaptive")
string(RANDOM LENGTH 16 nonce)
set(tmp "$ENV{TEMP}/AnchorXtc-${nonce}")
file(MAKE_DIRECTORY "${tmp}")
foreach(runtime IN ITEMS MD MDd)
    # The debug CRT provides the heap hook missing from the Release CRT.
    execute_process(COMMAND cl /nologo /std:c++17 /EHsc /O2 /arch:AVX2 /W4 /DNDEBUG
        /${runtime} "/I${core}" "${core}/AnchorXtcRenderer.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/AnchorXtcRendererTest.cpp" /Fe:AnchorTest.exe
        WORKING_DIRECTORY "${tmp}" RESULT_VARIABLE rc)
    if(rc EQUAL 0 AND runtime STREQUAL "MD")
        execute_process(COMMAND dumpbin /symbols AnchorXtcRenderer.obj
            WORKING_DIRECTORY "${tmp}" RESULT_VARIABLE rc OUTPUT_VARIABLE symbols)
        if(symbols MATCHES "UNDEF[^\n]*(malloc|calloc|realloc|aligned_alloc|HeapAlloc|VirtualAlloc|[?][?]2@|[?][?]_U@)")
            message(WARNING "Allocator reference in Release renderer")
            set(rc 1)
        endif()
    endif()
    if(rc EQUAL 0)
        execute_process(COMMAND "${tmp}/AnchorTest.exe" WORKING_DIRECTORY "${tmp}" RESULT_VARIABLE rc)
    endif()
    if(NOT rc EQUAL 0)
        set(failed "${runtime}")
        break()
    endif()
endforeach()
file(REMOVE_RECURSE "${tmp}")
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "Anchor renderer check failed (${failed}, ${rc})")
endif()
