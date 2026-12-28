# SPDX-License-Identifier: Apache-2.0

# isoline::compiler: the optimizing compiler from validated modules to native code, and what describes
# it: its configuration, limits and errors, the features it compiles, the target it generates for, the
# layout through which generated code reaches the runtime, its frame descriptions and Windows unwind tables, (intermediate/) its SSA representation,
# (translation/) the translation of WebAssembly into it, (optimization/) the passes over it and
# (machine/) the target seam and the target-independent machine layer: conventions, the host-call
# boundary's type rule, layout, liveness, and
# (registerallocation/) linear-scan register allocation, and (x86_64/) x86-64's register file, conventions,
# its table-driven encoder, its table-driven instruction selection and lowering sequences, and its target,
# and (arm64/) arm64's register file, conventions, frame rule and immediates.
# Its sources take the target policy's floating-point contraction row (cmake/IsolinePedantic.cmake), so
# that constant folding is exact.
# The meanings of the operations and of each target's instructions (intermediate/OperationMeanings*.def,
# x86_64/Meanings.def, arm64/Meanings.def, and the testing/ headers that build them: OperationMeanings.hpp,
# FloatMeaning.hpp and each target's) are the unit tests' oracle: no source of the library includes them, so
# they are in no header set. They are not installed, and lie outside the module's surface, whose export lint
# would otherwise dump their constexpr builders: 1.49 of the 2.53 GB of its AST dump (#541).
target_sources(isoline_core
    PRIVATE
        CodeDump.cpp
        CodeMap.cpp
        CompileError.cpp
        Compiler.cpp
        FeatureSupport.cpp
        FunctionArena.cpp
        StackMaps.cpp
        TypedEntry.cpp
        WindowsUnwind.cpp
        intermediate/Dominators.cpp
        intermediate/Function.cpp
        intermediate/KnownBits.cpp
        intermediate/MemoryStretches.cpp
        intermediate/Printer.cpp
        intermediate/Verifier.cpp
        machine/CallingConvention.cpp
        machine/CodeBuffer.cpp
        machine/Linearize.cpp
        machine/Liveness.cpp
        machine/MachineFunction.cpp
        machine/MachineVerifier.cpp
        machine/TargetTable.cpp
        optimization/BoundsChecks.cpp
        optimization/ConstantFolding.cpp
        optimization/ControlFlow.cpp
        optimization/DeadCode.cpp
        optimization/HeapBases.cpp
        optimization/LoopConstants.cpp
        optimization/PassTable.cpp
        optimization/Rewrite.cpp
        optimization/StoreForwarding.cpp
        optimization/TrivialParameters.cpp
        registerallocation/LinearScan.cpp
        registerallocation/ParallelMoves.cpp
        registerallocation/SpillSlots.cpp
        translation/LoopAssignments.cpp
        translation/Atomics.cpp
        translation/ExceptionTranslation.cpp
        translation/MemoryTranslation.cpp
        translation/TailCalls.cpp
        translation/Translator.cpp
        translation/VectorTranslation.cpp
        x86_64/Disassembler.cpp
        x86_64/Encoder.cpp
        x86_64/InstructionText.cpp
        x86_64/Lowering.cpp
        x86_64/LoweringAtomics.cpp
        x86_64/LoweringVector.cpp
        x86_64/Selector.cpp
        x86_64/StepInterpreter.cpp
        x86_64/Target.cpp
        x86_64/Trampoline.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            BoundsMode.hpp
            CancellationPoll.hpp
            CodeDump.hpp
            CodeMap.hpp
            CompileConfig.hpp
            CompiledCode.hpp
            TypedEntry.hpp
            FaultSite.hpp
            CompileError.hpp
            Compiler.hpp
            ContextLayout.hpp
            FeatureSupport.hpp
            CountingSort.hpp
            FunctionArena.hpp
            LiveInCharge.hpp
            FrameDescription.hpp
            GcSelection.hpp
            HostScratch.hpp
            IndirectTargets.hpp
            StackMapBuilder.hpp
            StackMaps.hpp
            intermediate/Dominators.hpp
            intermediate/FrameAccounting.hpp
            intermediate/Function.hpp
            intermediate/Guards.hpp
            intermediate/HeapAddresses.hpp
            intermediate/Interruption.hpp
            intermediate/KnownBits.hpp
            intermediate/MemoryStretches.hpp
            intermediate/Operation.hpp
            intermediate/Operations.def
            intermediate/PolledGrowth.hpp
            intermediate/Printer.hpp
            intermediate/SimdOperations.def
            intermediate/SimdOperations.hpp
            intermediate/TruncationBounds.hpp
            intermediate/Verifier.hpp
            machine/CallingConvention.hpp
            machine/CodeBuffer.hpp
            machine/CompiledSteps.hpp
            machine/ContextReload.hpp
            machine/Contracts.hpp
            machine/ConstantDivision.hpp
            machine/Disassembly.hpp
            machine/ExpansionInterpreter.hpp
            machine/ExpansionSteps.hpp
            machine/FaultSiteLocation.hpp
            machine/FoldRules.hpp
            machine/FrameRule.hpp
            machine/Frames.hpp
            machine/HostAdapterTable.hpp
            machine/HostBoundary.hpp
            machine/Linearize.hpp
            machine/Liveness.hpp
            machine/MachineFunction.hpp
            machine/MachineVerifier.hpp
            machine/LaneMeanings.hpp
            machine/Meaning.hpp
            machine/RegisterRoles.hpp
            machine/Registers.hpp
            machine/Routines.hpp
            machine/ShadowStack.hpp
            machine/ShadowStackSamples.hpp
            machine/Steps.hpp
            machine/StubCalls.hpp
            machine/Target.hpp
            machine/VectorConstantPool.hpp
            machine/TargetTable.hpp
            machine/WideValues.hpp
            optimization/FoldingTable.hpp
            optimization/PassTable.hpp
            optimization/Rewrite.hpp
            registerallocation/LinearScan.hpp
            registerallocation/ParallelMoves.hpp
            registerallocation/SpillSlots.hpp
            translation/Atomics.hpp
            translation/BackEdgePolls.hpp
            translation/ExceptionTranslation.hpp
            translation/LoopAssignments.hpp
            translation/MemoryTranslation.hpp
            translation/NumericRules.hpp
            translation/RelaxedTranslation.hpp
            translation/TailCalls.hpp
            translation/Translator.hpp
            translation/VectorTranslation.hpp
            x86_64/Disassembler.hpp
            x86_64/Encoder.hpp
            x86_64/Encodings.def
            x86_64/EncodingSamples.hpp
            x86_64/ExpansionRows.def
            x86_64/ExpansionRows.hpp
            x86_64/FrameRows.def
            x86_64/FrameRows.hpp
            x86_64/Instructions.hpp
            x86_64/InstructionText.hpp
            x86_64/Lowering.hpp
            x86_64/LoweringVector.hpp
            x86_64/PseudoContracts.def
            x86_64/Registers.hpp
            x86_64/RelaxedChoices.hpp
            x86_64/Routines.def
            x86_64/Routines.hpp
            x86_64/Selection.def
            x86_64/Selector.hpp
            x86_64/ShufflePatterns.def
            x86_64/ShufflePatterns.hpp
            x86_64/SlotCopies.hpp
            x86_64/StepInterpreter.hpp
            x86_64/StepProviders.def
            x86_64/StepRows.def
            x86_64/StubRows.def
            x86_64/StubRows.hpp
            WindowsUnwind.hpp
            x86_64/Target.hpp
            x86_64/VectorChoices.def
            x86_64/VectorChoices.hpp
            x86_64/VectorSequences.def
            x86_64/VectorSequences.hpp)

