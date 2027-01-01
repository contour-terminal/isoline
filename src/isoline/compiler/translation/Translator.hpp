// SPDX-License-Identifier: Apache-2.0
#pragma once

// Translation from a validated WebAssembly function body to the compiler's SSA intermediate
// representation: control flow, locals, numerics, calls, globals, the execution budget's polls and the
// context values. One pass over the decoded body, with explicit stacks and no recursion; every cap of
// CompileLimits a hostile body could push past is refused with its CompileError.

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/translation/ExceptionTranslation.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

namespace isoline::validate
{
class ValidatedModule;
} // namespace isoline::validate

namespace isoline::compiler::translation
{

/// What translating any function of a module looks up in the module's index spaces, built once per
/// module: an imported function's or global's entry would otherwise cost a scan of the imports per
/// function, quadratic over a module of many imports and many functions.
class ModuleIndex
{
  public:
    /// The index of @p module, allocated from @p memory.
    /// @param module The module; outlives the index.
    /// @param memory What the index allocates from.
    ModuleIndex(binary::Module const& module, std::pmr::memory_resource& memory);

    /// The module it indexes.
    [[nodiscard]] binary::Module const& module() const noexcept { return *_module; }

    /// How many functions the module imports: the first indices of its function index space.
    [[nodiscard]] uint32_t importedFunctionCount() const noexcept
    {
        return static_cast<uint32_t>(_importedFunctionTypes.size());
    }

    /// The type index of function @p function of the function index space (Require: within it).
    [[nodiscard]] uint32_t functionType(uint32_t function) const noexcept;

    /// The type of global @p global of the global index space (Require: within it).
    [[nodiscard]] binary::GlobalType const& globalType(uint32_t global) const noexcept;

    /// The constant instruction global @p global always holds, where the module fixes it: a defined,
    /// immutable global whose initializer is one numeric constant (`i32.const`, `i64.const`, `f32.const`,
    /// `f64.const`). global.get of it is that constant, as Wasmtime folds it, and loads nothing (Require:
    /// within the index space).
    /// @return The initializer's constant instruction; none for an imported, mutable or computed global.
    [[nodiscard]] binary::Instruction const* constantInitializer(uint32_t global) const noexcept;

    /// How many memories the module has, imported and defined.
    [[nodiscard]] uint32_t memoryCount() const noexcept
    {
        return static_cast<uint32_t>(_importedMemories.size() + _module->memories.size());
    }

    /// The type of memory @p memory of the memory index space (Require: within it).
    [[nodiscard]] binary::MemoryType const& memoryType(uint32_t memory) const noexcept;

    /// How many tables the module imports: the first indices of its table index space.
    [[nodiscard]] uint32_t importedTableCount() const noexcept
    {
        return static_cast<uint32_t>(_importedTables.size());
    }

    /// The type of table @p table of the table index space (Require: within it).
    [[nodiscard]] binary::TableType const& tableType(uint32_t table) const noexcept;

    /// The function type of tag @p tag of the tag index space, whose parameters are its payload (Require:
    /// within it).
    [[nodiscard]] binary::FuncType const& tagType(uint32_t tag) const noexcept;

    /// Whether the module's calls are safepoints: whether it uses exception handling (exceptionSitesOf()).
    [[nodiscard]] ExceptionSites exceptionSites() const noexcept { return _exceptionSites; }

