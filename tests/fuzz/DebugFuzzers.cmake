# SPDX-License-Identifier: Apache-2.0

# The debug information's fuzz targets: the DWARF reader, the source view on top of it, the JSON reader and the
# formatter rules. What each does with one input is DebugFuzzTargets.hpp, a library the four executables share, rows of
# targets.txt; reading everything there is comes from the libraries' own tests.
add_library(isoline_debug_fuzz STATIC
            DebugFuzzTargets.cpp
            "${PROJECT_SOURCE_DIR}/src/isoline/dwarf/testing/ReadEverything.cpp"
            "${PROJECT_SOURCE_DIR}/src/isoline/symbols/testing/ReadEverything.cpp")
target_include_directories(isoline_debug_fuzz PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_debug_fuzz PUBLIC isoline::symbols isoline::json PRIVATE core::platform)
# The debug guests, whose code the inputs choose.
target_compile_definitions(isoline_debug_fuzz PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
isoline_apply_target_policy(isoline_debug_fuzz TEST)
