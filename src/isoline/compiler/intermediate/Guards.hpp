// SPDX-License-Identifier: Apache-2.0
#pragma once

// The lowering contract of the operations that guard an access: what checkMemory, checkTable,
// checkFunctionReference and guardAddress compute, exactly, as data and as constexpr functions. Selection (P5
// Task 13) lowers each of them to a compare, a branch to the trap and, under SpectreGuard::Enabled, a
// select that replaces the guarded pointer by 0. The select's condition must be the trap's, bit for bit,
// so that code running ahead of a mispredicted branch reads through a null pointer and never through
// one the guest chose. The functions here are that condition and that pointer: Task 13's lowerings are
// tested against them, and so is anything that later folds or elides a guard (Task 8).
//
// Two rules are easy to lose in a lowering, and the fast interpreter once lost both:
//  - An I32 index is its low 32 bits, zero-extended, whatever its register's high half holds. A 32-bit
//    memory's or table's index is an I32 value, and a lowering that adds the whole register can form an
//    address past the end that its 64-bit comparison never sees.
//  - The sum index + offset + size is taken without wrapping: an access whose end overflows 64 bits (a
//    64-bit memory's index near 2^64, an offset past 2^63) traps, and its select leaves 0 as for any other
//    access past the end. Comparing a wrapped end, or comparing the index against bound - (offset + size)
//    without treating a negative difference as past the end, lets a memory smaller than its access, or an
//    offset that wraps, through.
//
// Nothing but fixed field offsets is ever added to a guarded pointer after its select: a table slot's
// RefSlot offsets and a dispatch row's FunctionDispatch offsets, which stay within the slot or row the
// select chose or within the first bytes past 0. A load or store has no offset of its own, and every use of
// a pointer is held to come from its guard (GuardedUseTable), so an offset the guest chose never reaches an
// address after its select, where it would make 0 + offset a guest-chosen absolute address under
// misspeculation. Only guardAddress adds a variable offset, and it is itself a guard: 0 stays 0.
//
// Where an access lies within its memory's declared minimum, a checkMemory may clamp index + offset instead
// of the pointer (MemoryClampTable): its select then leaves the memory's base, never 0, and the access reads
// the guest's own first bytes. guardAddress adds only what its dominating check covered (guardCovers()), so
// it stays within them too.
//
// Bounds-check elimination (P5 Task 8) removes a check two ways, and only these, each a row here or a
// function below that the verifier and the pass share:
//  - A constant index whose access ends within the memory's declared minimum (guardMemoryAccess() against
//    minimumBytesOf()) becomes inBoundsAddress, which compares nothing and selects nothing: no index the
//    guest chooses reaches it, and the verifier holds its offset + size to the minimum (GuardBound::
//    MemoryMinimum), as memories never shrink and an import's minimum bounds the memory bound to it.
//  - A check whose bytes a dominating check of the same memory and SSA index covered (guardCovers()), with
//    nothing that may grow or move a memory on any path between (MemoryMotionTable), takes that check's
//    address, through guardAddress when its offset is further on. The clamp is the dominating check's
//    select, which guardAddress keeps (0 stays 0): an elided check never means an elided clamp.
//
// Guard pages (P7) add three guards of a 32-bit memory whose accesses fault in the layout's guard rather
// than being checked whole (GuardRow::faultMode MayFault): checkMemoryIndex compares the index alone and
// returns base + index + offset, its select replacing the index by 0, so a misspeculated access reads
// base + offset, which the guard holds (StrategyRule::BeyondTheGuard); clampAddress takes a dominating one's
// clamped index at its own offset, with no compare and no select of its own (IndexSelect::Dominating);
// unguardedAddress compares nothing. Only a load or a store may take their pointers (FaultingRoot), and
// clampAddress the pointer whose index it takes: guardAddress would move an address past what the guard
// holds. Bounds-check elimination applies both rules to them: a constant index within the minimum becomes
// inBoundsAddress, and a checkMemoryIndex a dominating one of the same memory and index proved becomes
// clampAddress of that one (SpectreGuard::Enabled) or unguardedAddress (Disabled), any offset within the
// guard; and a guard-page guard whose bytes a dominating checkMemory of the same memory and index covered
// (guardCovers(); a store that may tear keeps one) takes that check's pointer, through guardAddress when its
// offset is further on, as a covered checkMemory does.
// A store that may tear keeps its explicit check under guard pages, so that a store past the end traps
// before it writes any byte; where the layout contains every address the store can form (runtime::
// StrategyRule::ContainedTearingStore: Wasmtime parity, never a capped reservation), that check is
// checkMemoryContained, which compares and traps but selects nothing (PointerClamp::WithinReservation): the
// select stops a misspeculated load from reading what the guest may not, and the reservation already does.
// Bounds-check elimination lets a check prove only guards whose clamp it gives: one that needs no select
// proves only guards that need none either (needsNoSelect()). Its covered accesses are of the same memory and
// index and end no further, so the layout contains them by the same proof, and a load that takes its pointer
// (an unguardedAddress it covered) is as safe under misspeculation as its own unguarded pointer was.
// A guard of the very offset a dominating one of the same memory and index took, checkMemoryIndex,
// clampAddress or unguardedAddress alike, is that guard's pointer: the same address and the same select, so
// the access takes it and the guard is removed.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <utility>

