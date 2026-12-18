# Run with cmake -DPROGRAM=... -P src/core/Listening/package.cmake
cmake_minimum_required(VERSION 3.20)
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
get_filename_component(bin "${PROGRAM}" ABSOLUTE)
if(NOT EXISTS "${bin}" OR NOT bin MATCHES "/sparc_compare[.]exe$")
    message(FATAL_ERROR "Pass the Release path to sparc_compare.exe")
endif()
get_filename_component(dir "${bin}" DIRECTORY)
set(zip "SPARC-DSP-Compare-Windows-x64.zip")
configure_file("${CMAKE_CURRENT_LIST_DIR}/START.ko.txt" "${dir}/START.ko.txt" COPYONLY)
foreach(file IN ITEMS LICENSE NOTICE)
    configure_file("${root}/${file}" "${dir}/${file}" COPYONLY)
endforeach()
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${zip}" --format=zip
    sparc_compare.exe START.ko.txt LICENSE NOTICE
    WORKING_DIRECTORY "${dir}" COMMAND_ERROR_IS_FATAL ANY)
file(SHA256 "${dir}/${zip}" digest)
message(STATUS "${dir}/${zip}  SHA256 ${digest}")
