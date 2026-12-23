# SPDX-License-Identifier: Apache-2.0

# isoline::debug: guest debugging, part of isoline_core.
target_sources(isoline_core
    PRIVATE
        BreakpointTable.cpp
        CodeMap.cpp
        Debugger.cpp
        PausedGuest.cpp
        Stepper.cpp
        # Not installed and not exported: what the debugger alone uses.
        detail/BreakpointTable.hpp
        detail/Stepper.hpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/include"
        FILES
            CodeLocation.hpp
            CodeMap.hpp
            Debugger.hpp
            PausedGuest.hpp)