#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>

namespace isoline::compiler::intermediate
{

/// The bit at which a Ref's word holds its heap's kind (runtime::wordOf()).
inline constexpr auto RefWordHeapKindShift = runtime::RefWordHeapKindShift;
/// The bit at which a Ref's word holds its address (runtime::wordOf()).
inline constexpr auto RefWordAddressShift = runtime::RefWordAddressShift;

/// What a guard's index is compared against.
enum class GuardBound : uint8_t
{
    None,        ///< Nothing: guardAddress and clampAddress compare nothing, their dominating check did.
    MemoryBytes, ///< The memory's bound operand: its size in bytes.
    TableSize,   ///< The table's size (runtime::TableView::size).
    /// The capacity of the store's dispatch rows (ExecutionState::dispatchCapacity), compared only for the
    /// select: an address the store issued lies below it, so nothing traps.
    DispatchCapacity,
    /// Nothing but null: a row a table slot holds (loadTableRow), formed within the store's dispatch rows
    /// where the slot was made, is selected there; a null one traps.
    StoredRow,
    /// The memory's declared minimum in bytes, statically: inBoundsAddress compares nothing at run time, and
    /// the verifier holds its offset + size to the minimum it is given.
    MemoryMinimum,
    /// Nothing at run time: the layout's reservation and guard hold every index (unguardedAddress), and an
    /// access past the end faults in the guard.
    Reservation,
    /// The array's length, which its header holds (checkArrayIndex, P20b D12): the I32 index is compared to
    /// it unsigned, and selected 0 past it.
    ArrayLength,
};

/// Whether a guard's end can overflow, and what an overflow does.
enum class EndOverflow : uint8_t
{
    /// Never: the guard adds nothing to its index, or (the guard-page guards) a 32-bit index and an offset
    /// within the guard, whose sum stays below 2^33.
    Impossible,
    Traps, ///< index + offset + size is computed without wrapping; past 2^64 - 1 it traps and selects 0.
};

/// What a guard's trap names as its subject (runtime::Trap::subject), zero-extended, when its trap code is
/// UndefinedElement: the element index.
enum class GuardSubject : uint8_t
{
    None,         ///< Nothing.
    GuardedIndex, ///< Its guarded index operand: checkTable's.
};

/// Where a guard-page guard's index comes from under SpectreGuard::Enabled, the select that keeps a
/// misspeculated access within the guard.
enum class IndexSelect : uint8_t
{
    None, ///< No select of an index: not a guard-page guard, or unguardedAddress, which compares nothing.
    Own,  ///< Its own compare and select: checkMemoryIndex.
    /// A dominating guard's selected index, of the same memory and index (DominatingGuardOperand), compared
    /// and selected there: clampAddress.
    Dominating,
};

/// Whether a guard's pointer needs a select under SpectreGuard::Enabled: what keeps an access that runs
/// ahead of a mispredicted trap branch from reaching memory the guest may not read.
enum class PointerClamp : uint8_t
{
    /// It does: its own select, its dominating guard's (clampAddress), or its root check's, which
    /// guardAddress keeps (0 stays 0), and so needs none where that root needs none (needsNoSelect()).
    Selected,
    /// It does not: every address it can form lies within its memory's declared minimum (inBoundsAddress).
    WithinMinimum,
    /// It does not: every address it can form, a 32-bit index plus an offset and size within the guard, lies
    /// within the layout's reservation and guard, which hold nothing but the memory and inaccessible pages
    /// (unguardedAddress; checkMemoryContained, which still compares and traps). The verifier holds such a
    /// guard to what a layout can contain, as it holds a guard-page guard (checkFaultingGuard()).
    WithinReservation,
};

/// The operand of an IndexSelect::Dominating guard that names the dominating guard whose index it takes.
inline constexpr auto DominatingGuardOperand = uint8_t { 2 };

/// One guarding operation's lowering contract.
struct GuardRow
{
    Operation operation;  ///< The operation.
    uint8_t indexOperand; ///< Which of its operands the guarded index is.
    GuardBound bound;     ///< What the index is compared against.
    EndOverflow overflow; ///< Whether its end can overflow.
    GuardSubject subject; ///< What its trap names.
    /// The root guard the uses of its pointer name in GuardedUseTable: itself, or the check it stands in for.
    Operation serves;
    /// Which of its operands is its `memory` immediate's base (memory 0's context value, or memoryBase of
    /// it), which the verifier holds it to; NoBaseOperand when it takes none.
    uint8_t baseOperand;
    /// Whether an access through its pointer may fault: MayFault for the guard-page guards, whose offset +
    /// size the layout's guard holds rather than a compare.
    FaultMode faultMode = FaultMode::CannotFault;
    /// Where its index's select is, for a guard-page guard.
    IndexSelect select = IndexSelect::None;
    /// Whether its pointer needs a select under SpectreGuard::Enabled.
    PointerClamp clamp = PointerClamp::Selected;
};

/// Whether @p row's pointer needs no select under SpectreGuard::Enabled: its clamp is WithinMinimum or
/// WithinReservation, so its lowering selects nothing, and a guardAddress of it keeps nothing.
/// @param row The guard's row.
/// @return Whether it needs none.
[[nodiscard]] constexpr bool needsNoSelect(GuardRow const& row) noexcept
{
    return row.clamp != PointerClamp::Selected;
}

/// GuardRow::baseOperand of a guard that takes no memory base.
inline constexpr auto NoBaseOperand = uint8_t { 0xFF };

/// GuardRow::indexOperand of a guard that has no index operand: inBoundsAddress, whose index was a constant.
inline constexpr auto NoIndexOperand = uint8_t { 0xFF };

/// Every operation that returns a guarded Pointer, with its contract. Under SpectreGuard::Enabled each
/// selects 0 exactly where it traps (or, for guardAddress, where its operand is 0; clampAddress takes its
/// dominating check's selected index; inBoundsAddress and unguardedAddress trap nowhere and select nothing).
inline constexpr auto GuardTable = std::to_array<GuardRow>({
    { .operation = Operation::CheckMemory,
      .indexOperand = 0,
      .bound = GuardBound::MemoryBytes,
      .overflow = EndOverflow::Traps,
      .subject = GuardSubject::None,
      .serves = Operation::CheckMemory,
      .baseOperand = 1 },
    { .operation = Operation::GuardAddress,
      .indexOperand = 0,
      .bound = GuardBound::None,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::None,
      .serves = Operation::CheckMemory,
      .baseOperand = NoBaseOperand },
    { .operation = Operation::InBoundsAddress,
      .indexOperand = NoIndexOperand,
      .bound = GuardBound::MemoryMinimum,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::None,
      .serves = Operation::CheckMemory,
      .baseOperand = 0,
      .clamp = PointerClamp::WithinMinimum },
    { .operation = Operation::CheckMemoryIndex,
      .indexOperand = 0,
      .bound = GuardBound::MemoryBytes,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::None,
      .serves = Operation::CheckMemory,
      .baseOperand = 1,
      .faultMode = FaultMode::MayFault,
      .select = IndexSelect::Own },
    { .operation = Operation::ClampAddress,
      .indexOperand = 0,
      .bound = GuardBound::None,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::None,
      .serves = Operation::CheckMemory,
      .baseOperand = 1,
      .faultMode = FaultMode::MayFault,
      .select = IndexSelect::Dominating },
    { .operation = Operation::UnguardedAddress,
      .indexOperand = 0,
      .bound = GuardBound::Reservation,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::None,
      .serves = Operation::CheckMemory,
      .baseOperand = 1,
      .faultMode = FaultMode::MayFault,
      .clamp = PointerClamp::WithinReservation },
    // checkMemory's compare and trap without its select (runtime::BoundsStrategy::Contained): the layout's
    // reservation and guard contain every address it can form, an i32 index plus an offset and size within
    // the guard. It is checked whole, so its access never faults.
    { .operation = Operation::CheckMemoryContained,
      .indexOperand = 0,
      .bound = GuardBound::MemoryBytes,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::None,
      .serves = Operation::CheckMemory,
      .baseOperand = 1,
      .clamp = PointerClamp::WithinReservation },
    { .operation = Operation::CheckTable,
      .indexOperand = 0,
      .bound = GuardBound::TableSize,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::GuardedIndex,
      .serves = Operation::CheckTable,
      .baseOperand = NoBaseOperand },
    // call_indirect's: the row a table slot holds, formed within the store's dispatch rows where the slot was
    // made (Store::slotOf(), storeTableElement's clamp), so it compares nothing but null, which traps naming
    // its index operand, the slot's; the slot's own pointer is checkTable's, clamped.
    { .operation = Operation::LoadTableRow,
      .indexOperand = 1,
      .bound = GuardBound::StoredRow,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::GuardedIndex,
      .serves = Operation::CheckFunctionReference,
      .baseOperand = NoBaseOperand },
    // call_ref's, the root of every dispatch row's use: it traps on a null reference, never on its address,
    // which the store issued and so lies below its dispatch rows; its select clamps the row all the same (P5b
    // Decision D8).
    { .operation = Operation::CheckFunctionReference,
      .indexOperand = 0,
      .bound = GuardBound::DispatchCapacity,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::None,
      .serves = Operation::CheckFunctionReference,
      .baseOperand = NoBaseOperand },
    // An array element's (P20b, D12): the index against the array's length, its pointer the heap base plus
    // the clamped index times the element's width, which the element's loadField and storeField take with the
    // array. Its uses are held by the heap-address rules (HeapAddresses.hpp), not by GuardedUseTable: a
    // field's access takes heapBase's pointer as well.
    { .operation = Operation::CheckArrayIndex,
      .indexOperand = 2,
      .bound = GuardBound::ArrayLength,
      .overflow = EndOverflow::Impossible,
      .subject = GuardSubject::None,
      .serves = Operation::CheckArrayIndex,
      .baseOperand = NoBaseOperand },
});

/// Which operands a bounds strategy's guard takes.
enum class StrategyOperands : uint8_t
{
    IndexBaseBound, ///< The index, the memory's base and its bound: a guard that compares.
    IndexBase,      ///< The index and the base: a guard that compares nothing.
};

/// What bounds-check elimination does with a bounds strategy's guard (P5's rules (a) and (b)).
enum class StrategyElimination : uint8_t
{
    CoveredBytes, ///< Rule (a); rule (b) by the bytes a dominating checkMemory covered.
    ProvedIndex,  ///< Rule (a); rule (b) by a dominating checkMemoryIndex of the same index.
    MinimumOnly,  ///< Rule (a) only: it compares nothing a dominator could prove.
};

/// One bounds strategy (runtime::BoundsStrategy) as the compiler emits it: the guard translation emits for an
/// access of it, its operands, and what bounds-check elimination does with it.
struct StrategyGuardRow
{
    runtime::BoundsStrategy strategy; ///< The strategy; equal to the row's index.
    Operation operation;              ///< The guard translation emits.
    StrategyOperands operands;        ///< Its operands.
    StrategyElimination elimination;  ///< What bounds-check elimination does with it.
};

/// Every bounds strategy's guard, at its enumerator's index.
inline constexpr auto StrategyGuardTable = std::to_array<StrategyGuardRow>({
    { .strategy = runtime::BoundsStrategy::Explicit,
      .operation = Operation::CheckMemory,
      .operands = StrategyOperands::IndexBaseBound,
      .elimination = StrategyElimination::CoveredBytes },
    { .strategy = runtime::BoundsStrategy::IndexOnly,
      .operation = Operation::CheckMemoryIndex,
      .operands = StrategyOperands::IndexBaseBound,
      .elimination = StrategyElimination::ProvedIndex },
    { .strategy = runtime::BoundsStrategy::Elided,
      .operation = Operation::UnguardedAddress,
      .operands = StrategyOperands::IndexBase,
      .elimination = StrategyElimination::MinimumOnly },
    { .strategy = runtime::BoundsStrategy::Contained,
      .operation = Operation::CheckMemoryContained,
      .operands = StrategyOperands::IndexBaseBound,
      .elimination = StrategyElimination::CoveredBytes },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: StrategyGuardTable)
            if (std::to_underlying(row.strategy) != index++)
                return false;
        return index == std::size_t { std::to_underlying(runtime::LastBoundsStrategy) } + 1;
    }(),
    "StrategyGuardTable holds one row per BoundsStrategy, at its enumerator's index");

