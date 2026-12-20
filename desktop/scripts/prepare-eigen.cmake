# SPDX-License-Identifier: AGPL-3.0-only
# Explicit developer setup. Configure/build never downloads dependencies.
cmake_minimum_required(VERSION 3.22)
set(version 3.4.0)
set(folder "eigen-${version}")
get_filename_component(base "${CMAKE_CURRENT_LIST_DIR}/../build/_deps" ABSOLUTE)
if(EXISTS "${base}/${folder}/Eigen/Core")
    message(STATUS "Using ${base}/${folder}")
    return()
endif()
if(EXISTS "${base}/${folder}")
    message(FATAL_ERROR "Incomplete ${folder}. Check the existing directory before retrying.")
endif()
file(MAKE_DIRECTORY "${base}")
file(LOCK "${base}/eigen.lock" TIMEOUT 30)
set(archive "${base}/${folder}.tar.gz")
file(DOWNLOAD "https://gitlab.com/libeigen/eigen/-/archive/${version}/${folder}.tar.gz"
    "${archive}" TLS_VERIFY ON TIMEOUT 120
    EXPECTED_HASH SHA256=8586084f71f9bde545ee7fa6d00288b264a2b7ac3607b974e54d13e7162c1c72)
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${base}"
    PATTERNS "${folder}/Eigen/*" "${folder}/COPYING*")
if(NOT EXISTS "${base}/${folder}/Eigen/Core")
    message(FATAL_ERROR "Eigen headers were not extracted.")
endif()
file(REMOVE "${archive}")
