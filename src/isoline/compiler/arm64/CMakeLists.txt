# SPDX-License-Identifier: Apache-2.0

# isoline::compiler::arm64: arm64's register file, its calling conventions and its frame rule. Built on every
# host, as x86-64's backend is: the compiler generates code for every target wherever it runs.
target_sources(isoline_core
    PRIVATE
        Registers.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Registers.hpp)