/// The guard of @p strategy.
/// @param strategy The strategy.
/// @return Its StrategyGuardTable row.
[[nodiscard]] constexpr StrategyGuardRow const& strategyGuardRowOf(runtime::BoundsStrategy strategy) noexcept
{
    return StrategyGuardTable[std::to_underlying(strategy)];
}

/// The row of the strategy whose guard @p operation is; none when it is no strategy's.
[[nodiscard]] constexpr std::optional<StrategyGuardRow> strategyGuardRowOf(Operation operation) noexcept
{
    for (auto const& row: StrategyGuardTable)
        if (row.operation == operation)
            return row;
    return std::nullopt;
}

namespace detail
{
    /// A RowsByOperation entry of an operation that has no row.
    inline constexpr auto NoRowOfOperation = uint8_t { 0xFF };

    /// Each operation's first row in @p Table, by the operation's index, NoRowOfOperation where it has none:
    /// what the lookups by operation read, made at build time rather than searched for each instruction.
    template <auto const& Table>
    inline constexpr auto RowsByOperation = [] {
        static_assert(Table.size() < NoRowOfOperation, "a row's index fits a byte");
        auto rows = std::array<uint8_t, OperationCount> {};
        rows.fill(NoRowOfOperation);
        for (auto const index: std::views::iota(std::size_t { 0 }, Table.size()))
            if (auto& row = rows[std::to_underlying(Table[index].operation)]; row == NoRowOfOperation)
                row = static_cast<uint8_t>(index);
        return rows;
    }();
} // namespace detail

