# SPDX-License-Identifier: Apache-2.0
#
# Keeps the pinned core-cpp release's archive (cmake/IsolineCoreCppPin.cmake) in a directory:
#
#   cmake -DARCHIVE_DIR=<dir> -P cmake/IsolineCoreCppArchive.cmake
#
# CI runs it before anything is configured, to cache the archive (.github/actions/unicode-data), and
# scripts/system-core-cpp.sh for the core-cpp it installs. An archive already there with the pin's digest is kept.

# A script has no project() above it to say which policies it is written for.
cmake_minimum_required(VERSION 3.25)

if(NOT ARCHIVE_DIR)
    message(FATAL_ERROR "IsolineCoreCppArchive: -DARCHIVE_DIR=<dir> is required")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/IsolineCoreCpp.cmake")
isoline_download_with_retry("${ISOLINE_CORE_CPP_URL}" "${ARCHIVE_DIR}/${ISOLINE_CORE_CPP_ARCHIVE}"
    EXPECTED_HASH "SHA256=${ISOLINE_CORE_CPP_SHA256}" INACTIVITY_TIMEOUT 60 NAME "core-cpp ${ISOLINE_CORE_CPP_VERSION}")