  private:
    binary::Module const* _module;
    ExceptionSites _exceptionSites;
    std::pmr::vector<uint32_t> _importedTagTypes;
    std::pmr::vector<uint32_t> _importedFunctionTypes;
    std::pmr::vector<binary::GlobalType const*> _importedGlobals;
    std::pmr::vector<binary::MemoryType const*> _importedMemories;
    std::pmr::vector<binary::TableType const*> _importedTables;
};

/// What translate() translates, and within which caps.
struct TranslationInput
{
    /// The module, validated. Translation refuses a feature outside `features` where it meets one
    /// (checkOpcodeWithin(), checkValueTypeWithin()), so it needs no checkModule() first.
    validate::ValidatedModule const& module;
    ModuleIndex const& index;    ///< The module's index, built once for all its functions.
    uint32_t codeIndex;          ///< The function, by its index in the code section.
    runtime::ExecutionMode mode; ///< Deterministic canonicalizes every NaN result.
    CompileLimits const& limits; ///< The caps.
    /// Polled before the first instruction and every 65'536 IR instructions after, at a WebAssembly
    /// instruction boundary.
    CompileCancellation const& cancellation;
    /// Explicit checks every access; GuardPages lets accesses rely on layout where it covers them.
    BoundsMode boundsMode;
    /// The layout accesses rely on in BoundsMode::GuardPages (CompileConfig::layout); {} in Explicit mode.
    /// A reference, as the caps are: the input names every field, none defaulted.
    runtime::MemoryLayout const& layout;
    /// What the target's stores do when they straddle the end: whether the guard may catch a wide store.
    runtime::StoreFaultAtomicity storeAtomicity;
    /// The features whose instructions and values translation lowers (checkOpcodeWithin(),
    /// checkValueTypeWithin()): translatedFeatures() for a compile; a translation test of a feature no
    /// target selects yet adds it, and one of a refusal leaves one out.
    FeatureSet const& features;
    /// Whether the observer-only poll sites are emitted (CompileConfig::observerPolls), and so whether every
    /// schedule-point poll reloads the shared memories' bounds (translation/Atomics.hpp).
    ObserverPolls observerPolls;
    /// Whether every call of the function index space is a safepoint (P5b Decisions D6, D15, D16):
    /// AtEveryCall where the compile's features hold exception handling (exceptionSitesFor()), whether or not
    /// the module uses it, since an exception may unwind through any frame; a module that uses it is held to
    /// it either way. A call without roots or exception edges is P5's call, with a record of its site.
    ExceptionSites exceptionSites;
    /// Which references a safepoint's root set reads (P20 Decisions D2, D6): exnrefs alone where the
    /// compile's features lack garbage collection, objects and externrefs too where they hold it
    /// (tracedReferencesFor()).
    TracedReferences tracedReferences;
    /// The function imports whose direct calls become context slot accesses (areContextSlotImports()); empty
    /// for none.
    std::span<runtime::ContextSlotImport const> contextSlots;
};

/// Whether @p imports may be TranslationInput::contextSlots of the module @p index indexes: ascending by
/// function without repeats, each a function import whose type is its access's (a get () -> (t), a set
/// (t) -> ()), of a slot below runtime::ContextSlotCount.
/// @param index The module's index.
/// @param imports The list.
/// @return Whether it may.
[[nodiscard]] bool areContextSlotImports(ModuleIndex const& index,
                                         std::span<runtime::ContextSlotImport const> imports) noexcept;

/// areContextSlotImports() of a module without an index: one is made where @p imports holds any.
/// @param module The module.
/// @param imports The list.
/// @return Whether it may.
/// @throws std::bad_alloc When the host has no memory for the index.
[[nodiscard]] bool areContextSlotImports(binary::Module const& module,
                                         std::span<runtime::ContextSlotImport const> imports);

/// The most entries translate() lets a function's operand pool, or its immediate pool, hold: the
/// CompileLimits::maxPoolEntries of @p limits, never more than half of what a pool index addresses
/// (intermediate::MaxPoolEntries / 2). The other half is headroom for the translation's backstop, which
/// refuses a pool past the cap at the instruction after the append that passed it: one instruction's
/// emission, which every other cap bounds far below 2^31 entries, then never reaches the pool index's own
/// limit, whatever cap an embedder sets.
/// @param limits The compile's caps.
/// @return The cap translation holds each pool to.
[[nodiscard]] constexpr uint64_t translationPoolCap(CompileLimits const& limits) noexcept
{
    return std::min(limits.maxPoolEntries, intermediate::MaxPoolEntries / 2);
}

/// Entries of a function's two pools: its operand pool's and its immediate pool's.
struct PoolEntries
{
    uint64_t operands = 0;   ///< In the operand pool.
    uint64_t immediates = 0; ///< In the immediate pool.
};

/// What translation's latest reservation lets the pools reach: the pools as they stood, the demand it
/// reserved and the instruction's fixed part (P5b Task 3's review; #69). A construct that appends more
/// than it reserved passes it whatever the pools' fill, where the cap (translationPoolCap()) shows only
/// the overrun that lands on it.
class ReservationCeiling
{
  public:
    /// The ceiling of a reservation of @p demand entries beyond @p pools.
    /// @param pools The pools when the reservation was made.
    /// @param demand What it reserved, the fixed part included.
    constexpr ReservationCeiling(PoolEntries pools, PoolEntries demand) noexcept:
        _limit { .operands = pools.operands + demand.operands,
                 .immediates = pools.immediates + demand.immediates }
    {
    }