/// The row of @p operation in GuardTable; none when it guards nothing.
[[nodiscard]] constexpr std::optional<GuardRow> guardRowOf(Operation operation) noexcept
{
    auto const row = detail::RowsByOperation<GuardTable>[std::to_underlying(operation)];
    if (row == detail::NoRowOfOperation)
        return std::nullopt;
    return GuardTable[row];
}

static_assert(
    [] {
        for (auto const& row: OperationTable)
        {
            auto const isGuard =
                row.result == ResultRule::Pointer
                && (row.effect == Effect::MayTrap || row.operation == Operation::GuardAddress
                    || row.operation == Operation::InBoundsAddress || row.operation == Operation::ClampAddress
                    || strategyGuardRowOf(row.operation).has_value());
            if (isGuard != guardRowOf(row.operation).has_value())
                return false;
        }
        return true;
    }(),
    "every operation that returns a guarded Pointer has a GuardTable row, and only those");

static_assert(
    [] {
        for (auto const& row: GuardTable)
        {
            auto const served = guardRowOf(row.serves);
            if (!served || served->serves != row.serves || served->operation == Operation::GuardAddress)
                return false;
        }
        return true;
    }(),
    "every guard serves a root guard that serves itself");

/// The root guard the uses of @p operation's pointer name in GuardedUseTable (GuardRow::serves); itself
/// when it is no guard.
[[nodiscard]] constexpr Operation rootGuardOf(Operation operation) noexcept
{
    auto const row = guardRowOf(operation);
    return row ? row->serves : operation;
}

