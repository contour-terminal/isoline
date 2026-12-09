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
target_sources(isoline_core
    PRIVATE
        CodeDump.cpp
        CodeMap.cpp
        CompileError.cpp
        Compiler.cpp
        FeatureSupport.cpp
        FunctionArena.cpp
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
        translation/MemoryTranslation.cpp
        translation/TailCalls.cpp
        translation/Translator.cpp
        x86_64/Disassembler.cpp
        x86_64/Encoder.cpp
        x86_64/InstructionText.cpp
        x86_64/Lowering.cpp
        x86_64/LoweringAtomics.cpp
        x86_64/Selector.cpp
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
            FaultSite.hpp
            CompileError.hpp
            Compiler.hpp
            ContextLayout.hpp
            FeatureSupport.hpp
            CountingSort.hpp
            FunctionArena.hpp
            LiveInCharge.hpp
            FrameDescription.hpp
            HostScratch.hpp
            IndirectTargets.hpp
            StackMaps.hpp
            intermediate/Dominators.hpp
            intermediate/Function.hpp
            intermediate/Guards.hpp
            intermediate/Interruption.hpp
            intermediate/KnownBits.hpp
            intermediate/MemoryStretches.hpp
            intermediate/Operation.hpp
            intermediate/Operations.def
            intermediate/PolledGrowth.hpp
            intermediate/Printer.hpp
            intermediate/TruncationBounds.hpp
            intermediate/Verifier.hpp
            machine/CallingConvention.hpp
            machine/CodeBuffer.hpp
            machine/ContextReload.hpp
            machine/ConstantDivision.hpp
            machine/Disassembly.hpp
            machine/FaultSiteLocation.hpp
            machine/FoldRules.hpp
            machine/FrameRule.hpp
            machine/HostBoundary.hpp
            machine/Linearize.hpp
            machine/Liveness.hpp
            machine/MachineFunction.hpp
            machine/MachineVerifier.hpp
            machine/RegisterRoles.hpp
            machine/Registers.hpp
            machine/ShadowStack.hpp
            machine/ShadowStackSamples.hpp
            machine/Target.hpp
            machine/TargetTable.hpp
            machine/WideValues.hpp
            optimization/FoldingTable.hpp
            optimization/PassTable.hpp
            optimization/Rewrite.hpp
            registerallocation/LinearScan.hpp
            registerallocation/ParallelMoves.hpp
            registerallocation/SpillSlots.hpp
            translation/Atomics.hpp
            translation/LoopAssignments.hpp
            translation/MemoryTranslation.hpp
            translation/NumericRules.hpp
            translation/TailCalls.hpp
            translation/Translator.hpp
            x86_64/Disassembler.hpp
            x86_64/Encoder.hpp
            x86_64/Encodings.def
            x86_64/EncodingSamples.hpp
            x86_64/Instructions.hpp
            x86_64/InstructionText.hpp
            x86_64/Lowering.hpp
            x86_64/Registers.hpp
            x86_64/Selection.def
            x86_64/Selector.hpp
            x86_64/SimdTierTable.hpp
            x86_64/SlotCopies.hpp
            WindowsUnwind.hpp
            x86_64/Target.hpp)

# When a compile verifies its functions (optimization::Verification, Compiler.cpp's BuildVerification): after
# each pass in a debug build, where a pass's bug is found at the pass, and once after the pipeline in an
# optimized one. A value, not a switch in the logic.
set_property(SOURCE Compiler.cpp TARGET_DIRECTORY isoline_core APPEND PROPERTY COMPILE_DEFINITIONS
    "ISOLINE_COMPILE_VERIFICATION=$<IF:$<CONFIG:Debug>,AfterEachPass,AtEnd>")

add_subdirectory(arm64)
