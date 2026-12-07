# SPDX-License-Identifier: Apache-2.0

# An object library the engine compiles in through $<TARGET_OBJECTS:…>, linking nothing, as the MASM shared
# copy kernel is: the engine is built from its files, so they are hashed.
add_library(isoline_kernel OBJECT Kernel.cpp)