/// Which immediate of a use must name what its guard named.
enum class GuardScope : uint8_t
{
    None,   ///< None: a dispatch row belongs to the store, not to a table or memory.
    Memory, ///< The `memory` immediate: an access of memory m takes an address checkMemory of m guarded.
    Table,  ///< The `table` immediate: an element of table t comes from checkTable of t.
};

/// Whether a use may take a pointer whose guard relies on the guard pages (GuardRow::faultMode).
enum class FaultingRoot : uint8_t
{
    Refused, ///< Never: guardAddress, whose 0 + offset would be a guest-chosen absolute address, and every
             ///< table or dispatch use, whose guards are no memory's.
    /// A load or store, plain or atomic: the access is the check, and faults in the guard past the end (an
    /// atomic one's alignment checked first, so that it never straddles it).
    Admitted,
};

/// How far past its guarded address a use reaches.
enum class UseExtent : uint8_t
{
    Element, ///< The element or row its guard chose, at the guard's own address: no offset on the way.
    Size,    ///< Its `size` immediate's bytes past the address: a load's or store's width.
    Offset,  ///< Its `offset` immediate past the address: guardAddress, which moves it.
};

/// One use of a guarded pointer: where the pointer is, the guard at the root of its guardAddress chain,
/// and what the use must agree on with that guard.
struct GuardedUseRow
{
    Operation operation; ///< The operation that uses a pointer.
    uint8_t operand;     ///< Which of its operands the pointer is.
    Operation guard;     ///< The guard its pointer must come from, through guardAddress only.
    GuardScope scope;    ///< Which immediate must equal the guard's.
    UseExtent extent;    ///< How far past the address it reaches, which the guard must cover.
    /// Whether its pointer may come from a guard-page guard.
    FaultingRoot faultingRoot = FaultingRoot::Refused;
};

