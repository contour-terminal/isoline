// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <limits>

namespace isoline::compiler
{

/// The bytes one guard-page fault site's record takes (FaultSite, which checks it): what
/// CompileLimits::artifactBytesPerMemoryAccess allows each access by default. A constant here, so that the
/// limits stay data an engine-free embedder includes without the compiler's records.
inline constexpr uint32_t FaultSiteBytes = 20;

/// The bytes one stack-map entry's record takes (StackMapEntry, which checks it): what the artifact cap grows
/// by per safepoint (P5b Decision D22).
inline constexpr uint32_t StackMapEntryBytes = 16;

/// The bytes one stack-map slot takes (CompiledCode::stackMapSlots' int32_t): what the artifact cap grows by
/// per root a safepoint lists (P5b Decision D22).
inline constexpr uint32_t StackMapSlotBytes = 4;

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
    /// arguments, a branch's, a br_table's targets), refused PoolTooLarge. Translation honours at most half
    /// of what a 32-bit pool index addresses (translation::translationPoolCap(): intermediate::MaxPoolEntries
    /// / 2), the default included: the other half is headroom, so that its backstop, one instruction past
    /// the cap, refuses guest input long before the pool index's own limit would end the process.
    uint64_t maxPoolEntries = std::numeric_limits<uint32_t>::max();

    /// The most live-in entries register allocation's liveness may find for a function, refused
    /// LiveSetTooLarge at the first past it: one per value for each block it is live into
    /// (machine::computeLiveIntervals()). Liveness is the one analysis whose size can be the product of two
    /// input dimensions, values live across blocks × those blocks, so it takes a cap of its own: 2^24
    /// entries take 128 MiB of sets at their peak, and the ranges they become as much again, which no
    /// function of a module within the default caps that is not built to reach it comes near. Nothing past
    /// what a 32-bit offset addresses is honoured.
    uint64_t maxLiveInEntries = uint64_t { 1 } << 24U;
    /// The code cap of the smallest function: what any function's code and its entry adapter may take
    /// however small its shape, its prologue's checks, the entry poll's slow path and its out-of-line trap
    /// paths included. A function's cap is derived from its shape (artifactCapOf(), ArtifactExpansionTable):
    /// min(artifactBytesCeiling, max(artifactBytesFloor, bytesPerUnit × its body units + bytesPerLocal × its
    /// parameters, results and declared locals)), checked after the function and again after its adapter,
    /// refused ArtifactTooLarge. It is a cap, not a reservation: the code buffer draws on maxCompileBytes.
    uint64_t artifactBytesFloor = uint64_t { 64 } * 1024;

    /// The hard ceiling on a function's code cap, whatever its shape derives: a quarter of
    /// api::LoadLimits::maxCompileBytes' default.
    uint64_t artifactBytesCeiling = uint64_t { 64 } << 20U;

    /// The artifact's allowance per guest memory access, counted at translation
    /// (translation::memoryAccessesOf()) and added to its function's cap past the floor and the ceiling: the
    /// fault site an access may record in guard-page mode, a FaultSite each (20 bytes). It is the same in
    /// either bounds mode, so a function dense in accesses that compiles with explicit checks is not refused
    /// under guard pages for its sites. An access takes at least three bytes of its module (its opcode and
    /// memarg), so the cap stays linear in its size.
    uint32_t artifactBytesPerMemoryAccess = FaultSiteBytes;

    /// The most exception edges a function's safepoints may carry over all of them, refused
    /// TooManyExceptionEdges (P5b Decision D22): one per catch clause a call or a throw inside a try_table
    /// may unwind to in its own function, so a deep nest of try_tables around many calls is the product of
    /// the two. Each edge also passes the locals, which CompileLimits::maxBranchArguments counts.
    uint64_t maxExceptionEdges = 4'000'000;

    /// The most roots a function may keep in cells, refused TooManyRootCells (P5b Decision D22): one one-word
    /// spill slot per value that is a root at any of its safepoints, its own while the value may be read from
    /// it, shared with roots whose spans do not meet (machine::MachineFunction::rootCell()).
    uint32_t maxRootCells = 100'000;

    /// The most stack-map slots a function's safepoints may list over all of them, refused
    /// TooManyStackMapSlots (P5b Decision D22): each safepoint's roots, one slot each.
    uint64_t maxStackMapSlots = 16'000'000;

    /// Whether both hold the same caps.
    [[nodiscard]] bool operator==(CompileLimits const&) const = default;
};

} // namespace isoline::compiler
