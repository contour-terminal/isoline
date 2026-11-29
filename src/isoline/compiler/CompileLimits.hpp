// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <limits>

namespace isoline::compiler
{

/// The compiler's caps on one module's input: what a hostile module cannot push it past, each refused
/// with a named CompileError rather than paid for in memory or time. Per function unless stated; fixed
/// at construction (CompileConfig), and part of an artifact's key (P8). Memory is not capped here: the
/// whole compile draws on the load's LoadLimits::maxCompileBytes, one budget for every engine.
struct CompileLimits
{
    /// The most decoded body units a function may have (the fast interpreter's bodyUnits(): the
    /// instructions and their side-table entries), refused FunctionTooLarge. A unit takes at least one
    /// byte of input, so the default is the JS API's 7'654'321-byte body limit, or tighter.
    uint64_t maxFunctionBodyUnits = 7'654'321;

    /// The most IR instructions translation may produce for a function, refused TooManyInstructions:
    /// the compiled engine's own implementation limit.
    uint64_t maxFunctionInstructions = 4'000'000;

    /// The most parameters one block may take (a loop's assigned locals, a merge's values), refused
    /// TooManyBlockParameters.
    uint32_t maxBlockParameters = 100'000;

    /// The most loop-header parameters a function may take over all its loops (assignedLocalsPerLoop():
    /// each local a loop assigns, an inner loop's counted in every loop around it), refused
    /// TooManyBlockParameters.
    uint64_t maxTotalBlockParameters = 4'000'000;
    /// The most branch arguments a function may pass over all its branches, refused
    /// TooManyBranchArguments: each branch's results and locals, a loop's back edge its assigned
    /// locals, a forward edge the locals it modified, and the arguments a merge settles each edge to.
    /// The context values a branch also passes, at most three, are not counted: every branch is an IR
    /// instruction, so maxFunctionInstructions bounds them.
    uint64_t maxBranchArguments = 16'000'000;
    /// The most entries a function's IR operand pool, or its immediate pool, may hold (a call's
    /// arguments, a branch's, a br_table's targets), refused PoolTooLarge. The default is what a 32-bit
    /// pool index addresses (intermediate::MaxPoolEntries), and nothing larger is honoured.
    uint64_t maxPoolEntries = std::numeric_limits<uint32_t>::max();

    /// The most live-in entries register allocation's liveness may find for a function, refused
    /// LiveSetTooLarge at the first past it: one per value for each block it is live into
    /// (machine::computeLiveIntervals()). Liveness is the one analysis whose size can be the product of two
    /// input dimensions, values live across blocks × those blocks, so it takes a cap of its own: 2^24
    /// entries take 128 MiB of sets at their peak, and the ranges they become as much again, which no
    /// function of a module within the default caps that is not built to reach it comes near. Nothing past
    /// what a 32-bit offset addresses is honoured.
    uint64_t maxLiveInEntries = uint64_t { 1 } << 24U;
    /// The artifact's cap per byte of the module (ValidatedModule's source bytes), checked after each
    /// function, refused ArtifactTooLarge: the module's code may not exceed
    /// max(artifactBytesFloor, artifactBytesPerModuleByte × source bytes + artifactBytesPerFunction ×
    /// functions + artifactBytesPerSwitchTarget × br_table labels).
    uint32_t artifactBytesPerModuleByte = 4;

    /// The artifact's cap for a small module, below which artifactBytesPerModuleByte does not reach.
    uint64_t artifactBytesFloor = uint64_t { 64 } * 1024;

    /// The artifact's allowance per function of the code section, beside artifactBytesPerModuleByte: what any
    /// function's code takes whatever its body (its prologue's checks, the entry poll's slow path saving its
    /// arguments, its entry adapter), which a module of many small functions needs past what its few bytes
    /// each allow (the spec suite's names.wast: 7'584 bytes, 480 functions). A function costs at least four
    /// bytes of the module, so the cap stays linear in its size.
    uint32_t artifactBytesPerFunction = 1024;

    /// The artifact's allowance per br_table label, its default included, beside the others: the jump table
    /// entry each takes (4 bytes), which a module of large tables needs past what its label bytes allow (the
    /// spec suite's br_table.wast: one table of 15'675 labels, a byte each). A label takes at least a byte of
    /// its module, so the cap stays linear in its size.
    uint32_t artifactBytesPerSwitchTarget = 4;

    /// Whether both hold the same caps.
    [[nodiscard]] bool operator==(CompileLimits const&) const = default;
};

} // namespace isoline::compiler
