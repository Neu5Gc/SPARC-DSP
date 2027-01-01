add_library(sparc_virtual_avr STATIC AvrDecode.cpp ObjectDecoder.cpp BedDecoder.cpp AvrBootstrap.cpp VirtualAvrInput.cpp OutputSafety.cpp WindowsInputFormat.cpp)
target_compile_features(sparc_virtual_avr PUBLIC cxx_std_20)
target_include_directories(sparc_virtual_avr PUBLIC ".." PRIVATE "../../../../../src/core")
if(WIN32)
  target_link_libraries(sparc_virtual_avr PUBLIC ole32 cfgmgr32 advapi32 windowsapp)
endif()

# Windows MSVC static libraries. Cargo builds offline from the pinned inputs.
if(NOT MSVC)
    message(FATAL_ERROR "Virtual AVR requires the Windows MSVC Rust target")
endif()
get_filename_component(avr_third_party "${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party" ABSOLUTE)
find_program(SPARC_CARGO cargo HINTS "$ENV{CARGO_HOME}/bin" REQUIRED)
# Keep host paths out of Rust panic locations, including in dependencies.
# Unit-separator encoding preserves spaces in build and registry paths.
get_filename_component(avr_desktop "${avr_third_party}/.." ABSOLUTE)
file(TO_NATIVE_PATH "${avr_desktop}" avr_source_native)
if(DEFINED ENV{CARGO_HOME})
  get_filename_component(avr_registry "$ENV{CARGO_HOME}" ABSOLUTE)
else()
  set(avr_registry "$ENV{USERPROFILE}/.cargo")
endif()
file(TO_NATIVE_PATH "${avr_registry}" avr_registry_native)
string(ASCII 31 avr_sep)
set(avr_flags "--remap-path-prefix=${avr_source_native}=desktop${avr_sep}--remap-path-prefix=${avr_registry_native}=cargo")
if(NOT "$ENV{CARGO_ENCODED_RUSTFLAGS}" STREQUAL "")
  string(PREPEND avr_flags "$ENV{CARGO_ENCODED_RUSTFLAGS}${avr_sep}")
elseif(NOT "$ENV{RUSTFLAGS}" STREQUAL "")
  string(REGEX REPLACE "[ ]+" "${avr_sep}" avr_user_flags "$ENV{RUSTFLAGS}")
  string(PREPEND avr_flags "${avr_user_flags}${avr_sep}")
endif()
set(avr_cargo "${CMAKE_COMMAND}" -E env "CARGO_ENCODED_RUSTFLAGS=${avr_flags}" "${SPARC_CARGO}")
file(GLOB_RECURSE SPARC_JOC_INPUTS CONFIGURE_DEPENDS "JocDecoder/src/*.rs" "${avr_third_party}/openjoc/crates/*/src/*.rs" "${avr_third_party}/openjoc/crates/*/Cargo.toml")
set(JOC_LIB "${CMAKE_CURRENT_BINARY_DIR}/cargo/release/sparc_joc.lib")
add_custom_command(OUTPUT "${JOC_LIB}"
   COMMAND ${avr_cargo} build -j 1 --release --lib --locked --offline --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/JocDecoder/Cargo.toml" --target-dir "${CMAKE_CURRENT_BINARY_DIR}/cargo"
 DEPENDS ${SPARC_JOC_INPUTS} "JocDecoder/Cargo.toml" "JocDecoder/Cargo.lock" "${avr_third_party}/openjoc/Cargo.toml"
 VERBATIM)
add_custom_target(sparc_joc_build DEPENDS "${JOC_LIB}")
add_library(sparc_joc STATIC IMPORTED GLOBAL)
set_target_properties(sparc_joc PROPERTIES IMPORTED_LOCATION "${JOC_LIB}")
add_dependencies(sparc_joc sparc_joc_build)
target_link_libraries(sparc_virtual_avr PUBLIC sparc_joc ws2_32 userenv bcrypt ntdll)

file(GLOB_RECURSE SPARC_TRUEHD_INPUTS CONFIGURE_DEPENDS
  "TrueHdDecoder/src/*.rs" "${avr_third_party}/truehd/src/*.rs"
  "${avr_third_party}/truehd/vendor/*")
set(TRUEHD_CONFIG "${CMAKE_CURRENT_BINARY_DIR}/truehd-vendor.toml")
file(WRITE "${TRUEHD_CONFIG}" "[source.crates-io]\nreplace-with = 'sparc-truehd-vendor'\n[source.sparc-truehd-vendor]\ndirectory = '${avr_third_party}/truehd/vendor'\n")
set(TRUEHD_LIB "${CMAKE_CURRENT_BINARY_DIR}/truehd-cargo/release/sparc_truehd.lib")
add_custom_command(OUTPUT "${TRUEHD_LIB}"
    COMMAND ${avr_cargo} --config "${TRUEHD_CONFIG}" build -j 1 --release --lib --locked --offline
    --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/TrueHdDecoder/Cargo.toml" --target-dir "${CMAKE_CURRENT_BINARY_DIR}/truehd-cargo"
  DEPENDS ${SPARC_TRUEHD_INPUTS} "TrueHdDecoder/Cargo.toml" "TrueHdDecoder/Cargo.lock" "${avr_third_party}/truehd/Cargo.toml"
  VERBATIM)
add_custom_target(sparc_truehd_build DEPENDS "${TRUEHD_LIB}")
add_library(sparc_truehd STATIC IMPORTED GLOBAL)
set_target_properties(sparc_truehd PROPERTIES IMPORTED_LOCATION "${TRUEHD_LIB}")
add_dependencies(sparc_truehd sparc_truehd_build)
target_sources(sparc_virtual_avr PRIVATE MatBursts.cpp TrueHdDecoder.cpp TrueHdScene.cpp)
target_link_libraries(sparc_virtual_avr PUBLIC sparc_truehd)
