# SPDX-License-Identifier: Apache-2.0
#
# isoline_option(): option(), recorded by name for the build identity (cmake/IsolineBuildIdentity.cmake).
# Pure: it defines a function and nothing else, so a fixture project can include it alone.

include_guard(GLOBAL)

## @brief Declares the option @p name, as option() does, and records it in the global property
## ISOLINE_OPTION_NAMES, which the build identity reads (cmake/IsolineBuildIdentity.cmake): a parent
## project that sets an option as a normal variable leaves no cache entry to find it by (CMP0077).
function(isoline_option name help default)
    option(${name} "${help}" ${default})
    set_property(GLOBAL APPEND PROPERTY ISOLINE_OPTION_NAMES ${name})
endfunction()
