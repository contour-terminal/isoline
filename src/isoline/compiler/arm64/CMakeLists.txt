# SPDX-License-Identifier: Apache-2.0

# isoline::compiler::arm64: arm64's register file, its calling conventions and its frame rule, its
# immediates (the logical-immediate and vector modified immediate tables, constant synthesis, fmov's and
# add/sub's immediates), its table-driven encoder, its instruction expansions and its branch layout, its
# selection table and its float, conversion and division sequences, its frame, poll and call lowerings, its
# trampoline and entry adapters, and Arm64Target. Built on every host, as x86-64's backend is: the compiler generates code for every target
# wherever it runs.
target_sources(isoline_core
    PRIVATE
        BranchLayout.cpp
        Encoder.cpp
        Expansion.cpp
        Hardening.cpp
        Immediates.cpp
        Lowering.cpp
        LoweringAggregates.cpp
        LoweringAtomics.cpp
        LoweringFrame.cpp
        LoweringMemory.cpp
        Registers.cpp
        Selector.cpp
        StepInterpreter.cpp
        Target.cpp
        Trampoline.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            BranchLayout.hpp
            Encoder.hpp
            EncodingFields.hpp
            Encodings.def
            EncodingSamples.hpp
            Expansion.hpp
            ExpansionRows.def
            ExpansionRows.hpp
            FrameRows.def
            FrameRows.hpp
            Hardening.hpp
            Immediates.hpp
            InstructionMeanings.hpp
            Instructions.hpp
            LogicalImmediates.def
            Meanings.def
            Lowering.hpp
            PseudoContracts.def
            Registers.hpp
            Selection.def
            RelaxedChoices.hpp
            Routines.def
            Routines.hpp
            Selector.hpp
            ShufflePatterns.def
            ShufflePatterns.hpp
            StepInterpreter.hpp
            StepProviders.def
            StepRows.def
            StepRows.hpp
            StubRows.def
            StubRows.hpp
            Target.hpp
            VectorModifiedImmediates.def)

# The generator of LogicalImmediates.def, from decodeLogicalImmediate() alone (a header function, so it links
# nothing of the library): `--output <file>` writes the table, `--check <file>` compares. The table is
# checked in rather than generated at build time, so that a cross build needs no host tool; the ctest
# logical-immediates.uptodate (under a cross build's emulator) keeps the two equal. Test support, so built
# with the tests alone. llvm-mc's agreement with every row is the arm64 encoding oracle's
# (tests/encoding, scripts/check-encodings.py --logical-immediates).
if(ISOLINE_TESTING)
    add_executable(isoline_generate_logical_immediates tools/GenerateLogicalImmediates.cpp)
    target_include_directories(isoline_generate_logical_immediates PRIVATE "${PROJECT_SOURCE_DIR}/src")
    isoline_apply_target_policy(isoline_generate_logical_immediates)
    add_test(NAME logical-immediates.uptodate
             COMMAND isoline_generate_logical_immediates --check
                     "${CMAKE_CURRENT_SOURCE_DIR}/LogicalImmediates.def")
    set_tests_properties(logical-immediates.uptodate PROPERTIES LABELS unit)
endif()

# The generator of VectorModifiedImmediates.def, from decodeVectorModifiedImmediate() alone (testing/
# VectorModifiedImmediates.hpp, a header), checked in and kept equal by vector-modified-immediates.uptodate for
# the same reasons. llvm-mc reads every row's movi, mvni or fmov as the value it is meant to write
# (tests/encoding's encoding-oracle.arm64-vector-immediates).
if(ISOLINE_TESTING)
    add_executable(isoline_generate_vector_modified_immediates tools/GenerateVectorModifiedImmediates.cpp)
    target_include_directories(isoline_generate_vector_modified_immediates PRIVATE "${PROJECT_SOURCE_DIR}/src")
    isoline_apply_target_policy(isoline_generate_vector_modified_immediates)
    add_test(NAME vector-modified-immediates.uptodate
             COMMAND isoline_generate_vector_modified_immediates --check
                     "${CMAKE_CURRENT_SOURCE_DIR}/VectorModifiedImmediates.def")
    set_tests_properties(vector-modified-immediates.uptodate PROPERTIES LABELS unit)
endif()
