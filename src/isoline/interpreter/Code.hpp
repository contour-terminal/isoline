// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <memory_resource>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/BodyUnits.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/LoweringAllocator.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/ModuleCode.hpp>

namespace isoline::interpreter
{

/// One cell of a frame: every value takes one slot, or two (a v128, a reference; see SlotClass).
using Slot = uint64_t;

/// One cell of lowered code: an operation's header word, two 32-bit slot operands, or an immediate.
using Word = uint64_t;

/// The layout of what follows an operation's header word in the code: which operands it reads and
/// writes, and its immediates. Listings and the lowering tables group operations by it.
enum class OperationForm : uint8_t
{
    Nullary,         ///< Nothing.
    Unary,           ///< A destination slot and one source slot.
    Binary,          ///< A destination slot and two source slots.
    BinaryImmediate, ///< A destination slot, one source slot and an immediate, the folded constant operand.
    Move,            ///< A destination and its source: a slot, a run of slots, or an immediate.
    Load,            ///< A destination slot, an address slot and the memory argument.
    Store,           ///< An address slot, a value slot and the memory argument.
    LoadAdded,       ///< A Load whose address is the 32-bit sum of two slots, the i32.add before it fused:
                     ///< a destination slot, the two addends' slots and the memory argument.
    MultiplyAdded,   ///< A mul fused with the add of its product right after it (MultiplyAddTable): a
                     ///< destination slot, the two factors' slots and the addend's.
    Branch,      ///< Its condition's slots, if any, and immediates, the last of them the target code offset.
    BranchMove,  ///< A condition slot, the destination and source slots of the values it moves when it
                 ///< branches, and the target code offset with the values' slot count (BranchTargetMask).
    BranchTable, ///< An index slot, the values' run, and one fixed-size record per label.
    Call,        ///< The callee and the base slot of its arguments, which becomes its frame.
    Bulk,        ///< The operand slots of a bulk memory or table operation and its indices.
    Special,     ///< A layout of its own, which the operation documents.
};

/// The operations a dispatch executes alike: which tail-call handler file holds their handlers, and whether
/// the switch dispatch runs them inline or out of line (OperationFamilyTable).
enum class OperationFamily : uint8_t
{
    Control,       ///< Moves (a scalar global's too), constants, branches, calls and leaving the function.
    Numeric,       ///< The numeric operations and their immediate twins.
    Variable,      ///< The instance's state reached through the store: wide globals, memories other than
                   ///< memory 0, tables, segments, references to its functions and types, and the bulk
                   ///< operations.
    Memory,        ///< Linear memory access.
    Simd,          ///< The vector operations.
    Exceptions,    ///< Throwing and catching.
    Atomics,       ///< The threads instructions: atomic accesses, wait, notify and fence.
    InlineAtomics, ///< The atomic accesses of the common case, each with its checks (InlineAtomicTable).
    Memory64,      ///< Linear memory access of a memory of i64 addresses: Memory's twins, rare in practice.
    Aggregates,    ///< The GC instructions: structs, arrays, i31 and ref.eq, objects reached through the heap
                   ///< window (Context::heap), allocations through the store.
    Debug,         ///< The debug stop, which only debug code holds (runtime::DebugCode).
};

/// The last OperationFamily enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastOperationFamily = OperationFamily::Debug;

/// Where a dispatch that runs every operation in one function, the switch loop or the threaded one, runs the
/// operations of a family.
enum class SwitchPlacement : uint8_t
{
    Inline,    ///< In its loop: the hot operations.
    OutOfLine, ///< In another translation unit, which the loop calls: the cold ones, kept out of the loop's
               ///< frame and code.
};

/// What the dispatches know about one OperationFamily.
struct OperationFamilyRow
{
    OperationFamily family;     ///< The family; equal to the row's index in OperationFamilyTable.
    std::string_view name;      ///< Its name, as the tail-call handler files' names spell it.
    SwitchPlacement inSwitch;   ///< Where the switch dispatch runs its operations.
    SwitchPlacement inThreaded; ///< Where the threaded dispatch runs them.
};

/// Every OperationFamily, in enumerator order.
///
/// Two families the two dispatches place apart. The inline atomics: inside the switch loop their cases cost
/// the guests without one, as Clang keeps fewer of the loop's registers (shootout-heapsort 2.1 % more
/// instructions, micro-loop 1.8 %, #237); outside it, an atomic access pays some 26 instructions for the
/// call. The memory64 accesses: MSVC, the compiler of the builds that ship the switch loop, pays for them in
/// it on every guest (6.3 % of the instructions on average, micro-loop 18 %), Clang 0.4 %. The threaded
/// dispatch loses 4.7 % on average without the inline atomics, and keeps both.
inline constexpr auto OperationFamilyTable = std::to_array<OperationFamilyRow>({
    { .family = OperationFamily::Control,
      .name = "Control",
      .inSwitch = SwitchPlacement::Inline,
      .inThreaded = SwitchPlacement::Inline },
    { .family = OperationFamily::Numeric,
      .name = "Numeric",
      .inSwitch = SwitchPlacement::Inline,
      .inThreaded = SwitchPlacement::Inline },
    { .family = OperationFamily::Variable,
      .name = "Variable",
      .inSwitch = SwitchPlacement::OutOfLine,
      .inThreaded = SwitchPlacement::OutOfLine },
    { .family = OperationFamily::Memory,
      .name = "Memory",
      .inSwitch = SwitchPlacement::Inline,
      .inThreaded = SwitchPlacement::Inline },
    { .family = OperationFamily::Simd,
      .name = "Simd",
      .inSwitch = SwitchPlacement::OutOfLine,
      .inThreaded = SwitchPlacement::OutOfLine },
    { .family = OperationFamily::Exceptions,
      .name = "Exceptions",
      .inSwitch = SwitchPlacement::OutOfLine,
      .inThreaded = SwitchPlacement::OutOfLine },
    { .family = OperationFamily::Atomics,
      .name = "Atomics",
      .inSwitch = SwitchPlacement::OutOfLine,
      .inThreaded = SwitchPlacement::OutOfLine },
    { .family = OperationFamily::InlineAtomics,
      .name = "InlineAtomics",
      .inSwitch = SwitchPlacement::OutOfLine,
      .inThreaded = SwitchPlacement::Inline },
    { .family = OperationFamily::Memory64,
      .name = "Memory64",
      .inSwitch = SwitchPlacement::OutOfLine,
      .inThreaded = SwitchPlacement::Inline },
    { .family = OperationFamily::Aggregates,
      .name = "Aggregates",
      .inSwitch = SwitchPlacement::OutOfLine,
      .inThreaded = SwitchPlacement::OutOfLine },
    // In the loops of debug code alone (runSwitchDebug(), runThreadedDebug()): production's hold no code for
    // it.
    { .family = OperationFamily::Debug,
      .name = "Debug",
      .inSwitch = SwitchPlacement::Inline,
      .inThreaded = SwitchPlacement::Inline },
});

/// Every operation lowered code holds, one enumerator per row of Operations.def, in its order.
///
/// The base type is the smallest that holds every row (more than 256 since the fused branches and their
/// loop twins); an enumerator that outgrows it is a build error, and the row that adds it widens it.
enum class OperationId : uint16_t
{
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) Name,
#include <isoline/interpreter/Operations.def>
#undef ISOLINE_INTERPRETER_OPERATION
};

