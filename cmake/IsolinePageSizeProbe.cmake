# SPDX-License-Identifier: Apache-2.0
#
# isoline_page_size_probe_sources(): which file implements HostPageSizeProbe for a build
# (src/isoline/execution/PageSizeProbe.hpp), by the compiler's target operating system (Linux, FreeBSD, Apple,
# Windows, or Unknown), as src/isoline/CMakeLists.txt reads it from the predefined macros.
#
# One row of ISOLINE_PAGE_SIZE_PROBE_ROWS per kind of build,
#     operating system|source
# where `*` matches any, the source is relative to src/isoline/execution, and the first matching row wins. A
# new operating system is a row.

set(ISOLINE_PAGE_SIZE_PROBE_ROWS
    "Windows|HostPageSizeProbeWindows.cpp"
    "*|HostPageSizeProbePosix.cpp")

# Sets @p outputVariable to the source of the first row matching @p operatingSystem, and
# @p alternativesVariable to every other row's.
function(isoline_page_size_probe_sources operatingSystem outputVariable alternativesVariable)
    set(selected "")
    set(alternatives "")
    foreach(row IN LISTS ISOLINE_PAGE_SIZE_PROBE_ROWS)
        string(REPLACE "|" ";" columns "${row}")
        list(GET columns 0 rowOperatingSystem)
        list(GET columns 1 rowSource)
        if(NOT selected AND (rowOperatingSystem STREQUAL "*" OR rowOperatingSystem STREQUAL operatingSystem))
            set(selected "${rowSource}")
        else()
            list(APPEND alternatives "${rowSource}")
        endif()
    endforeach()
    list(REMOVE_ITEM alternatives "${selected}")
    set(${outputVariable} "${selected}" PARENT_SCOPE)
    set(${alternativesVariable} "${alternatives}" PARENT_SCOPE)
endfunction()
