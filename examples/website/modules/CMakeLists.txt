# SPDX-License-Identifier: Apache-2.0
#
# A target of Isoline's own build that imports module isoline (docs/modules.md, "Using the module"): the lines a
# reader writes, and the run that holds the program to main.expected.txt. Built where the module is
# (ISOLINE_MODULES, examples/website/CMakeLists.txt).

# --8<-- [start:target]
add_executable(app main.cpp)
target_link_libraries(app PRIVATE isoline::core_module)
set_target_properties(app PROPERTIES CXX_SCAN_FOR_MODULES ON)
# --8<-- [end:target]
isoline_add_doc_example(NAME website-modules TARGET app SOURCES main.cpp EXPECTED main.expected.txt LABELS modules)
