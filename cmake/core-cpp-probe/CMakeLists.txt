# SPDX-License-Identifier: Apache-2.0
#
# Judges the installed core-cpp, if there is one, for isoline_probe_core_cpp() (cmake/IsolineCoreCpp.cmake). A
# directory of its own, so that the targets the package defines stay in it.

foreach(answer IN ITEMS Version Directory Reason)
    set_property(GLOBAL PROPERTY ISOLINE_CORE_CPP_PROBE_${answer} "")
endforeach()

# A parent that promotes what it finds would promote a package that is then passed over.
set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL OFF)
find_package(core-cpp ${ISOLINE_CORE_CPP_VERSION} CONFIG QUIET)

set(reason "")
set(directory "${core-cpp_DIR}")
if(core-cpp_FOUND)
    set(version "${core-cpp_VERSION}")
    isoline_core_cpp_unsuitable(reason)
else()
    # What it looked at: the first package of a version that does not do, or whose own dependencies are missing.
    set(version "")
    list(LENGTH core-cpp_CONSIDERED_VERSIONS considered)
    if(considered GREATER 0)
        list(GET core-cpp_CONSIDERED_VERSIONS 0 version)
        list(GET core-cpp_CONSIDERED_CONFIGS 0 directory)
        cmake_path(GET directory PARENT_PATH directory)
        string(REGEX MATCH "^[0-9]+[.][0-9]+" series "${ISOLINE_CORE_CPP_VERSION}")
        if(core-cpp_NOT_FOUND_MESSAGE)
            set(reason "${core-cpp_NOT_FOUND_MESSAGE}")
        elseif(version MATCHES "[(]")
            set(reason "it is built for another architecture")
        else()
            set(reason "needs ${ISOLINE_CORE_CPP_VERSION} or a newer ${series}")
        endif()
    endif()
endif()

set_property(GLOBAL PROPERTY ISOLINE_CORE_CPP_PROBE_Version "${version}")
set_property(GLOBAL PROPERTY ISOLINE_CORE_CPP_PROBE_Directory "${directory}")
set_property(GLOBAL PROPERTY ISOLINE_CORE_CPP_PROBE_Reason "${reason}")
