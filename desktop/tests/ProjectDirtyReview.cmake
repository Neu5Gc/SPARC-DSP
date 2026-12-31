# Keep the guarded TestProfile short enough for nested archive staging on Windows.
string(RANDOM LENGTH 8 nonce)
set(dir "${CMAKE_CURRENT_BINARY_DIR}/d-${nonce}")
file(MAKE_DIRECTORY "${dir}")
file(COPY_FILE "${app}" "${dir}/review.exe")
file(SHA256 "${app}" original)
file(SHA256 "${dir}/review.exe" copy)
if(NOT original STREQUAL copy)
    message(FATAL_ERROR "Guarded review copy differs from app")
endif()
execute_process(COMMAND "${dir}/review.exe" --ux-lab-review
    "${dir}/TestProfile/Review/Screens/Desktop/processor/dirty" --project-dirty-review
    RESULT_VARIABLE result OUTPUT_VARIABLE log TIMEOUT 80 ENCODING UTF-8)
message("${log}")
file(REMOVE_RECURSE "${dir}")
if(NOT result STREQUAL "0" OR NOT log MATCHES "PASS unapplied editor")
    message(FATAL_ERROR "Project dirty review failed (${result})")
endif()