/// The code words that @p slots slot operands and @p immediates immediates take after a header word:
/// the slot operands two to a word, then one word per immediate.
/// @param slots The number of 32-bit slot operands.
/// @param immediates The number of 64-bit immediates.
/// @return The header word plus the operand words.
[[nodiscard]] constexpr uint32_t operationWords(uint32_t slots, uint32_t immediates) noexcept
{
    return 1 + ((slots + 1) / 2) + immediates;
}

/// How an operation's handler writes its result, as lowering may use it: whether a local.set or local.tee
/// right after the operation may take the result straight into the local's slot.
enum class ResultWrite : uint8_t
{
    Unforwardable, ///< No one-slot result written after every operand is read: none, a wider one, or one
                   ///< written while an operand is still read.
    AfterOperands, ///< One one-slot result, written after the handler has read every operand.
};

/// What names the function a call operation calls (CallTable).
enum class CalleeKind : uint8_t
{
    Internal,  ///< A function of the caller's own module, by its code index: no look-up through the store.
    Import,    ///< An imported function, by its function index, through the running instance and the store.
    Table,     ///< A table element, by the index on the operand stack (call_indirect).
    Reference, ///< A function reference on the operand stack (call_ref).
};

/// What a call operation does with its caller's frame.
enum class CallMode : uint8_t
{
    Call, ///< Keeps it: the caller goes on after the callee returns.
    Tail, ///< Replaces it with the callee's (return_call and its twins).
};

