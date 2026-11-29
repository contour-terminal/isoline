# SPDX-License-Identifier: Apache-2.0

# Links the engine and is linked by it: a member of its closure, whose private header must be listed.
add_library(isoline_cycle STATIC Cycle.cpp)
target_link_libraries(isoline_cycle PRIVATE isoline_core)
