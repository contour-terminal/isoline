# SPDX-License-Identifier: Apache-2.0

# isoline::compiler: the optimizing compiler from validated modules to native code, and what describes
# it: its configuration, limits and errors, the features it compiles, the target it generates for, the
# layout through which generated code reaches the runtime, (intermediate/) its SSA representation,
# (translation/) the translation of WebAssembly into it, (optimization/) the passes over it and
# (machine/) the target seam and the target-independent machine layer: conventions, the host-call
# boundary's type rule, layout, liveness, and
# (registerallocation/) linear-scan register allocation, and (x86_64/) x86-64's register file, conventions,
# its table-driven encoder, its table-driven instruction selection and lowering sequences, and its target.
# Its sources take the target policy's floating-point contraction row (cmake/IsolinePedantic.cmake), so
# that constant folding is exact.
target_sources(isoline_core
    PRIVATE
        CompileError.cpp
        FeatureSupport.cpp
        FunctionArena.cpp
        intermediate/Dominators.cpp
        intermediate/Function.cpp
        intermediate/MemoryStretches.cpp
        intermediate/Printer.cpp
        intermediate/Verifier.cpp
        translation/LoopAssignments.cpp
        translation/MemoryTranslation.cpp
        translation/Translator.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            CancellationPoll.hpp
            CompileConfig.hpp
            CompileError.hpp
            CompileLimits.hpp
            ContextLayout.hpp
            FeatureSupport.hpp
            CountingSort.hpp
            FunctionArena.hpp
            LiveInCharge.hpp
            intermediate/Dominators.hpp
            intermediate/Function.hpp
            intermediate/Guards.hpp
            intermediate/Interruption.hpp
            intermediate/MemoryStretches.hpp
            intermediate/Operation.hpp
            intermediate/Operations.def
            intermediate/PolledGrowth.hpp
            intermediate/Printer.hpp
            intermediate/Verifier.hpp
            machine/TargetDescription.hpp
            translation/LoopAssignments.hpp
            translation/MemoryTranslation.hpp
            translation/NumericRules.hpp
            translation/Translator.hpp)

# When a compile verifies its functions (optimization::Verification, Compiler.cpp's BuildVerification): after
# each pass in a debug build, where a pass's bug is found at the pass, and once after the pipeline in an
# optimized one. A value, not a switch in the logic.