    /// Whether @p pools lie within the ceiling: every append since the reservation was reserved.
    [[nodiscard]] constexpr bool covers(PoolEntries pools) const noexcept
    {
        return pools.operands <= _limit.operands && pools.immediates <= _limit.immediates;
    }

    /// Ends the process unless @p pools lie within the ceiling: a construct outran its reservation, which
    /// is a defect of the translator, never of the module.
    /// @param pools The pools as they stand.
    void check(PoolEntries pools) const noexcept;

  private:
    PoolEntries _limit; ///< The most entries each pool may hold.
};

/// Whether translation holds the pools to each reservation's ceiling (ReservationCeiling::check()).
enum class CeilingCheck : uint8_t
{
    Skipped,  ///< The pool cap's backstop alone refuses an overrun, at the next instruction.
    Enforced, ///< Every reservation, and the function's end, checks the latest reservation's ceiling.
};

/// Debug builds, which the tests run, enforce the ceiling, so that every test driving a construct checks
/// its reservation. Release builds skip it: their compile path stays as it was, and a construct's overrun
/// is refused there as before, by the backstop once it passes the cap (#69's ruling).
#ifdef NDEBUG
inline constexpr auto TranslationCeilingCheck = CeilingCheck::Skipped;
#else
inline constexpr auto TranslationCeilingCheck = CeilingCheck::Enforced;
#endif

/// Translates one function into SSA.
///
/// The entry block's parameters are the WebAssembly parameters. It first polls at FunctionEntry
/// (pollStored), then enters the frame (enterFrame: the call depth, the stack charge, then the native
/// check), then loads the context values (the step countdown, and memory 0's base and bound when the
/// module has a memory), then gives each declared local its zero, a reference local the null of its own
/// heap. Locals are SSA values: local.get, local.set and local.tee emit nothing. A loop header takes the
/// loop's parameters, the locals the loop assigns (assignedLocalsPerLoop()) and the context values. A
/// forward edge passes its target's results, the locals modified on its path since the target's entry,
/// and the context values; the end's merge takes a parameter only where its edges' values differ, a
/// local an edge did not pass counting as its entry value. Branch arguments are charged against
/// CompileLimits::maxBranchArguments. Every branch
/// to a loop goes through a block of its own that polls at LoopBackEdge, so br_if polls only when taken.
/// Every exit stores the countdown and leaves the frame before returning; every call stores it before
/// and reloads the context values after; a trap site stores it when it changed since. Integer division
/// and trapping truncation check explicitly with trapIf; Deterministic mode canonicalizes the NaN results
/// of NumericRuleTable's rows. Dead code emits nothing; a branch hint makes the unlikely successor cold.
///
/// A load or store is checkMemory(index, base, bound) [memory, offset, size] and a load or store of the
/// guarded address it returns; the index keeps the memory's address type (intermediate/Guards.hpp). Under a
/// guard layout, runtime::boundsStrategyFor() decides each access instead: Explicit keeps checkMemory,
/// IndexOnly is checkMemoryIndex(index, base, bound) and Elided unguardedAddress(index, base), both with the
/// same immediates, and the access through either may fault in the guard. A
/// 64-bit memory's access whose offset + size alone passes 2^64 - 1 traps OutOfBoundsMemoryAccess after
/// its operands. Memory 0's base and bound are the context values, another memory's memoryBase and
/// memoryBound, loaded once per block and again after a call or stub. memory.size is the bound shifted by
/// the page size's log2. memory.grow, the bulk operations, the drops, table.grow and table.fill, and
/// table.get and table.set of an imported table call their runtime stub (StubCallTable), which reloads
/// the context values after; a 32-bit memory's or table's size or grow result is narrowed by
/// i32.wrap_i64. A defined table's table.get and table.set are inline: checkTable
/// (OutOfBoundsTableAccess), then loadTableElement or storeTableElement. call_indirect is checkTable
/// (UndefinedElement), loadTableRow of the slot's dispatch row (UninitializedElement where it is null), the
/// type compare (IndirectCallTypeMismatch), then callIndirect of the row. Each
/// call instruction is its CallFormTable row (TailCalls.hpp): a tail call (return_call, return_call_indirect,
/// return_call_ref) makes its call's checks, then leaves the frame and ends its block with its terminator
/// (returnCall, returnCallIndirect, returnCallReference; P5b Decision D7), after which the code is dead.
/// A direct call of an import TranslationInput::contextSlots lists is no call but its access
/// (contextSlotGet32 to contextSlotSet64): no countdown is stored, no context reloaded, and it is no
/// safepoint; its return_call is the access, then the function's return.
///
/// Exception handling (P5b Decisions D15 and D16), where the module uses it (ModuleIndex::exceptionSites())
/// and features admit it: every call of the function index space and every throw is a safepoint. Its roots
/// are the exnrefs of the reference's root set there, dead ones included: every local, then every operand
/// below the call's arguments or the throw's payload, bottom first, each that holds an exnref (a constant
/// null counts as opaque); its opaque count the rest of the set; its label depth the labels open there; its
/// handler the innermost try_table around it that has a clause. Inside such a try_table it carries one
/// exception edge per clause it may unwind to in its function, innermost try_table first and each one's
/// clauses in order, each passing the locals to a landing pad of its own: the pad reads the payload and, for
/// a clause that hands it, the exnref (caughtValue), loads the context values, and goes on to the clause's
/// label as a branch from outside the try_table would. A call with edges ends its block with a jump. A
/// try_table records its handler (Function::handlers()); throw and throw_ref end their blocks.
///
/// Garbage collection (P20b), where features admit it (every compile's since P20b Task 26): each GC
/// instruction is its Operations.def rows. An allocation stores the countdown, is a safepoint with the root
/// set below its operands, no handler and no exception edges, and reloads the context; a field's or element's
/// access traps on a null first (unless proved not null), then reaches the object through heapBase, which is
/// loaded once per block and again after every call, stub and allocation, or through checkArrayIndex's
/// element address; a store of a reference has its writeBarrier right before it, as a bulk array operation of
/// references does; ref.cast, br_on_cast and br_on_cast_fail are testCast, then a trapIf or br_if's branch.
/// @param input The function and its caps.
/// @param memory The compile's arena, which the function and every temporary allocate from. A refusal of
///               it throws std::bad_alloc, which the compile's boundary turns into its error.
/// @return The function, well-formed (intermediate::verify()); or FunctionTooLarge, TooManyInstructions,
///         TooManyBlockParameters, TooManyBranchArguments, TooManyExceptionEdges, PoolTooLarge,
///         UnsupportedFeature or Cancelled, naming the function.
[[nodiscard]] std::expected<intermediate::Function, CompileError> translate(
    TranslationInput const& input, std::pmr::memory_resource& memory);

/// The guest memory accesses of a function translate() returned, before any pass, as the fault sites they
/// may record: one per load and store (a scalar access, or an atomic one of an unshared memory), one per
/// atomic load and store of a shared memory, and two per read-modify-write and compare-exchange of one,
/// whose loop may load before it writes (dead code emits none). What the artifact cap allows a fault site
/// for (CompileLimits::artifactBytesPerMemoryAccess), in either bounds mode.
/// @param function The function as translated.
/// @return How many.
[[nodiscard]] uint64_t memoryAccessesOf(intermediate::Function const& function) noexcept;

} // namespace isoline::compiler::translation