/// What the operation table knows about one operation.
struct OperationRow
{
    OperationId id;        ///< The operation; equal to the row's index in OperationTable.
    std::string_view name; ///< The enumerator's own name.
    std::string_view text; ///< Its name in listings.
    OperationForm form;    ///< The layout of its operands.
    uint32_t slots;        ///< Its 32-bit slot operands, destination first, two to a code word.
    uint32_t immediates;   ///< Its 64-bit immediates, one code word each, after the slot operands.
    uint32_t words; ///< Its fixed size in code words, header included; a br_table adds its labels' records.
    OperationFamily family; ///< The operations it is executed with.
    ResultWrite result;     ///< Whether lowering may aim its result at a local (resultOf()).
};

/// Every operation, one row per OperationId enumerator, in enumerator order.
inline constexpr auto OperationTable = std::to_array<OperationRow>({
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
    { .id = OperationId::Name,                                                             \
      .name = #Name,                                                                       \
      .text = (Text),                                                                      \
      .form = OperationForm::Form,                                                         \
      .slots = (Slots),                                                                    \
      .immediates = (Immediates),                                                          \
      .words = operationWords((Slots), (Immediates)),                                      \
      .family = OperationFamily::Family,                                                   \
      .result = ResultWrite::Result },
#include <isoline/interpreter/Operations.def>
#undef ISOLINE_INTERPRETER_OPERATION
});

/// The number of operations in OperationTable.
inline constexpr auto OperationCount = OperationTable.size();

/// The last OperationId enumerator: Operations.def's last row, which generates both.
inline constexpr auto LastOperationId = static_cast<OperationId>(OperationCount - 1);

/// The number of operations production code holds, the first of OperationTable: every one but the debug stop.
inline constexpr auto ProductionOperationCount = OperationCount - 1;

static_assert(LastOperationId == OperationId::DebugStop, "the debug stop is the last row of Operations.def");

namespace detail
{
    /// Whether every row of OperationTable sits at the index of its id.
    [[nodiscard]] consteval bool operationRowsInIdOrder() noexcept
    {
        return std::ranges::all_of(
            std::views::iota(std::size_t { 0 }, OperationCount),
            [](std::size_t index) { return std::to_underlying(OperationTable[index].id) == index; });
    }
} // namespace detail

static_assert(detail::operationRowsInIdOrder(), "OperationTable holds one row per OperationId, in order");

namespace detail
{
    /// Whether every row of OperationFamilyTable sits at the index of its family.
    [[nodiscard]] consteval bool familyRowsInOrder() noexcept
    {
        return std::ranges::all_of(std::views::iota(std::size_t { 0 }, OperationFamilyTable.size()),
                                   [](std::size_t index) {
                                       return std::to_underlying(OperationFamilyTable[index].family) == index;
                                   });
    }
} // namespace detail

static_assert(detail::familyRowsInOrder(),
              "OperationFamilyTable holds one row per OperationFamily, in order");

/// What the table knows about @p family.
/// @param family The family.
/// @return Its row of OperationFamilyTable.
[[nodiscard]] constexpr OperationFamilyRow const& familyRow(OperationFamily family) noexcept
{
    return OperationFamilyTable[std::to_underlying(family)];
}

/// What the table knows about @p id.
/// @param id The operation.
/// @return Its row of OperationTable.
[[nodiscard]] constexpr OperationRow const& operationRow(OperationId id) noexcept
{
    return OperationTable[std::to_underlying(id)];
}

/// Whether a transfer of control polls the interrupt: one that goes to a loop label does, as a loop
/// back-edge (runtime::PollSite::LoopBackEdge), through the executor's runtime::PollGate. Decided once,
/// when the code is lowered.
enum class LoopPoll : uint8_t
{
    No,  ///< A forward transfer, to a block, if or try_table label, or the function's end.
    Yes, ///< A transfer to a loop label.
};

