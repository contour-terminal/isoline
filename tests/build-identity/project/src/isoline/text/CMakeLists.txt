# SPDX-License-Identifier: Apache-2.0

# A consumer of the engine: its files are excused, but not from what the engine includes.
add_library(isoline_text STATIC Text.cpp)
target_link_libraries(isoline_text PUBLIC isoline_core)