/// Every use of a guarded pointer: what the verifier checks (VerifierErrorCode::UnguardedAddress). A
/// pointer must come from its row's guard, directly or through guardAddress; a memory use must name the
/// guard's memory, and the offsets of its guardAddress chain plus its own extent must stay within the
/// `size` bytes checkMemory covered, summed in 64 bits with an overflow refused. So no pass or translation
/// feeds an access an address that skipped its select, belongs to another memory, or reaches past what was
/// checked.
inline constexpr auto GuardedUseTable = std::to_array<GuardedUseRow>({
    { .operation = Operation::GuardAddress,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::None,
      .extent = UseExtent::Offset },
    { .operation = Operation::Load,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
    { .operation = Operation::Store,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
    { .operation = Operation::AtomicLoad,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
    { .operation = Operation::AtomicStore,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
    { .operation = Operation::AtomicReadModifyWrite,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
    { .operation = Operation::AtomicCompareExchange,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
    { .operation = Operation::LoadTableElement,
      .operand = 0,
      .guard = Operation::CheckTable,
      .scope = GuardScope::Table,
      .extent = UseExtent::Element },
    { .operation = Operation::StoreTableElement,
      .operand = 0,
      .guard = Operation::CheckTable,
      .scope = GuardScope::Table,
      .extent = UseExtent::Element },
    { .operation = Operation::LoadTableRow,
      .operand = 0,
      .guard = Operation::CheckTable,
      .scope = GuardScope::Table,
      .extent = UseExtent::Element },
    { .operation = Operation::LoadDispatchType,
      .operand = 0,
      .guard = Operation::CheckFunctionReference,
      .scope = GuardScope::None,
      .extent = UseExtent::Element },
    { .operation = Operation::CallIndirect,
      .operand = 0,
      .guard = Operation::CheckFunctionReference,
      .scope = GuardScope::None,
      .extent = UseExtent::Element },
    { .operation = Operation::CallReference,
      .operand = 0,
      .guard = Operation::CheckFunctionReference,
      .scope = GuardScope::None,
      .extent = UseExtent::Element },
    { .operation = Operation::ReturnCallIndirect,
      .operand = 0,
      .guard = Operation::CheckFunctionReference,
      .scope = GuardScope::None,
      .extent = UseExtent::Element },
    { .operation = Operation::ReturnCallReference,
      .operand = 0,
      .guard = Operation::CheckFunctionReference,
      .scope = GuardScope::None,
      .extent = UseExtent::Element },
    { .operation = Operation::LoadVector,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
    { .operation = Operation::LoadLane,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
    { .operation = Operation::StoreLane,
      .operand = 0,
      .guard = Operation::CheckMemory,
      .scope = GuardScope::Memory,
      .extent = UseExtent::Size,
      .faultingRoot = FaultingRoot::Admitted },
});

/// The row of @p operation in GuardedUseTable; none when it uses no guarded pointer.
[[nodiscard]] constexpr std::optional<GuardedUseRow> guardedUseOf(Operation operation) noexcept
{
    auto const row = detail::RowsByOperation<GuardedUseTable>[std::to_underlying(operation)];
    if (row == detail::NoRowOfOperation)
        return std::nullopt;
    return GuardedUseTable[row];
}

static_assert(
    [] {
        for (auto const& row: GuardedUseTable)
            if (!guardRowOf(row.guard).has_value() || row.guard == Operation::GuardAddress)
                return false;
        return true;
    }(),
    "every guard GuardedUseTable names is a root guard of GuardTable: guardAddress is a link of a chain");

static_assert(
    [] {
        for (auto const& row: OperationTable)
        {
            auto const takesPointer = row.operands == OperandSignature::Pointer
                                      || row.operands == OperandSignature::Store
                                      || row.operands == OperandSignature::StoreReference
                                      || row.operands == OperandSignature::PointerVariadic;
            if (takesPointer && !guardedUseOf(row.operation).has_value())
                return false;
        }
        return true;
    }(),
    "every operation that takes a Pointer operand has a GuardedUseTable row");

/// The index a guard reads from an operand of @p type holding @p bits: an I32's low 32 bits,
/// zero-extended; an I64's 64.
[[nodiscard]] constexpr uint64_t guardedIndexOf(Type type, uint64_t bits) noexcept
{
    return type == Type::I32 ? bits & std::numeric_limits<uint32_t>::max() : bits;
}

/// What checkMemory computes: the offset into the memory its guarded address points at; none where it
/// traps, which is where its select leaves 0.
/// @param indexType The index operand's type: I32 for a 32-bit memory, I64 for a 64-bit one.
/// @param indexBits The index register's bits; an I32's high half is ignored.
/// @param offset The access's static offset.
/// @param size The access's width in bytes.
/// @param bound The memory's size in bytes.
/// @return index + offset when index + offset + size, computed without wrapping, is at most bound.
[[nodiscard]] constexpr std::optional<uint64_t> guardMemoryAccess(
    Type indexType, uint64_t indexBits, uint64_t offset, uint64_t size, uint64_t bound) noexcept
{
    auto const index = guardedIndexOf(indexType, indexBits);
    auto const effective = index + offset;
    auto const end = effective + size;
    if (effective < index || end < effective || end > bound)
        return std::nullopt;
    return effective;
}

/// What checkMemoryIndex computes, and what clampAddress selects: the offset into the memory its address
/// points at; none where the index is past the end, where it traps and its select leaves 0. The offset and
/// the size are not compared: they lie within the layout's guard, where an access past the end faults.
/// @param indexBits The index register's bits: an I32 (guard pages serve 32-bit memories only), its high
///                  half ignored.
/// @param offset The access's static offset.
/// @param bound The memory's size in bytes.
/// @return index + offset when the index is below bound.
[[nodiscard]] constexpr std::optional<uint64_t> guardMemoryIndex(uint64_t indexBits,
                                                                 uint64_t offset,
                                                                 uint64_t bound) noexcept
{
    auto const index = guardedIndexOf(Type::I32, indexBits);
    if (index >= bound)
        return std::nullopt;
    return index + offset;
}

/// What checkTable computes: the element its guarded address points at; none where it traps, which is
/// where its select leaves 0.
/// @param indexType The index operand's type: I32 for a 32-bit table, I64 for a 64-bit one.
/// @param indexBits The index register's bits; an I32's high half is ignored.
/// @param size The table's size.
/// @return The index when it is below size.
[[nodiscard]] constexpr std::optional<uint64_t> guardTableIndex(Type indexType,
                                                                uint64_t indexBits,
                                                                uint64_t size) noexcept
{
    auto const index = guardedIndexOf(indexType, indexBits);
    if (index >= size)
        return std::nullopt;
    return index;
}

/// What checkFunctionReference computes of a non-null reference under SpectreGuard::Enabled, and the row
/// storeTableElement writes beside a function's word: the function address whose row its guarded address
/// points at; none at or past the capacity, which only a misspeculated path forms, where its select leaves 0.
/// @param reference The non-null Ref's word: its address is bits 32 to 63.
/// @param capacity The capacity of the store's dispatch rows.
/// @return The address when it is below capacity.
[[nodiscard]] constexpr std::optional<uint64_t> guardFunctionAddress(uint64_t reference,
                                                                     uint64_t capacity) noexcept
{
    auto const address = reference >> RefWordAddressShift;
    if (address >= capacity)
        return std::nullopt;
    return address;
}

/// A memory's declared minimum in bytes: @p pages pages of 2^@p pageSizeLog2 bytes, saturated at 2^64 - 1
/// (a memory64 of 2^48 64 KiB pages would be 2^64 bytes, which no memory reaches). What inBoundsAddress is
/// held to: every size the memory can have reaches it.
[[nodiscard]] constexpr uint64_t minimumBytesOf(uint64_t pages, uint8_t pageSizeLog2) noexcept
{
    if (pageSizeLog2 >= 64 || pages > (std::numeric_limits<uint64_t>::max() >> pageSizeLog2))
        return std::numeric_limits<uint64_t>::max();
    return pages << pageSizeLog2;
}

/// Whether bytes [@p offset, @p offset + @p size) lie within the first @p bytes, computed without wrapping:
/// what the verifier holds an inBoundsAddress to, against its memory's minimum.
[[nodiscard]] constexpr bool liesWithin(uint64_t offset, uint64_t size, uint64_t bytes) noexcept
{
    return offset <= bytes && size <= bytes - offset;
}

/// How far a dominated access lies past the address a dominating check of the same memory and index returned,
/// when the bytes it reaches lie within those the dominating check covered: offset' >= offset and
/// offset' + width' <= offset + width, computed without wrapping. guardAddress moves an address forward only,
/// so an access that starts before the dominating one is not covered, even inside the bytes its check proved.
/// @param checkedOffset The dominating check's static offset.
/// @param checkedWidth Its width.
/// @param accessOffset The dominated check's static offset.
/// @param accessWidth Its width.
/// @return accessOffset - checkedOffset; none when not covered.
[[nodiscard]] constexpr std::optional<uint64_t> guardCovers(uint64_t checkedOffset,
                                                            uint64_t checkedWidth,
                                                            uint64_t accessOffset,
                                                            uint64_t accessWidth) noexcept
{
    if (accessOffset < checkedOffset)
        return std::nullopt;
    auto const delta = accessOffset - checkedOffset;
    if (!liesWithin(delta, accessWidth, checkedWidth))
        return std::nullopt;
    return delta;
}

/// What a checkMemory's Spectre clamp replaces under misspeculation, so that code running ahead of its
/// mispredicted trap branch never reads through an address the guest chose.
enum class MemoryClamp : uint8_t
{
    Pointer, ///< The effective pointer, by 0: an access through it reads the null page, which faults.
    /// index + offset, by 0: the access lands at the memory's base, and its size lies within the memory's
    /// declared minimum, so it reads the guest's own memory. The pointer is then base + (index + offset),
    /// which an access folds into its address, and the compare is against bound - size, which the minimum
    /// keeps from wrapping (bound >= minimum >= offset + size).
    Index,
};

/// Where a MemoryClamp may be taken.
enum class ClampReach : uint8_t
{
    /// Where the access's offset + size lie within the memory's declared minimum (liesWithin()), which every
    /// size the memory can have reaches: memories never shrink, and an import's minimum bounds the memory
    /// bound to it.
    WithinMinimum,
    Anywhere, ///< Every access.
};

/// One way a checkMemory may clamp, and where.
struct MemoryClampRow
{
    MemoryClamp clamp; ///< The clamp.
    ClampReach reach;  ///< Where it may be taken.
};

/// The clamps a checkMemory may take, the first whose reach holds taken: the index wherever the minimum
/// contains the clamped access (one register fewer and no address of its own), the pointer elsewhere.
inline constexpr auto MemoryClampTable = std::to_array<MemoryClampRow>({
    { .clamp = MemoryClamp::Index, .reach = ClampReach::WithinMinimum },
    { .clamp = MemoryClamp::Pointer, .reach = ClampReach::Anywhere },
});

/// The clamp of a checkMemory of @p offset and @p size: MemoryClampTable's first row whose reach holds.
/// @param minimumBytes The memory's declared minimum in bytes (minimumBytesOf()); none where unknown, which
///                     no WithinMinimum row is taken for.
[[nodiscard]] constexpr MemoryClamp memoryClampOf(uint64_t offset,
                                                  uint64_t size,
                                                  std::optional<uint64_t> minimumBytes) noexcept
{
    auto const reaches = [&](ClampReach reach) {
        switch (reach)
        {
            case ClampReach::WithinMinimum:
                return minimumBytes.has_value() && liesWithin(offset, size, *minimumBytes);
            case ClampReach::Anywhere: return true;
        }
        return false; // uncovered(clamp-reach-without-case)
    };
    static_assert(MemoryClampTable.back().reach == ClampReach::Anywhere,
                  "MemoryClampTable's last row is taken wherever no other row is");
    return std::ranges::find_if(MemoryClampTable,
                                [&](MemoryClampRow const& row) { return reaches(row.reach); })
        ->clamp;
}

/// Whether an operation may grow or move a memory: what ends the proof a dominating check gives.
enum class MemoryMotion : uint8_t
{
    None,    ///< Never: no guest or host code runs, no memory changes.
    MayMove, ///< May: it runs code that may grow any memory, and a grow may move it (its base changes).
};

/// One operation whose MemoryMotion its effect does not give.
struct MemoryMotionRow
{
    Operation operation; ///< The operation.
    MemoryMotion motion; ///< Whether it may grow or move a memory.
};

/// The operations whose MemoryMotion is not their effect's. Every Call operation (a call, an import, a stub:
/// memory.grow is one) and every Poll one (a poll's slow path may run the store's observer, host code) may
/// move a memory; of those, storeContext only writes a field of the execution state, trapCountdown writes
/// nothing, and enterFrame and leaveFrame only charge and release the frame's depth and stack values (a
/// failed charge traps; neither runs code), reserveObject and reserveArray only advance the GC heap's
/// bump pointer and the countdown, or leave both, and run no code either, and copyArrayInline's stub only
/// moves GC heap bytes (P20b). The one column that says
/// which Poll operations run no code: store forwarding reads it too (such an operation also leaves guest
/// memory alone).
inline constexpr auto MemoryMotionTable = std::to_array<MemoryMotionRow>({
    { .operation = Operation::StoreContext, .motion = MemoryMotion::None },
    { .operation = Operation::TrapCountdown, .motion = MemoryMotion::None },
    { .operation = Operation::EnterFrame, .motion = MemoryMotion::None },
    { .operation = Operation::LeaveFrame, .motion = MemoryMotion::None },
    { .operation = Operation::ReserveObject, .motion = MemoryMotion::None },
    { .operation = Operation::ReserveArray, .motion = MemoryMotion::None },
    { .operation = Operation::CopyArrayInline, .motion = MemoryMotion::None },
});

static_assert(isInOperationOrder(MemoryMotionTable, &MemoryMotionRow::operation),
              "MemoryMotionTable must name each operation once, in Operation order");

/// Whether @p operation may grow or move a memory.
[[nodiscard]] constexpr MemoryMotion memoryMotionOf(Operation operation) noexcept
{
    for (auto const& row: MemoryMotionTable)
        if (row.operation == operation)
            return row.motion;
    switch (effectOf(operation))
    {
        case Effect::Call:
        case Effect::Atomic: // another agent's grow becomes visible at a synchronizing operation (D4)
        case Effect::Poll: return MemoryMotion::MayMove;
        default: return MemoryMotion::None;
    }
}

/// Whether a memory64 access's static part alone overflows: offset + size past 2^64 - 1, which no index
/// fits. Translation makes such an access an unconditional trap after its index is evaluated, never a
/// checkMemory, so a checkMemory's offset + size never wraps by itself.
/// @param offset The access's static offset.
/// @param size Its width in bytes.
[[nodiscard]] constexpr bool staticEndOverflows(uint64_t offset, uint64_t size) noexcept
{
    return offset > std::numeric_limits<uint64_t>::max() - size;
}

} // namespace isoline::compiler::intermediate
