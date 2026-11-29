# SPDX-License-Identifier: Apache-2.0
#
# What an item of a target's link libraries names, read as text: shared by the contracts' configure scan
# (cmake/IsolineLanguageFeatures.cmake) and the build identity's walk (cmake/IsolineBuildIdentity.cmake).
# Pure: it defines a function and nothing else, so a fixture project can include it alone.

include_guard(GLOBAL)

## @brief Appends to @p outVar the targets @p item names: an item of LINK_LIBRARIES,
## INTERFACE_LINK_LIBRARIES or INTERFACE_LINK_LIBRARIES_DIRECT. Its generator expressions, nested to any
## depth, are read as text, conservatively: every word of it that names a target counts, under any
## condition. Aliases resolve to the target they alias.
function(_isoline_linked_targets item outVar)
    set(targets "${${outVar}}")
    # Every `$<NAME:`, every other `$<`, `>` and `,` separates words; a `:` that ends a condition
    # (`$<$<CONFIG:Debug>:name>`) is left at the front of the next one, and `::` inside a name is kept.
    string(REGEX REPLACE "\\$<[A-Za-z_]+:" ";" names "${item}")
    string(REPLACE "$<" ";" names "${names}")
    string(REGEX REPLACE "[>,]" ";" names "${names}")
    foreach(name IN LISTS names)
        string(REGEX REPLACE "^:" "" name "${name}")
        if(name STREQUAL "" OR NOT TARGET "${name}")
            continue()
        endif()
        get_target_property(aliased "${name}" ALIASED_TARGET)
        if(aliased)
            set(name "${aliased}")
        endif()
        if(NOT name IN_LIST targets)
            list(APPEND targets "${name}")
        endif()
    endforeach()
    set(${outVar} "${targets}" PARENT_SCOPE)
endfunction()
