// SPDX-License-Identifier: Apache-2.0
#pragma once

// The compiler's SSA intermediate representation: a function is blocks of instructions over dense value
// IDs, with block parameters in place of phi nodes and branch arguments on the branch. Operands, results,
// block parameters and immediates live in per-function pools that instructions and blocks name by range,
// so a call with a thousand arguments costs what a call with one does, per argument. Every container
// allocates from the function's memory resource: the compile's arena.

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::intermediate
{

/// An SSA value: a block parameter or an instruction's result, numbered densely from 0 in the order
/// they were created (compact() renumbers them in block order).
enum class ValueId : uint32_t
{
};

/// A block, numbered densely from 0 in the order they were created; block 0 is the entry, whose
/// parameters are the function's.
enum class BlockId : uint32_t
{
};

/// A run of values in a Function's operand pool: an instruction's operands or results, a block's
/// parameters.
struct OperandRange
{
    uint32_t begin = 0; ///< The pool index of the first value.
    uint32_t count = 0; ///< How many values.

    /// Whether both name the same run.
    [[nodiscard]] bool operator==(OperandRange const&) const = default;
};

/// A run of immediates in a Function's immediate pool.
struct ImmediateRange
{
    uint32_t begin = 0; ///< The pool index of the first immediate.
    uint32_t count = 0; ///< How many immediates.

    /// Whether both name the same run.
    [[nodiscard]] bool operator==(ImmediateRange const&) const = default;
};

/// Where a terminator may go: a block, and the arguments it passes to that block's parameters, as a
/// run of the terminator's operands.
struct BranchTarget
{
    BlockId block {};          ///< The target.
    OperandRange arguments {}; ///< Its arguments, in the operand pool.

    /// Whether both name the same target with the same arguments.
    [[nodiscard]] bool operator==(BranchTarget const&) const = default;
};

/// What Builder takes for a target: a block and the values passed to its parameters.
struct BranchTo
{
    BlockId block {};                      ///< The target.
    std::span<ValueId const> arguments {}; ///< Its arguments.
};

/// What a safepoint records of its site besides its exception roots and edges (P5b Decisions D15 and D16):
/// the immediates ImmediateSchema::SafepointSite holds before its exception edges, Roots aside.
struct SafepointSite
{
    uint32_t opaqueCount = 0; ///< The items of the root set that hold no exnref (StackMapEntry::opaqueCount).
    uint32_t labelDepth = 0;  ///< The labels open at the site (ExceptionSite::labelDepth).
    uint32_t handler = NoHandler; ///< The innermost try_table around it, by index among Function::handlers().

    /// Whether both record the same site.
    [[nodiscard]] bool operator==(SafepointSite const&) const = default;
};

/// What one safepoint instruction carries (Function::safepointOf()): its site, and its exception roots as a
/// run of its operands; its exception edges are its targets (Function::forEachTarget()).
struct Safepoint
{
    SafepointSite site {};  ///< Its site.
    OperandRange roots {};  ///< Its exception roots, in the operand pool.
    uint32_t edgeCount = 0; ///< How many exception edges it has.
};

/// One instruction: an operation of Operations.def over runs of the function's pools.
struct Instruction
{
    Operation operation {};       ///< What it does; Removed once a pass removed it.
    Type type {};                 ///< Its first result's type; I32 when it has no result.
    OperandRange operands {};     ///< Its operands.
    ImmediateRange immediates {}; ///< Its immediates, laid out as its row's ImmediateSchema says.
    OperandRange results {};      ///< The values it defines.
};

/// Whether a block is expected to run: a cold block is laid out at the end of its innermost loop.
enum class Hotness : uint8_t
{
    Normal, ///< Expected to run.
    Cold,   ///< Expected not to: a branch hint's unlikely successor.
};

/// One block: its parameters, and its instructions in order, the last a terminator.
struct Block
{
    OperandRange parameters {};              ///< The values it defines on entry.
    std::pmr::vector<uint32_t> instructions; ///< Its instructions, as indices into the function's.
    Hotness hotness = Hotness::Normal;       ///< Whether it is expected to run.
};

/// The entry of a per-value, per-block or per-number array that names nothing: a value not numbered yet
/// (compact()), a block not reachable, in no loop or without a parent (Dominators). The one such value.
inline constexpr auto Unnumbered = std::numeric_limits<uint32_t>::max();

/// The most entries a Function's operand or immediate pool can hold: what a 32-bit pool index addresses.
/// Builder Requires it; a translation of guest input refuses long before it
/// (translation::translationPoolCap()).
inline constexpr auto MaxPoolEntries = uint64_t { std::numeric_limits<uint32_t>::max() };

/// A function of the intermediate representation. Movable, not copyable: a copy would leave the arena.
class Function
{
  public:
    /// An empty function, every container of which allocates from @p memory.
    /// @param memory The compile's arena; outlives the function.
    explicit Function(std::pmr::memory_resource& memory);

    Function(Function const&) = delete;
    Function& operator=(Function const&) = delete;
    Function(Function&&) noexcept = default;
    /// Takes @p other's contents. Both must allocate from the same resource (Require): between two, the
    /// containers would copy into this one's while memory() named the other's.
    Function& operator=(Function&& other) noexcept;
    ~Function() = default;

    /// The resource every container of the function allocates from.
    [[nodiscard]] std::pmr::memory_resource& memory() const noexcept { return *_memory; }

    /// How many blocks there are.
    [[nodiscard]] uint32_t blockCount() const noexcept { return static_cast<uint32_t>(_blocks.size()); }

    /// The block @p block.
    /// @param block A block of the function.
    [[nodiscard]] Block const& block(BlockId block) const noexcept;

    /// The block @p block, for a pass to change.
    /// @param block A block of the function.
    [[nodiscard]] Block& block(BlockId block) noexcept;

    /// Grows the pools a translation appends to ahead of its appends, polled (growAhead()): so that a
    /// function of millions of instructions never copies them, or frees what they outgrew, in one unpolled
    /// stretch.
    /// @param poll Counts the growths' copies and frees.
    /// @return Continue; or Stop once a question asked during a growth was answered so.
    [[nodiscard]] WalkControl growAhead(InterruptionPoll& poll);

    /// Gives every pool back, one at a time, polled (intermediate::giveBack()): for a caller done with a
    /// function of millions of instructions, so that freeing it is no unpolled stretch. The function is empty
    /// after, whatever the answer.
    /// @param poll Counts the frees.
    /// @return Continue; or Stop once a question asked between two frees was answered so.
    [[nodiscard]] WalkControl release(InterruptionPoll& poll);

    /// How many instructions there are, removed ones included until compact().
    [[nodiscard]] uint32_t instructionCount() const noexcept
    {
        return static_cast<uint32_t>(_instructions.size());
    }

    /// The instruction at @p index.
    /// @param index An index below instructionCount().
    [[nodiscard]] Instruction const& instruction(uint32_t index) const noexcept;

    /// The instruction at @p index, for a pass to change.
    /// @param index An index below instructionCount().
    [[nodiscard]] Instruction& instruction(uint32_t index) noexcept;

    /// How many values there are.
    [[nodiscard]] uint32_t valueCount() const noexcept { return static_cast<uint32_t>(_valueTypes.size()); }

    /// The type of @p value.
    /// @param value A value of the function.
    [[nodiscard]] Type typeOf(ValueId value) const noexcept;

    /// Records that @p value holds a reference a collection traces: one translation makes a root wherever it
    /// is on the abstract stack or in a local at a safepoint (translation::rootReferenceOf(), whose
    /// TracedHeapTable leaves out function references). verify() refuses such a value live past a safepoint
    /// that does not list it among its roots (VerifierErrorCode::ReferenceNotRooted).
    /// @param value A value of the function.
    void markTraced(ValueId value);

    /// The values markTraced() recorded, in the order it recorded them; compact() renumbers them and drops
    /// those whose definitions it removed.
    [[nodiscard]] std::span<ValueId const> tracedValues() const noexcept { return _tracedValues; }

    /// The size of the operand pool, which every OperandRange of the function lies within.
    [[nodiscard]] std::size_t operandPoolSize() const noexcept { return _operands.size(); }

    /// The size of the immediate pool, which every ImmediateRange of the function lies within.
    [[nodiscard]] std::size_t immediatePoolSize() const noexcept { return _immediates.size(); }

    /// The operand pool entries the next Builder::addParameter() of @p block appends: none while its
    /// reserved room lasts, else the twice as large room its parameters move to.
    /// @param block A block of the function.
    [[nodiscard]] uint64_t parameterGrowth(BlockId block) const noexcept;

    /// The values of @p range.
    /// @param range A run within the operand pool.
    [[nodiscard]] std::span<ValueId const> operands(OperandRange range) const noexcept;

    /// The values of @p range, for a pass to change.
    /// @param range A run within the operand pool.
    [[nodiscard]] std::span<ValueId> operands(OperandRange range) noexcept;

    /// The immediates of @p range.
    /// @param range A run within the immediate pool.
    [[nodiscard]] std::span<uint64_t const> immediates(ImmediateRange range) const noexcept;

    /// The immediates of @p range, for a pass to change.
    /// @param range A run within the immediate pool.
    [[nodiscard]] std::span<uint64_t> immediates(ImmediateRange range) noexcept;

    /// Calls @p visit with each target of @p instruction, in its immediates' order: switch's fallback
    /// first, a safepoint's exception edges in unwind order. An instruction whose layout has no target fields
    /// has none. The targets' arguments are the instruction's last operands, target after target.
    /// @param instruction A well-formed instruction of the function (verify()).
    /// @param visit Called as visit(BranchTarget).
    template <typename Visit>
    void forEachTarget(Instruction const& instruction, Visit const& visit) const;

    /// The safepoint @p instruction is (P5b Decision D16): a throw's, or a call's that carries one.
    /// @param instruction A well-formed instruction of the function (verify()).
    /// @return Its site, roots and edge count; none where it is no safepoint.
    [[nodiscard]] std::optional<Safepoint> safepointOf(Instruction const& instruction) const noexcept;

    /// The instruction of @p block that carries exception edges and is no terminator: a call inside a
    /// try_table, which only its block's jump follows. Its edges are successors of the block too.
    /// @param block A well-formed block of the function.
    /// @return Its index; none when the block has none.
    [[nodiscard]] std::optional<uint32_t> edgeCall(BlockId block) const noexcept;

    /// Appends a try_table's handler record: its clauses are the next @p record.clausesCount of catches().
    /// @return Its index.
    uint32_t addHandler(HandlerRecord const& record);

    /// Appends a catch clause of the handler being recorded.
    void addCatch(CatchRecord const& clause);

    /// The try_tables of the function, each after the one around it (HandlerRecord::parent).
    [[nodiscard]] std::span<HandlerRecord const> handlers() const noexcept { return _handlers; }

    /// Every catch clause of the function's try_tables, each try_table's in a run (HandlerRecord).
    [[nodiscard]] std::span<CatchRecord const> catches() const noexcept { return _catches; }

    /// The targets of @p instruction, as forEachTarget() visits them.
    /// @param instruction A well-formed instruction of the function.
    /// @return Them, allocated from memory().
    [[nodiscard]] std::pmr::vector<BranchTarget> targets(Instruction const& instruction) const;

    /// The terminator of @p block: its last instruction that is not removed, when that is a terminator.
    /// @param block A block of the function whose instruction indices lie within it.
    /// @return Its index; none when the block does not end with a terminator.
    [[nodiscard]] std::optional<uint32_t> terminator(BlockId block) const noexcept;

    /// The successors of @p block: its terminator's targets' blocks, in their order, repeated when a
    /// terminator names one twice, then its edge call's exception edges (edgeCall()). None when it has no
    /// terminator().
    /// @param block A well-formed block of the function.
    /// @return Them, allocated from memory().
    [[nodiscard]] std::pmr::vector<BlockId> successors(BlockId block) const;

    /// Marks the instruction at @p index Removed; its block keeps listing it until compact().
    /// @param index An index below instructionCount().
    void remove(uint32_t index) noexcept;

    /// Removes the blocks @p removed, their instructions marked Removed, and renumbers the others densely
    /// in their order, every target updated. For a pass that dropped blocks no kept block branches to: the
    /// unreachable ones, or one merged into its predecessor. A value a removed block defined must have no
    /// use left in a kept one (compact() Requires it).
    /// @param removed The blocks, in ascending order, each once; never the entry (Require), and no kept
    ///                block's terminator may target one (Require).
    void removeBlocks(std::span<BlockId const> removed);

    /// Drops removed instructions and those no block lists, and renumbers what is left densely: values
    /// in block order (parameters, then each instruction's results), instructions in block order, every
    /// pool repacked. No instruction left may use a value whose definition was removed (Require).
    void compact();

    /// compact(), asking @p interruption every InterruptionPoll::Interval instructions whether to go on.
    /// @param interruption Asked whether to go on.
    /// @return Continue once compacted; Stop when @p interruption stopped it first, which leaves the function
    ///         unusable: only a function the compile discards (a cancelled one) may be stopped.
    [[nodiscard]] WalkControl compact(IInterruption const& interruption);

  private:
    /// compact()'s walk, asking @p interruption whether to go on, when there is one.
    [[nodiscard]] WalkControl compact(IInterruption const* interruption);

    friend class Builder;

    std::pmr::memory_resource* _memory;
    std::pmr::vector<Block> _blocks;
    /// Per block, the pool slots reserved for its parameters, from parameters.begin on: sized once by
    /// Builder::reserveParameters(), else addParameter() moves a block's parameters to the pool's end
    /// with twice the room when they fill it.
    std::pmr::vector<uint32_t> _parameterCapacity;
    std::pmr::vector<Instruction> _instructions;
    std::pmr::vector<ValueId> _operands;
    std::pmr::vector<uint64_t> _immediates;
    std::pmr::vector<Type> _valueTypes;
    std::pmr::vector<ValueId> _tracedValues; ///< tracedValues().
    std::pmr::vector<HandlerRecord> _handlers;
    std::pmr::vector<CatchRecord> _catches;
};

/// Appends blocks, block parameters and instructions to a Function. Leaves the checking to verify().
class Builder
{
  public:
    /// A builder of @p function, with no current block.
    /// @param function The function to append to; outlives the builder.
    explicit Builder(Function& function) noexcept;

    /// Appends an empty block.
    /// @return Its ID.
    [[nodiscard]] BlockId createBlock();

    /// Sizes the parameter run of @p block, which has none yet, to hold exactly @p count parameters: the
    /// next @p count addParameter() calls append nothing else to the operand pool. A translation that
    /// knows the count up front reserves exactly that many entries, where the doubling runs of unreserved
    /// blocks would take up to twice as many.
    /// @param block A block of the function without parameters or reserved room (Require).
    /// @param count The parameters it is about to receive.
    void reserveParameters(BlockId block, uint64_t count);

    /// Appends a parameter to @p block, which may already hold instructions.
    /// @param block A block of the function.
    /// @param type The parameter's type.
    /// @return The value it defines.
    [[nodiscard]] ValueId addParameter(BlockId block, Type type);

    /// Makes @p block the one instructions are appended to.
    /// @param block A block of the function.
    void switchTo(BlockId block) noexcept;

    /// Appends an instruction to the current block (switchTo(), Require).
    /// @param operation What it does.
    /// @param resultTypes The types of the values it defines.
    /// @param operands Its operands.
    /// @param immediates Its immediates, laid out as operation's row says.
    /// @return The values it defines, in the operand pool: valid until the function next changes.
    [[nodiscard]] std::span<ValueId const> emit(Operation operation,
                                                std::span<Type const> resultTypes,
                                                std::span<ValueId const> operands,
                                                std::span<uint64_t const> immediates = {});

    /// Ends the current block with a jump to @p target, passing @p arguments.
    void jump(BlockId target, std::span<ValueId const> arguments);

    /// Ends the current block with a branch on @p condition: to @p ifNonZero with @p ifNonZeroArguments
    /// when it is not zero, else to @p ifZero with @p ifZeroArguments.
    void branch(ValueId condition,
                BlockId ifNonZero,
                std::span<ValueId const> ifNonZeroArguments,
                BlockId ifZero,
                std::span<ValueId const> ifZeroArguments);

    /// Ends the current block with a switch on @p index: to targets[index] when the index is below
    /// targets.size(), else to @p fallback.
    void switchOn(ValueId index, std::span<BranchTo const> targets, BranchTo fallback);

    /// Replaces the operands of the instruction at @p index by @p operands, appended to the operand pool
    /// as a new run; the old run stays unused until compact(). For a pass or a translation that settles a
    /// terminator's arguments after emitting it, which also updates the argument counts it changes.
    /// @param index An instruction of the function.
    /// @param operands Its new operands.
    void replaceOperands(uint32_t index, std::span<ValueId const> operands);

    /// Replaces the immediates of the instruction at @p index by @p immediates, appended to the immediate
    /// pool as a new run; the old run stays unused until compact(). For a pass that rewrites an
    /// instruction into another operation, such as a folded one into its constant.
    /// @param index An instruction of the function.
    /// @param immediates Its new immediates.
    void replaceImmediates(uint32_t index, std::span<uint64_t const> immediates);

    /// Moves the last result of the instruction at @p index, which defines more than one, to a new
    /// instruction of @p operation over @p immediates, with no operands: for a pass that splits an
    /// instruction of several results, such as wide arithmetic folded into two constants. The value keeps its
    /// ID, so its uses stay as they are. The new instruction is listed in no block yet: the caller lists it
    /// after @p index's, before any use of the value (Function::block()).
    /// @param index An instruction of the function, of more than one result (Require).
    /// @param operation The new instruction's operation, of one result of the value's type.
    /// @param immediates Its immediates, laid out as operation's row says.
    /// @return The new instruction's index.
    [[nodiscard]] uint32_t splitLastResult(uint32_t index,
                                           Operation operation,
                                           std::span<uint64_t const> immediates);

    /// Appends an instruction that is a safepoint to the current block (switchTo(), Require): a throw, or a
    /// call of SafepointCallTable (P5b Decision D16). Its operands are @p operands, then @p roots, then each
    /// edge's arguments; its immediates @p immediates (its row's own), then @p site's with the roots' count,
    /// then each edge's target and argument count.
    /// @param operation A call of SafepointCallTable, or throw or throwReference.
    /// @param resultTypes The types of the values it defines.
    /// @param operands Its own operands: a call's arguments, a throw's payload.
    /// @param immediates Its own immediates, as its row's schema lays them out (a throw's tag).
    /// @param site The site.
    /// @param roots Its exception roots.
    /// @param edges Its exception edges, in unwind order.
    /// @return The values it defines, in the operand pool: valid until the function next changes.
    [[nodiscard]] std::span<ValueId const> emitSafepoint(Operation operation,
                                                         std::span<Type const> resultTypes,
                                                         std::span<ValueId const> operands,
                                                         std::span<uint64_t const> immediates,
                                                         SafepointSite const& site,
                                                         std::span<ValueId const> roots,
                                                         std::span<BranchTo const> edges);

    /// Ends the current block by returning @p values.
    void ret(std::span<ValueId const> values);

    /// Ends the current block with a trap of @p code.
    void trap(runtime::TrapCode code);

  private:
    /// Appends an instruction whose operands are @p operandParts, concatenated.
    std::span<ValueId const> append(Operation operation,
                                    std::span<Type const> resultTypes,
                                    std::span<std::span<ValueId const> const> operandParts,
                                    std::span<uint64_t const> immediates);

    /// Moves the parameter run of @p block to the operand pool's end, with room for @p capacity.
    void moveParameters(BlockId block, uint64_t capacity);

    /// Appends a value of @p type.
    ValueId createValue(Type type);

    /// Requires that @p block has neither parameters nor reserved room yet.
    void requireUnsizedParameters(BlockId block) const noexcept;

    Function* _function;
    std::optional<BlockId> _current; ///< The block emit() appends to; none before switchTo().
};

template <typename Visit>
void Function::forEachTarget(Instruction const& instruction, Visit const& visit) const
{
    auto const values = immediates(instruction.immediates);
    auto const layout = immediateLayoutOf(instruction.operation, values.size());
    if (!layout.hasTargets())
        return;
    // The targets' arguments are the last operands: a branch's condition, a switch's index, a call's
    // arguments and roots come before them.
    auto arguments = uint64_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, values.size()))
        if (layout.fieldAt(index) == ImmediateField::ArgumentCount)
            arguments += values[index];
    Require(arguments <= instruction.operands.count);
    auto argumentBegin = uint64_t { instruction.operands.begin } + instruction.operands.count - arguments;
    auto index = std::size_t { 0 };
    while (index < values.size())
    {
        if (layout.fieldAt(index) != ImmediateField::Target)
        {
            ++index;
            continue;
        }
        Require(index + 1 < values.size());
        auto const count = values[index + 1];
        visit(BranchTarget { .block = static_cast<BlockId>(values[index]),
                             .arguments = OperandRange { .begin = static_cast<uint32_t>(argumentBegin),
                                                         .count = static_cast<uint32_t>(count) } });
        argumentBegin += count;
        index += 2;
    }
}

} // namespace isoline::compiler::intermediate