# When a compile verifies its functions (optimization::Verification, Compiler.cpp's BuildVerification): after
# each pass in a debug build, where a pass's bug is found at the pass, and once after the pipeline in an
# optimized one. A value, not a switch in the logic.
set_property(SOURCE Compiler.cpp TARGET_DIRECTORY isoline_core APPEND PROPERTY COMPILE_DEFINITIONS
    "ISOLINE_COMPILE_VERIFICATION=$<IF:$<CONFIG:Debug>,AfterEachPass,AtEnd>")

# The generator of intermediate/SimdOperations.def, from binary::OpcodeTable alone (a header, so it links nothing
# of the library): `--output <file>` writes the table, `--check <file>` compares. Checked in rather than
# generated at build time, as arm64's immediate tables are, so that a cross build needs no host tool; the ctest
# simd-operations.uptodate (under a cross build's emulator) keeps the two equal. Test support, so built with the
# tests alone.
if(ISOLINE_TESTING)
    add_executable(isoline_generate_simd_operations intermediate/tools/GenerateSimdOperations.cpp)
    target_include_directories(isoline_generate_simd_operations PRIVATE "${PROJECT_SOURCE_DIR}/src")
    isoline_apply_target_policy(isoline_generate_simd_operations)
    add_test(NAME simd-operations.uptodate
             COMMAND isoline_generate_simd_operations --check
                     "${CMAKE_CURRENT_SOURCE_DIR}/intermediate/SimdOperations.def")
    set_tests_properties(simd-operations.uptodate PROPERTIES LABELS unit)
endif()

add_subdirectory(arm64)