/// The bits of a branch's target word that hold the target, a word offset in the function's code. The high
/// 32 bits hold the values' slot count of a BranchMove operation and the destination slot of a br_table
/// record, and are zero otherwise.
inline constexpr auto BranchTargetMask = Word { 0xFFFF'FFFF };

/// The code words of one label's record of a br_table, which follow the operation's own words, one record
/// per label and the default last: the target (BranchTargetMask) with the destination slot of the label's
/// values in the high 32 bits, then the LoopPoll.
inline constexpr auto BranchTableEntryWords = uint32_t { 2 };

/// What names the access of a load or store of a memory other than memory 0 (LoadIndexed, StoreIndexed): the
/// memory's index in the module, the memory 0 operation of the same access and address type, whose body the
/// access runs over the other memory's bytes, and a lane access's lane.
struct IndexedAccess
{
    uint32_t memory = 0;                   ///< The memory's index in the module's memory index space.
    OperationId access = OperationId::Nop; ///< The memory 0 operation of the same access.
    uint8_t lane = 0;                      ///< The lane a v128 lane access reads or writes; 0 for any other.

    /// Whether both name the same access of the same memory.
    [[nodiscard]] constexpr bool operator==(IndexedAccess const&) const = default;
};

/// The immediate word of @p access: the memory in the low 32 bits, the operation in the 16 above them, the
/// lane in the 8 above those.
/// @param access The access.
/// @return Its word.
[[nodiscard]] constexpr Word indexedAccessWord(IndexedAccess access) noexcept
{
    static_assert(sizeof(OperationId) == 2, "an indexed access word holds the operation in 16 bits");
    return Word { access.memory } | (Word { std::to_underlying(access.access) } << 32U)
           | (Word { access.lane } << 48U);
}

/// The access an immediate word of indexedAccessWord() names.
/// @param word The word.
/// @return The access.
[[nodiscard]] constexpr IndexedAccess indexedAccessOf(Word word) noexcept
{
    return IndexedAccess { .memory = static_cast<uint32_t>(word),
                           .access = static_cast<OperationId>(static_cast<uint16_t>(word >> 32U)),
                           .lane = static_cast<uint8_t>(word >> 48U) };
}

/// The immediate word of two indices a bulk operation names (Operations.def): @p low in the low 32 bits,
/// @p high in the high ones.
/// @param low The first index: the destination's, or the segment's.
/// @param high The second index: the source's, or the memory's or table's a segment goes to; 0 where the
///        operation names one index only.
/// @return Its word.
[[nodiscard]] constexpr Word indexPairWord(uint32_t low, uint32_t high) noexcept
{
    return Word { low } | (Word { high } << 32U);
}

/// The first index of an indexPairWord().
/// @param word The word.
/// @return Its low 32 bits.
[[nodiscard]] constexpr uint32_t firstIndexOf(Word word) noexcept
{
    return static_cast<uint32_t>(word);
}

/// The second index of an indexPairWord().
/// @param word The word.
/// @return Its high 32 bits.
[[nodiscard]] constexpr uint32_t secondIndexOf(Word word) noexcept
{
    return static_cast<uint32_t>(word >> 32U);
}

/// The immediate word of @p heap, a heap as a module names it (ref.null's): its kind in the low 32 bits, its
/// type index in the high ones.
/// @param heap The heap.
/// @return Its word.
[[nodiscard]] constexpr Word heapWord(binary::HeapType heap) noexcept
{
    return indexPairWord(std::to_underlying(heap.kind), heap.typeIndex);
}

/// The heap a heapWord() names.
/// @param word The word.
/// @return The heap.
[[nodiscard]] constexpr binary::HeapType heapOf(Word word) noexcept
{
    return binary::HeapType { .kind = static_cast<binary::AbstractHeapType>(firstIndexOf(word)),
                              .typeIndex = secondIndexOf(word) };
}

/// The header word of @p operation in code lowered for @p dispatch: its OperationId under Switch, its label's
/// biased offset under Threaded, the address of its handler under TailCall. Under Threaded, production and
/// debug code run in functions of their own, so their header words differ.
///
/// Precondition (checked): @p dispatch is available, and @p debugCode is Emitted for OperationId::DebugStop.
/// @param dispatch The dispatch the code is for.
/// @param operation The operation.
/// @param debugCode Whether the code is debug code.
/// @return Its header word.
[[nodiscard]] Word headerWord(Dispatch dispatch, OperationId operation, runtime::DebugCode debugCode);

/// The operation a header word of code lowered for any available dispatch is the header of: what a listing
/// reads, whichever dispatch the code is for.
///
/// Precondition (checked): @p header is the header word of some operation (headerWord()).
/// @param header The header word.
/// @return Its operation.
[[nodiscard]] OperationId operationOfHeader(Word header);

/// The code words of the operation that @p code starts with: its row's words, and a br_table's records.
///
/// Precondition (checked): @p code holds the whole operation.
/// @param operation The operation, as its header word names it (operationOfHeader()).
/// @param code The code from its header word on.
/// @return Its words, header included.
[[nodiscard]] std::size_t operationExtent(OperationId operation, std::span<Word const> code);

/// The parent of a root OperandNode, and a SiteRecord's operands when the stack below it is empty.
inline constexpr auto NoNode = std::numeric_limits<uint32_t>::max();

/// The parent of an outermost HandlerRecord, and a SiteRecord's handler outside every try_table.
inline constexpr auto NoHandler = std::numeric_limits<uint32_t>::max();

/// What an operand stack entry described by an OperandNode is.
enum class OperandNodeKind : uint8_t
{
    Slot,     ///< A value in a frame slot.
    Local,    ///< A forwarded local.get: the value is the local's, which no slot copies.
    Constant, ///< A folded constant, a number, which no slot copies: only counted.
    Results,  ///< The first results of a function type, in consecutive slots: a call's, a block's or a
              ///< try_table's.
    Params,   ///< The first params of a function type, in consecutive slots: an if's, again in its else.
};

/// One entry, or run of entries, of a function's operand stack at some point of its code.
///
/// The nodes of a function form a persistent tree: a node's parent is the stack below it, so the whole stack
/// at a site is one node index (SiteRecord::operands), whatever its height. Lowering makes a node for an
/// entry only once some site has it on its stack, and once more for a run a site finds shrunk, so a function
/// has at most one node per entry it pushes plus one per site. This is how the exception roots name every
/// operand of a frame at O(1) per instruction.
///
/// What a node reads is what its entry held when the node was made: a forwarded local's node reads the
/// local, even at a site after the entry took a slot of its own and the local changed. Only the number of
/// values is the reference interpreter's there, not every value; a reference a collection traces (an exnref,
/// a GC object's, an externalized one's) is never a Local node (lowering copies such a forwarded local into
/// its entry's slot ahead of the first site that has the entry on its stack), so the references among them a
/// collection reads and updates are always the operands' own.
struct OperandNode
{
    OperandNodeKind kind = OperandNodeKind::Slot; ///< What the entry is.
    uint32_t parent = NoNode;                     ///< The node of the stack below it, or NoNode.
    /// The first slot for Slot, Results and Params; the local's slot for Local; 0 for Constant.
    uint32_t source = 0;
    /// The entry's binary::ValueKind for Slot, Local and Constant; for Results and Params, the module's type
    /// index of the function type they are of.
    uint32_t typeOrSignature = 0;
    uint32_t count = 1; ///< The values it holds: 1, or the leading results or params a run holds.
};

/// One site of a function, where a collection may read its frame: a call, a throw, a wait, or a GC allocation
/// (AggregateOperationTable), and in debug code every DebugStop. What the roots, unwinding and a debugger
/// need there.
struct SiteRecord
{
    uint32_t codeOffset = 0; ///< The word offset of the site's operation in LoweredFunction::code.
    /// The operand stack below the call's arguments, the throw's payload or the throw_ref's exnref; an
    /// allocation's own operands included where it keeps them across it (struct.new, array.new,
    /// array.new_fixed). A DebugStop's is the whole stack, every value in its own slot: no node of it is a
    /// Local or a Constant.
    uint32_t operands = NoNode;
    uint32_t innermostHandler = NoHandler; ///< The innermost try_table around the site, or NoHandler.
    uint32_t labelDepth = 0;               ///< The block, loop, if and try_table labels open at the site.
};

/// What taking a catch clause does once its values are in their slots.
enum class CatchContinuation : uint8_t
{
    Branch, ///< Goes on at its label (CatchRecord::target), as a branch to it.
    Return, ///< Returns from the function: its label is the function's body.
};

/// One try_table of a function: its catch clauses, and the try_table around it.
struct HandlerRecord
{
    uint32_t labelDepth = 0;     ///< The labels open inside it, its own included.
    uint32_t clausesBegin = 0;   ///< Its first clause in LoweredFunction::catches.
    uint32_t clausesCount = 0;   ///< The number of its clauses.
    uint32_t parent = NoHandler; ///< The try_table around it, or NoHandler.
};

/// One catch clause of a try_table, lowered: what it catches and where it goes.
struct CatchRecord
{
    binary::CatchKind kind = binary::CatchKind::Catch; ///< What it catches, and what it hands its label.
    uint32_t tag = 0;    ///< The tag it catches, as the module indexes it; Catch and CatchRef only.
    uint32_t target = 0; ///< The word offset in LoweredFunction::code its label continues at; Branch only.
    uint32_t resultSlot = 0; ///< The first slot of what it hands the label: the payload, then the exnref.
    LoopPoll poll = LoopPoll::No; ///< Whether its label is a loop's, so taking it polls.
    CatchContinuation continuation = CatchContinuation::Branch; ///< Whether it branches or returns.
};

/// How a LocalInitRun initializes its slots.
enum class LocalInit : uint8_t
{
    Zero, ///< Every slot zero: the default of the number and vector types.
    Null, ///< Every pair of slots the null reference of the run's heap.
};

/// One run of a function's declared locals, all initialized alike when a frame is entered.
///
/// Derived from the module's run-length local declarations, so a function has O(declarations) runs.
/// A Null run's heap is the bottom of its locals' hierarchy (runtime::bottomOf()), which names no type, so
/// code shared by every store holds it as it is (nullSlots()).
struct LocalInitRun
{
    uint32_t slotBase = 0;            ///< The run's first slot.
    uint32_t slotCount = 0;           ///< The slots it covers; two per local for a Null run.
    LocalInit kind = LocalInit::Zero; ///< What its slots start as.
    binary::HeapType heap {};         ///< The bottom of the nulls' hierarchy; Null runs only.
};

/// The most code words lowering emits per decoded body unit (bodyUnits()), amortized over the function.
///
/// Every operation is a fixed number of words (OperationRow::words), at most this many, value moves
/// (MoveRange) included; a br_table adds one record of BranchTableEntryWords per label, each label a unit of
/// its own. What a unit emits beyond its own operation is charged to another unit, each at most once: a
/// value materialized late (a Const64 or a move, at most three words) to the local.get or constant that
/// pushed it, which emits nothing itself; the MoveRange before a br's jump to the else or end its dead code
/// runs to, which emits nothing after dead code. So a function's code is at most
/// bodyUnits() × MaxWordsPerBodyUnit + FunctionOverheadWords words in total, though not at every single unit.
inline constexpr auto MaxWordsPerBodyUnit = uint64_t { 4 };

/// The most code words a debug body (runtime::DebugCode::Emitted) has per decoded body unit, amortized over
/// the function: a DebugStop before the instruction, beside what MaxWordsPerBodyUnit covers.
///
/// A constant or a local.get writes its own slot, at most three words, and any other instruction is one
/// operation, but a br that moves its values: its MoveRange and Jump pass its share by one word, which it
/// takes from the else or end its dead code runs to. That one emits no jump after dead code, so at most its
/// own stop, and for the function's end its return, FunctionOverheadWords' to pay.
inline constexpr auto MaxWordsPerDebugBodyUnit = uint64_t { 6 };

/// The code words lowering may emit per function beyond MaxWordsPerBodyUnit's: its entry and its return.
inline constexpr auto FunctionOverheadWords = uint64_t { 16 };

namespace detail
{
    /// Whether every operation of OperationTable fits the share of code one body unit may emit.
    [[nodiscard]] consteval bool everyOperationFitsAUnit() noexcept
    {
        return std::ranges::all_of(OperationTable,
                                   [](OperationRow const& row) { return row.words <= MaxWordsPerBodyUnit; });
    }
} // namespace detail

static_assert(detail::everyOperationFitsAUnit(),
              "an operation larger than MaxWordsPerBodyUnit breaks the bound on lowered code");
static_assert(operationRow(OperationId::DebugStop).words + MaxWordsPerBodyUnit <= MaxWordsPerDebugBodyUnit,
              "a debug stop and an operation larger than their unit's share break the bound on debug code");
static_assert(BranchTableEntryWords <= MaxWordsPerBodyUnit,
              "a br_table record larger than its label's share breaks the bound on lowered code");

/// What lowering a module took: the measures its published bounds are stated in.
struct LoweringStats
{
    uint64_t bodyUnits = 0; ///< The decoded body units of every function (bodyUnits()), summed.
    /// The body units of the functions lowered a second time, as an observed body (D10): those with a threads
    /// instruction. At most bodyUnits.
    uint64_t observedBodyUnits = 0;
    /// The abstract operand stack entries lowering touched: each push, pop and materialization one, a run
    /// of a block's values pushed at once one too, and each look-up and binding of a branch's label one.
    /// At most WorkPerBodyUnit per body unit lowered, bodyUnits + observedBodyUnits of them, or
    /// WorkPerDebugBodyUnit per body unit of debug code, so lowering's time is linear in the module.
    uint64_t work = 0;

    /// Whether both record the same measures.
    [[nodiscard]] bool operator==(LoweringStats const&) const = default;
};

/// One function's lowered code and the records its execution needs.
///
/// A frame is laid out as the parameters, then the declared locals (together localSlots), then the
/// operand stack, frameSlots in all. Every container allocates its storage from the lowering arena
/// (LoweringAllocator), which the LoweredModule holding the function keeps alive.
struct LoweredFunction
{
    /// A function with no code yet, whose containers allocate their storage from @p resource. Not noexcept: a
    /// standard library may allocate bookkeeping in a container's constructor (MSVC's debug containers
    /// allocate a proxy, from the process heap: LoweringAllocator), which may fail.
    /// @param resource The lowering arena.
    explicit LoweredFunction(std::pmr::memory_resource* resource):
        code(resource),
        localInit(resource),
        operands(resource),
        sites(resource),
        handlers(resource),
        catches(resource)
    {
    }

    uint32_t codeIndex = 0;  ///< Its index in the code section (its function index less the imports).
    uint64_t frameCost = 0;  ///< The stack values entering it charges (validate::ValidatedModule::frameCost).
    uint32_t paramSlots = 0; ///< The slots of its parameters, which open the frame.
    uint32_t localSlots = 0; ///< The slots of its parameters and declared locals: where operands begin.
    /// The slots of its whole frame: the highest operand stack, and at least localSlots + resultSlots, so
    /// that the frame holds its results however its body ends.
    uint32_t frameSlots = 0;
    uint32_t resultSlots = 0; ///< The slots of its results.

    LoweringVector<Word> code;              ///< Its operations.
    LoweringVector<LocalInitRun> localInit; ///< How its declared locals start, in slot order.
    LoweringVector<OperandNode> operands;   ///< Its operand stack tree, which sites name nodes of.
    /// Its call and throw sites, in code order: every call that keeps its frame, every throw and throw_ref;
    /// in debug code every DebugStop too.
    LoweringVector<SiteRecord> sites;
    LoweringVector<HandlerRecord> handlers; ///< Its try_tables.
    LoweringVector<CatchRecord> catches;    ///< Their catch clauses, one run per handler.
    /// Its observed body (D10), lowered with an AtomicPoll before every threads instruction but a wait, which
    /// a store with a poll observer runs in its place; null where it has no such instruction, and in an
    /// observed body itself.
    LoweredFunction const* observedBody = nullptr;
};

/// Which of a module's two body sets a store runs (D10): the production one, or, where the store has a poll
/// observer, the observed one, in which every function with an ObserverOnly poll site runs its observed body.
enum class BodySet : uint8_t
{
    Production, ///< Every function's own body: no ObserverOnly poll anywhere.
    Observed,   ///< Each function's observed body where it has one, its own body elsewhere.
};

/// A module's lowered bodies (D10): every defined function's own body, the observed body of each that has an
/// ObserverOnly poll site, and the two body sets, which index them by code index. Every container allocates
/// from the lowering arena.
struct LoweredBodies
{
    /// No bodies yet, whose containers allocate their storage from @p resource. Not noexcept, as
    /// LoweredFunction's constructor is not.
    /// @param resource The lowering arena.
    explicit LoweredBodies(std::pmr::memory_resource* resource):
        functions(resource),
        observed(resource),
        productionSet(resource),
        observedSet(resource),
        debugStops(resource)
    {
    }

    LoweringVector<LoweredFunction> functions; ///< Every defined function's own body, by code index.
    LoweringVector<LoweredFunction> observed;  ///< The observed bodies, in code order; never reallocated.
    LoweringVector<LoweredFunction const*> productionSet; ///< BodySet::Production, by code index.
    /// BodySet::Observed, by code index; empty where no function has an observed body, whose observed set is
    /// the production one.
    LoweringVector<LoweredFunction const*> observedSet;
    /// The instructions with a DebugStop (runtime::ModuleCode::debugStops()); empty for production code.
    LoweringVector<uint64_t> debugStops;
};

/// Builds @p bodies' two body sets from its bodies, and links each function to its observed body, which
/// @p bodies.observed holds in code order. Throws std::bad_alloc where the arena refuses the sets.
/// @param bodies The bodies, whose sets are empty.
void indexBodies(LoweredBodies& bodies);

/// What an interpreter must be made for to run a module's code: a dispatch, and production or debug code. One
/// value (codeKindOf()), so that the check of every callee resolved through the store is one comparison.
enum class CodeKind : uint8_t
{
};

/// The CodeKind of code for @p dispatch, debug code or not as @p debugCode says.
/// @param dispatch The dispatch.
/// @param debugCode Whether it is debug code.
/// @return Its kind.
[[nodiscard]] constexpr CodeKind codeKindOf(Dispatch dispatch, runtime::DebugCode debugCode) noexcept
{
    static_assert(std::to_underlying(runtime::LastDebugCode) <= 1, "a DebugCode takes one bit of a CodeKind");
    return static_cast<CodeKind>((std::to_underlying(dispatch) << 1U) | std::to_underlying(debugCode));
}

/// A module's code as the interpreter runs it: every defined function, lowered once, at load.
///
/// Immutable and shared by every instance of the module in every store, so it holds no TypeId and no
/// address: what differs between instances is resolved through the running instance.
class LoweredModule final: public runtime::ModuleCode
{
  public:
    /// The lowered code of a module.
    ///
    /// Precondition (checked): @p functions and every container of each function allocate from
    /// @p arena, which the module keeps alive as long as they are.
    /// @param arena The lowering arena every container allocates from.
    /// @param bodies The defined functions' bodies and body sets (indexBodies()).
    /// @param dispatch The dispatch the code's header words are for.
    /// @param debugCode Whether the bodies are debug bodies.
    /// @param mode The execution mode the code was lowered in.
    /// @param loweredBytes What the arena charged for lowering the module.
    /// @param stats What lowering it took.
    LoweredModule(std::shared_ptr<std::pmr::memory_resource> arena,
                  LoweredBodies bodies,
                  Dispatch dispatch,
                  runtime::DebugCode debugCode,
                  runtime::ExecutionMode mode,
                  uint64_t loweredBytes,
                  LoweringStats stats);

    // Its body sets point into its bodies: a copy's would point into the original's. A move keeps them,
    // whose vectors keep their storage, but a module is shared, never moved.
    LoweredModule(LoweredModule const&) = delete;
    LoweredModule(LoweredModule&&) = delete;
    LoweredModule& operator=(LoweredModule const&) = delete;
    LoweredModule& operator=(LoweredModule&&) = delete;
    ~LoweredModule() override = default;

    /// The defined functions' code. Inline: every call by code index reads it.
    /// @return The functions, by code index.
    [[nodiscard]] std::span<LoweredFunction const> functions() const noexcept { return _bodies.functions; }

    /// The observed bodies of the functions that have one (LoweredFunction::observedBody), in code order.
    /// @return The bodies.
    [[nodiscard]] std::span<LoweredFunction const> observedBodies() const noexcept
    {
        return _bodies.observed;
    }

    /// A body set: each defined function's body a store of @p set runs, by code index. Inline: every call
    /// by code index reads it, through the pointer its frame keeps.
    /// @param set The body set.
    /// @return The bodies.
    [[nodiscard]] std::span<LoweredFunction const* const> bodies(BodySet set) const noexcept
    {
        return { _sets[std::to_underlying(set)], _bodies.functions.size() };
    }

    /// The dispatch the code was lowered for.
    /// @return The dispatch.
    [[nodiscard]] Dispatch dispatch() const noexcept { return _dispatch; }

    /// Whether the bodies are debug bodies, one per function, with a DebugStop before every reachable
    /// instruction.
    /// @return Emitted for debug bodies.
    [[nodiscard]] runtime::DebugCode debugCode() const noexcept { return _debugCode; }

    /// What an interpreter must be made for to run the code. Inline: every invocation checks it.
    /// @return The kind of its dispatch() and debugCode().
    [[nodiscard]] CodeKind kind() const noexcept { return _kind; }

    /// The instructions with a DebugStop: those lowering found reachable.
    /// @return One bit per instruction ordinal; empty for production code.
    [[nodiscard]] std::span<uint64_t const> debugStops() const noexcept override;

    /// The execution mode the code was lowered in.
    /// @return The mode.
    [[nodiscard]] runtime::ExecutionMode mode() const noexcept;

    /// What the lowering arena charged for the module: the compile budget it used.
    /// @return The bytes.
    [[nodiscard]] uint64_t loweredBytes() const noexcept;

    /// What lowering the module took, which its bounds on work are checked against.
    /// @return The measures.
    [[nodiscard]] LoweringStats const& stats() const noexcept;

  private:
    // Declared first, so it is destroyed last: every container below allocates from it.
    std::shared_ptr<std::pmr::memory_resource> _arena;
    LoweredBodies _bodies;
    /// Each BodySet's first body, of _bodies: one word each, so that bodies() of a set chosen at run time is
    /// one scaled load. Each set holds as many as _bodies.functions, as indexBodies() builds both.
    std::array<LoweredFunction const* const*, 2> _sets;
    Dispatch _dispatch;
    runtime::DebugCode _debugCode;
    CodeKind _kind; ///< codeKindOf() the two above, which every invocation compares.
    runtime::ExecutionMode _mode;
    uint64_t _loweredBytes;
    LoweringStats _stats;
};

} // namespace isoline::interpreter
