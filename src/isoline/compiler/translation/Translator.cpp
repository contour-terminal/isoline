// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/translation/Translator.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/BodyUnits.hpp>
#include <isoline/binary/BranchHints.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/translation/Atomics.hpp>
#include <isoline/compiler/translation/BackEdgePolls.hpp>
#include <isoline/compiler/translation/LoopAssignments.hpp>
#include <isoline/compiler/translation/MemoryTranslation.hpp>
#include <isoline/compiler/translation/NumericRules.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/translation/VectorTranslation.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/GcHeapView.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/RefSlot.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler::translation
{

namespace
{
} // namespace

ModuleIndex::ModuleIndex(binary::Module const& module, std::pmr::memory_resource& memory):
    _module { &module },
    _exceptionSites { exceptionSitesOf(module) },
    _importedTagTypes(&memory),
    _importedFunctionTypes(&memory),
    _importedGlobals(&memory),
    _importedMemories(&memory),
    _importedTables(&memory)
{
    for (auto const& entry: module.imports)
        switch (entry.kind)
        {
            case binary::ExternKind::Func: _importedFunctionTypes.push_back(entry.typeIndex); break;
            case binary::ExternKind::Global: _importedGlobals.push_back(&entry.global); break;
            case binary::ExternKind::Memory: _importedMemories.push_back(&entry.memory); break;
            case binary::ExternKind::Table: _importedTables.push_back(&entry.table); break;
            case binary::ExternKind::Tag: _importedTagTypes.push_back(entry.typeIndex); break;
        }
}

binary::FuncType const& ModuleIndex::tagType(uint32_t tag) const noexcept
{
    if (tag < _importedTagTypes.size())
        return _module->funcType(_importedTagTypes[tag]);
    auto const defined = std::size_t { tag } - _importedTagTypes.size();
    ISOLINE_INVARIANT(defined < _module->tags.size());
    return _module->funcType(_module->tags[defined].typeIndex);
}

uint32_t ModuleIndex::functionType(uint32_t function) const noexcept
{
    if (function < _importedFunctionTypes.size())
        return _importedFunctionTypes[function];
    auto const defined = std::size_t { function } - _importedFunctionTypes.size();
    ISOLINE_INVARIANT(defined < _module->functions.size());
    return _module->functions[defined];
}

binary::GlobalType const& ModuleIndex::globalType(uint32_t global) const noexcept
{
    if (global < _importedGlobals.size())
        return *_importedGlobals[global];
    auto const defined = std::size_t { global } - _importedGlobals.size();
    ISOLINE_INVARIANT(defined < _module->globals.size());
    return _module->globals[defined].type;
}

bool areContextSlotImports(ModuleIndex const& index,
                           std::span<runtime::ContextSlotImport const> imports) noexcept
{
    auto const isAscending = std::ranges::adjacent_find(imports,
                                                        std::ranges::greater_equal {},
                                                        &runtime::ContextSlotImport::function)
                             == imports.end();
    return isAscending && std::ranges::all_of(imports, [&](runtime::ContextSlotImport const& import) {
               auto const& access = import.access;
               if (import.function >= index.importedFunctionCount()
                   || access.slot >= runtime::ContextSlotCount)
                   return false;
               auto const& type = index.module().funcType(index.functionType(import.function));
               auto const isGet = access.direction == runtime::ContextSlotDirection::Get;
               auto const& carried = isGet ? type.results : type.params;
               auto const& other = isGet ? type.params : type.results;
               auto const kind = access.width == runtime::ContextSlotWidth::Bits32 ? binary::ValueKind::I32
                                                                                   : binary::ValueKind::I64;
               return other.empty() && carried.size() == 1 && carried[0].kind == kind;
           });
}

bool areContextSlotImports(binary::Module const& module, std::span<runtime::ContextSlotImport const> imports)
{
    return imports.empty()
           || areContextSlotImports(ModuleIndex { module, *std::pmr::new_delete_resource() }, imports);
}

binary::Instruction const* ModuleIndex::constantInitializer(uint32_t global) const noexcept
{
    if (global < _importedGlobals.size())
        return nullptr;
    auto const defined = std::size_t { global } - _importedGlobals.size();
    ISOLINE_INVARIANT(defined < _module->globals.size());
    auto const& entry = _module->globals[defined];
    if (entry.type.mutability != binary::Mutability::Const)
        return nullptr;
    // A constant expression ends in its End: one instruction before it.
    auto const& init = entry.init;
    if (init.size() != 2 || init[1].opcode != binary::Opcode::End)
        return nullptr;
    auto const operation = numericOperationOf(init[0].opcode);
    if (!operation
        || intermediate::operationRow(*operation).immediates != intermediate::ImmediateSchema::Value)
        return nullptr;
    return init.data();
}

binary::MemoryType const& ModuleIndex::memoryType(uint32_t memory) const noexcept
{
    if (memory < _importedMemories.size())
        return *_importedMemories[memory];
    auto const defined = std::size_t { memory } - _importedMemories.size();
    ISOLINE_INVARIANT(defined < _module->memories.size());
    return _module->memories[defined];
}

binary::TableType const& ModuleIndex::tableType(uint32_t table) const noexcept
{
    if (table < _importedTables.size())
        return *_importedTables[table];
    auto const defined = std::size_t { table } - _importedTables.size();
    ISOLINE_INVARIANT(defined < _module->tables.size());
    return _module->tables[defined].type;
}

namespace
{
    /// What a callee charges the step countdown, as far as the call site can tell, and so what the caller
    /// does after it returns.
    enum class CalleeCharge : uint8_t
    {
        /// Anything: the caller reloads the context the callee may have changed (loadContext()).
        Unknown,
        /// Its entry's step alone, and no other context value (chargesOnlyItsEntry()): the caller keeps its
        /// context and takes the countdown as one less (countdownPastEntry), without a reload (#42).
        EntryOnly,
    };

    /// Whether a function with @p body charges its entry's step and nothing else, and leaves the context
    /// values as it found them: MVP instructions with no loop, no call and no memory.grow, so that it charges
    /// no back edge, calls no stub or host, and moves no memory (#42). Any instruction of a later proposal
    /// counts as one that might, so that a new instruction is never let in unexamined.
    [[nodiscard]] bool chargesOnlyItsEntry(std::span<binary::Instruction const> body) noexcept
    {
        return std::ranges::all_of(body, [](binary::Instruction const& instruction) {
            switch (instruction.opcode)
            {
                case binary::Opcode::Loop:
                case binary::Opcode::Call:
                case binary::Opcode::CallIndirect:
                case binary::Opcode::MemoryGrow: return false;
                default:
                    return !binary::OpcodeTable[std::to_underlying(instruction.opcode)].proposal.has_value();
            }
        });
    }

    /// The operation that makes @p access.
    [[nodiscard]] intermediate::Operation contextSlotOperationOf(runtime::ContextSlotAccess access) noexcept
    {
        using enum intermediate::Operation;
        auto const isWide = access.width == runtime::ContextSlotWidth::Bits64;
        if (access.direction == runtime::ContextSlotDirection::Get)
            return isWide ? ContextSlotGet64 : ContextSlotGet32;
        return isWide ? ContextSlotSet64 : ContextSlotSet32;
    }

    /// Whether a struct field or an array element holds a reference: a write barrier stands before its store
    /// (D4).
    enum class FieldReference : uint8_t
    {
        No,  ///< A number, a vector or a packed integer.
        Yes, ///< A reference, a RefWord.
    };

    /// Where a struct field or an array element lies in its object, and what it holds (D3).
    struct FieldAccess
    {
        uint64_t offset = 0;                           ///< From the object's start, or an element's address.
        uint8_t size = 0;                              ///< Its storage kind's bytes.
        intermediate::Type type {};                    ///< The IR type it is read and written as.
        binary::ValueType value {};                    ///< The value type it is read as, a packed one's I32.
        FieldReference reference = FieldReference::No; ///< Whether it holds a reference.
    };

    /// Whether @p opcode is garbage collection's (Opcodes.def's GarbageCollection rows).
    [[nodiscard]] bool isGarbageCollectionInstruction(binary::Opcode opcode) noexcept
    {
        return binary::opcodeInfo(opcode).proposal == Feature::GarbageCollection;
    }

    /// Whether a function's code reaches the GC heap.
    enum class HeapUse : uint8_t
    {
        None,    ///< No garbage-collection instruction.
        Reaches, ///< Some garbage-collection instruction.
    };

    /// Whether @p body holds a garbage-collection instruction.
    [[nodiscard]] HeapUse heapUseOf(std::span<binary::Instruction const> body) noexcept
    {
        return std::ranges::any_of(body,
                                   [](binary::Instruction const& instruction) {
                                       return isGarbageCollectionInstruction(instruction.opcode);
                                   })
                   ? HeapUse::Reaches
                   : HeapUse::None;
    }

    /// The access of a field or element stored as @p storage at @p offset.
    [[nodiscard]] FieldAccess fieldAccessOf(binary::StorageType const& storage, uint64_t offset) noexcept
    {
        auto const kind = garbagecollection::storageKindOf(storage);
        auto const value = binary::unpackedType(storage);
        auto const type = [&] {
            switch (value.kind)
            {
                case binary::ValueKind::I32: return intermediate::Type::I32;
                case binary::ValueKind::I64: return intermediate::Type::I64;
                case binary::ValueKind::F32: return intermediate::Type::F32;
                case binary::ValueKind::F64: return intermediate::Type::F64;
                case binary::ValueKind::Ref: return intermediate::Type::Ref;
                case binary::ValueKind::V128: break;
            }
            return intermediate::Type::V128;
        }();
        return FieldAccess { .offset = offset,
                             .size = static_cast<uint8_t>(garbagecollection::storageRowOf(kind).bytes),
                             .type = type,
                             .value = value,
                             .reference = kind == garbagecollection::StorageKind::Ref ? FieldReference::Yes
                                                                                      : FieldReference::No };
    }

    using intermediate::BlockId;
    using intermediate::BranchTo;
    using intermediate::Builder;
    using intermediate::ContextValue;
    using intermediate::Function;
    using intermediate::Hotness;
    using intermediate::Operation;
    using intermediate::SafepointSite;
    using intermediate::Type;
    using intermediate::Unnumbered;
    using intermediate::ValueId;

    /// How many units of work translation does between two polls of its cancellation: each IR instruction it
    /// emits, and each WebAssembly instruction it reads, its br_table labels each one more. It polls at the
    /// first WebAssembly instruction boundary at or past each multiple, the first before any.
    constexpr auto CancellationInterval = uint64_t { 65'536 };

    /// Memory 0's bound in the context values once an operation of the Atomic set made it stale: no value's
    /// id, loaded at its next use (Translation::memory0Bound()).
    constexpr auto StaleBound = ValueId { std::numeric_limits<uint32_t>::max() };

    /// The pool entries one WebAssembly instruction may append beyond the demand it reserves: its fixed
    /// part, of which the longest (a trapping truncation's checks) takes some 40.
    constexpr auto FixedEmission = uint64_t { 1'024 };

    /// The largest object an allocation's inline fast path takes (Translation::inlineBytesOf()): a larger one
    /// takes the runtime alone, so that no fast path stores more than a few dozen fields twice over.
    constexpr auto InlineObjectBytes = uint64_t { 512 };

    /// The pool entries an allocation's inline fast path takes beyond a store of each operand: reserveObject
    /// and its test, the branch around it, the heap's base, the header's stores, and both jumps to the join.
    constexpr auto InlineAllocationValues = uint64_t { 32 };

    /// The pool entries the inline fast path of array.new or array.new_default takes beyond
    /// InlineAllocationValues: its bytes worked out from the length, and the loop that fills its elements.
    constexpr auto InlineFillValues = uint64_t { 32 };

    // An array whose reference allocation polls at PollSite::BulkGranule, of a length past one granule
    // (BulkPollBytes / its element's bytes, D5), takes at least BulkPollBytes plus an element plus its
    // header: more than the window the heap's view ever leaves past its bump pointer, so reserveArray never
    // takes one.
    static_assert(runtime::InlineAllocationWindowBytes
                      <= runtime::BulkPollBytes + garbagecollection::ArrayHeaderBytes,
                  "an array that fits the inline window is one granule's at most");

    /// The operand pool entries a loop's edge block emits before its jump: the interrupt flag's address, its
    /// poll's two operands (the countdown and that address) and the countdown it returns (emitPoll()).
    constexpr auto LoopEdgePoll = uint64_t { 4 };

    /// The pool entries, of each pool, a landing pad takes beyond its arguments, its parameters and its
    /// caught values: the context values, its poll or settle and its jump's fixed part. A loop's shared
    /// exception back edge (Translation::exceptionBackEdge()) takes as many beyond its parameters and its
    /// jump's arguments.
    constexpr auto PadFixedPart = uint64_t { 32 };

    /// How many BackEdgePoll enumerators there are: the exception back edges a loop may have.
    constexpr auto BackEdgePollCount = std::size_t { std::to_underlying(BackEdgePoll::CountdownOnly) + 1 };

    /// The operand pool entry an edge block may emit before its jump or its arguments: the load of memory 0's
    /// bound when an atomic made it stale (settleContext()).
    constexpr auto EdgeSettle = uint64_t { 1 };

    /// The immediate that holds the argument count of a forward edge's target: a jump's only target, a
    /// branch's taken one. Its arguments are the instruction's last operands.
    constexpr auto EdgeArgumentCount = std::size_t { 1 };

    /// How many context values a function threads: the step countdown, and memory 0's base and bound
    /// when the module has a memory (they are the first rows of ContextValueTable).
    constexpr auto MemoryContextValues = intermediate::ContextValueTable.size();
    static_assert(intermediate::ContextValueTable[0].value == ContextValue::StepCountdown,
                  "the step countdown is the first context value, threaded by every function");

    /// The kind of an open construct.
    enum class ConstructKind : uint8_t
    {
        Function, ///< The function body: a branch to it returns.
        Block,    ///< A block: a branch goes to its end.
        Loop,     ///< A loop: a branch goes to its header, polling.
        If,       ///< An if: a branch goes to its end.
        TryTable, ///< A try_table: a branch goes to its end; its clauses are its calls' exception edges.
    };

    /// Whether an if's else arm has begun.
    enum class ElseArm : uint8_t
    {
        Pending, ///< Not yet: the then arm is being translated.
        Begun,   ///< The else instruction was reached.
    };

    /// Whether the code being translated is reachable.
    enum class Reach : uint8_t
    {
        Unreachable, ///< Not: what follows until the construct's else or end emits nothing.
        Reachable,   ///< It is.
    };

    /// How a forward edge leaves its block.
    enum class BranchKind : uint8_t
    {
        Jump,   ///< Unconditionally.
        Branch, ///< When a condition holds; else to a continuation that takes no arguments.
    };

    /// Whether the path that reaches a construct's end falls through to it.
    enum class Fallthrough : uint8_t
    {
        Absent,  ///< The code before the end is unreachable.
        Present, ///< It falls through: the last edge.
    };

    /// Whether a merge position's incoming values differ.
    enum class Merge : uint8_t
    {
        Same,    ///< Every edge passes the same value: no parameter.
        Differs, ///< Some differ: a parameter.
    };

    /// One open construct of the body.
    struct Frame
    {
        ConstructKind kind = ConstructKind::Function; ///< What it is.
        uint32_t bodyIndex = 0;                       ///< Its opening instruction; 0 for the function.
        uint32_t ordinal = Unnumbered;                ///< A loop's LoopAssignments ordinal; none otherwise.
        uint32_t height = 0;         ///< The operand stack's height at entry, params excluded.
        uint32_t typesBegin = 0;     ///< Its params, then its results, in _frameTypes.
        uint32_t paramCount = 0;     ///< How many params it takes.
        uint32_t resultCount = 0;    ///< How many results it leaves.
        uint32_t label = Unnumbered; ///< The block a branch to it goes to: a loop's header, a block's end.
        uint32_t elseBlock = Unnumbered;         ///< An if's else arm.
        uint32_t edges = Unnumbered;             ///< The first forward edge to its label; none yet.
        uint32_t snapshotBegin = 0;              ///< An if's entry state in _snapshots: params, context.
        uint32_t modifiedBegin = 0;              ///< Its list of modifications: _modified from here on.
        std::optional<ValueId> storedAtEntry {}; ///< An if's _storedCountdown at entry.
        ElseArm elseArm = ElseArm::Pending;      ///< An if's arm.
        /// A try_table's handler record (Function::handlers()); NoHandler for one without clauses, which
        /// catches nothing and is a label only.
        uint32_t handler = NoHandler;
        uint32_t parentHandler = NoHandler; ///< A try_table's: the innermost handler around it.
        /// A loop's: whether a call at its own level has covered the back edges translated from here on
        /// (BackEdgePolls.hpp).
        LoopInterruptCover interruptCover = LoopInterruptCover::Uncovered;
        /// A loop's: per BackEdgePoll, the cold block its landing pads jump to, which polls once and jumps to
        /// the header (Translation::exceptionBackEdge()); none until a safepoint's pad needs it.
        std::array<uint32_t, BackEdgePollCount> exceptionBackEdges { Unnumbered, Unnumbered };
        /// Which stretch of its code the path is in: new for each construct and for an if's else arm, so that
        /// a NonNullProof made in it holds only while the stretch lasts.
        uint32_t scope = 0;
    };

    /// Where translation proved a value not null (a br_on_null's fall-through, a ref.as_non_null): what the
    /// code after it, up to the end of its construct or an if's else, may take for granted. Unproved where
    /// depth is Unnumbered.
    struct NonNullProof
    {
        uint32_t depth = Unnumbered; ///< The innermost construct open where it was made, by its index.
        uint32_t scope = 0;          ///< That construct's scope then.
    };

    /// One exception edge of the safepoint being emitted: its landing pad, the try_table it unwinds to, and
    /// the clause there.
    struct Landing
    {
        BlockId pad {};                ///< The landing pad, a block of its own.
        uint32_t tryDepth = 0;         ///< The try_table's frame, by its depth from the innermost construct.
        binary::CatchClause clause {}; ///< The clause.
    };

    /// A forward branch to a block's or an if's end, whose arguments the end's seal settles.
    struct Edge
    {
        uint32_t instruction = 0;   ///< The jump or branch.
        uint32_t passedBegin = 0;   ///< The locals it passed, in _passed.
        uint32_t passedCount = 0;   ///< How many.
        uint32_t next = Unnumbered; ///< The next edge to the same end.
        std::optional<ValueId>
            storedCountdown {}; ///< The countdown the execution state held on it, if known.
    };

    /// A local modified on the current path since a construct's entry, in the construct's list.
    struct Modification
    {
        uint32_t local = 0;             ///< The local.
        ValueId entry {};               ///< Its value at the construct's entry.
        uint32_t previous = Unnumbered; ///< The local's modification in an outer list, or none.
    };

    /// A local a forward edge passed: its value on the edge and at the target construct's entry.
    struct PassedLocal
    {
        uint32_t local = 0; ///< The local.
        ValueId value {};   ///< Its value on the edge.
        ValueId entry {};   ///< Its value at the construct's entry.
    };

    /// A local of a sealed end's union: how its edges pass it, and what it becomes.
    struct UnionMember
    {
        uint32_t local = 0; ///< The local.
        ValueId entry {};   ///< Its value at the construct's entry: what an edge that did not pass it passes.
        ValueId first {};   ///< The first value an edge passed.
        uint64_t passedBy = 0;     ///< How many edges passed it.
        Merge merge = Merge::Same; ///< Whether its values differ.
        uint32_t slot = 0;         ///< Its index among the differing locals.
        ValueId merged {};         ///< Its value after the end.
    };

    /// A memory's base and bound, as SSA values of the current block.
    struct MemoryValues
    {
        ValueId base {};  ///< memoryBase, or the Memory0Base context value.
        ValueId bound {}; ///< memoryBound, or the Memory0Bound context value.
    };

    /// The immediates of loadTableElement and storeTableElement of @p table: the table, then where a slot's
    /// word and dispatch row lie (runtime::RefSlot::layout()).
    [[nodiscard]] std::array<uint64_t, 3> tableElementImmediates(uint32_t table) noexcept
    {
        constexpr auto Layout = runtime::RefSlot::layout();
        return { uint64_t { table }, uint64_t { Layout.wordOffset }, uint64_t { Layout.rowOffset } };
    }

    /// The refusal @p code of @p function, with what was requested of which @p limit, and for PoolTooLarge
    /// the check that refused (@p poolCheck).
    [[nodiscard]] std::unexpected<CompileError> refusal(CompileErrorCode code,
                                                        uint32_t function,
                                                        uint64_t requested = 0,
                                                        uint64_t limit = 0,
                                                        std::optional<PoolCheck> poolCheck = {}) noexcept
    {
        return std::unexpected { CompileError { .code = code,
                                                .function = function,
                                                .requested = requested,
                                                .limit = limit,
                                                .poolCheck = poolCheck } };
    }

    /// The IR type of a WebAssembly value type, which translation must lower (checkValueTypeWithin() of
    /// @p lowered, the translation's TranslationInput::features).
    [[nodiscard]] std::expected<Type, CompileError> irTypeOf(binary::ValueType const& type,
                                                             uint32_t function,
                                                             FeatureSet lowered)
    {
        if (auto checked = checkValueTypeWithin(type, function, lowered); !checked)
            return std::unexpected { checked.error() };
        switch (type.kind)
        {
            case binary::ValueKind::I32: return Type::I32;
            case binary::ValueKind::I64: return Type::I64;
            case binary::ValueKind::F32: return Type::F32;
            case binary::ValueKind::F64: return Type::F64;
            case binary::ValueKind::Ref: return Type::Ref;
            case binary::ValueKind::V128: return Type::V128;
        }
        core::unreachable(); // uncovered(value-kind-without-case)
    } // uncovered(value-kind-without-case)

    /// @p value as an immediate.
    template <typename Enum>
    [[nodiscard]] constexpr uint64_t immediateOf(Enum value) noexcept
    {
        return uint64_t { std::to_underlying(value) };
    }

    /// The translation of one function.
    class Translation
    {
      public:
        Translation(TranslationInput const& input,
                    LoopAssignments const& assignments,
                    std::pmr::memory_resource& memory);

        /// Translates the body.
        [[nodiscard]] std::expected<Function, CompileError> run();

      private:
        using Outcome = std::expected<void, CompileError>;

        // --- the entry and the instructions
        [[nodiscard]] Outcome enter();
        [[nodiscard]] Outcome translateInstruction(uint32_t index);
        [[nodiscard]] Outcome numeric(binary::Instruction const& instruction, Operation operation);
        [[nodiscard]] Outcome wideNumeric(binary::Instruction const& instruction,
                                          Operation operation,
                                          uint32_t count);
        void checkDivision(NumericCheck check, ValueId lhs, ValueId rhs);
        void checkTruncation(Operation operation, ValueId operand);
        /// A vector instruction (P5b Task 18), as @p vector says: its operation of its operands, or the form
        /// of its immediates, a vector access through its checkMemory; in Deterministic mode followed by
        /// canonicalizeNanVector where it may make a NaN.
        [[nodiscard]] Outcome vectorInstruction(binary::Instruction const& instruction,
                                                VectorInstruction const& vector);
        /// A vector access of @p vector's form and width: checkMemory of the index, then loadVector,
        /// loadLane, a store of the V128 or storeLane of the address it returns.
        void vectorAccess(binary::Instruction const& instruction, VectorInstruction const& vector);
        /// A call instruction of @p form (CallFormTable): its callee's checks, then the call or the tail
        /// call.
        [[nodiscard]] Outcome callOf(binary::Instruction const& instruction, CallFormRow const& form);
        [[nodiscard]] Outcome call(binary::Instruction const& instruction, CallFormRow const& form);
        /// A call of a listed import (TranslationInput::contextSlots) as @p access: a set takes its value off
        /// the stack, a get leaves the slot's on it.
        void accessContextSlot(runtime::ContextSlotAccess access);
        [[nodiscard]] Outcome calleeTypes(binary::FuncType const& type);
        /// A call that is a safepoint (P5b Decision D16), the countdown stored: emitted with its roots and,
        /// inside a try_table, its exception edges, whose landing pads follow; its results then replace its
        /// @p arguments on the stack and the context is reloaded, or kept as @p charge allows (afterCall()).
        [[nodiscard]] Outcome safepointCall(Operation operation,
                                            std::span<ValueId const> operands,
                                            std::span<uint64_t const> immediates,
                                            uint32_t arguments,
                                            CalleeCharge charge);

        // --- exception handling (ExceptionTranslation.hpp)
        [[nodiscard]] Outcome throwOf(uint32_t tag);
        [[nodiscard]] Outcome throwReference();
        /// The root set at a safepoint whose own operands are the top @p above of the stack: its roots into
        /// _roots, and its site; refused TooManyStackMapSlots once the function's roots, a stack-map slot
        /// each, pass CompileLimits::maxStackMapSlots, before the safepoint that passes it is made.
        [[nodiscard]] std::expected<SafepointSite, CompileError> collectRoots(uint32_t above);
        /// The exception edges of a safepoint here: one landing pad per clause of the try_tables around, each
        /// taking the locals, into _landings and _landingTargets; refused past the edge cap. Reserves what
        /// the safepoint and its pads append: @p own (its own operands, results and immediates), its roots
        /// (_roots, collectRoots()), its site's immediates and, per edge, the edge's and its pad's.
        [[nodiscard]] Outcome prepareLandings(PoolEntries own);
        /// Fills the landing pads prepareLandings() made, then leaves the state as the safepoint found it.
        [[nodiscard]] Outcome fillLandings();
        [[nodiscard]] Outcome fillLanding(Landing const& landing);
        /// Records whether @p value is a root of the safepoints it is live in the abstract stack at.
        void markRoot(ValueId value, RootReference reference);
        /// Records whether @p value, of @p type, is a root (rootTypeOf()).
        void markRoot(ValueId value, binary::ValueType const& type) { markRoot(value, rootTypeOf(type)); }
        /// Whether @p value is a root, as markRoot() recorded it; No for one never recorded.
        [[nodiscard]] RootReference rootOf(ValueId value) const noexcept;
        /// Whether a value of @p type is a root under the compile's traced references (rootReferenceOf()): an
        /// exnref always, an object or an externref where the compile has garbage collection (P20 D2, D6).
        [[nodiscard]] RootReference rootTypeOf(binary::ValueType const& type) const noexcept
        {
            return rootReferenceOf(type, _input.tracedReferences, _module);
        }
        [[nodiscard]] bool isSafepointing() const noexcept { return _sites == ExceptionSites::AtEveryCall; }
        /// call_ref and return_call_ref: checkFunctionReference, then the call through its dispatch row.
        [[nodiscard]] Outcome callReference(binary::Instruction const& instruction, CallFormRow const& form);
        /// How a call of @p form ends, its checks done and the countdown stored: @p operation of @p operands
        /// and @p immediates, its results replacing its @p arguments on the stack and the context reloaded,
        /// or kept as @p charge allows (afterCall()); or, for a tail call, the frame released and the
        /// terminator, after which the code is unreachable (P5b Decision D7).
        [[nodiscard]] Outcome endCall(CallFormRow const& form,
                                      Operation operation,
                                      std::span<ValueId const> operands,
                                      std::span<uint64_t const> immediates,
                                      uint32_t arguments,
                                      CalleeCharge charge);
        /// The context after a call whose callee charges as @p charge says: reloaded, or for EntryOnly kept,
        /// the countdown one less (countdownPastEntry).
        void afterCall(CalleeCharge charge);
        /// br_on_null to the label @p depth deep, of the instruction at @p index (for its branch hint).
        [[nodiscard]] Outcome branchOnNull(uint32_t index, uint32_t depth);
        /// br_on_non_null to the label @p depth deep, of the instruction at @p index (for its branch hint).
        [[nodiscard]] Outcome branchOnNonNull(uint32_t index, uint32_t depth);
        /// Notes that @p reference is not null from here to the end of the innermost construct's scope,
        /// unless a wider proof of it already holds.
        void proveNonNull(ValueId reference);
        /// What translation proved of @p reference here: NonNull where a proof of it holds.
        [[nodiscard]] intermediate::Nullness nullnessOf(ValueId reference) const noexcept;
        /// A scope not given out before (Frame::scope).
        [[nodiscard]] uint32_t nextScope() noexcept { return ++_lastScope; }
        void select(binary::Instruction const& instruction);

        // --- garbage collection (P20b Task 21; GarbageCollection.hpp)
        /// A GC instruction: its checks, then its operation (Operations.def's garbage collection rows).
        [[nodiscard]] Outcome garbageCollection(uint32_t index);
        /// The GC heap's base in this block since the last safepoint, loaded where there is none.
        [[nodiscard]] ValueId heapBase();
        /// Traps with @p code where @p reference is null, unless translation proved it is not; it is not
        /// after.
        void checkNotNull(ValueId reference, runtime::TrapCode code);
        /// An allocation of @p operation whose operands are the top @p operands of the stack, with
        /// @p immediates: the countdown stored, a safepoint with the root set below them, no handler and no
        /// exception edges (an allocation unwinds nothing), its Ref replacing them, the context reloaded.
        [[nodiscard]] Outcome allocate(Operation operation,
                                       uint32_t operands,
                                       std::span<uint64_t const> immediates);
        /// The bytes the object of allocation @p operation of @p immediates takes, @p operands its values,
        /// where its inline fast path may take it (reserveObject): a struct.new, struct.new_default or
        /// array.new_fixed of at most InlineObjectBytes; none for any other.
        [[nodiscard]] std::optional<uint64_t> inlineBytesOf(Operation operation,
                                                            uint32_t operands,
                                                            std::span<uint64_t const> immediates) const;
        /// The inline fast path of allocation @p operation of @p immediates, @p operands its values, where it
        /// has one: reserveObject of the bytes inlineBytesOf() gives, or reserveArray of an array.new's or
        /// array.new_default's bytes, worked out from its length; none for any other allocation.
        [[nodiscard]] std::optional<ValueId> reserveInline(Operation operation,
                                                           uint32_t operands,
                                                           std::span<uint64_t const> immediates);
        /// The header and the fields of the object @p reserved, which reserveObject or reserveArray placed in
        /// a window of zeroes: its TypeId, an array's length, and every field or element the operands give or
        /// whose default is no zero (a null's word).
        void initializeInline(ValueId reserved,
                              Operation operation,
                              uint32_t operands,
                              std::span<uint64_t const> immediates);
        /// initializeInline() of a struct of the type @p type, @p values its fields' (none for
        /// struct.new_default): its fields from the last down, then its TypeId.
        void initializeStructInline(ValueId reserved, uint32_t type, std::span<ValueId const> values);
        /// Stores @p value into each of the @p length elements of the array @p reserved (@p element their
        /// access), which reserveArray placed and whose header is written: a loop without a poll, as the
        /// reference interpreter polls no granule within one (D5).
        void fillInline(ValueId reserved, ValueId length, ValueId value, FieldAccess const& element);
        /// struct.get (_s, _u) and array.get (_s, _u) of @p field through @p address, @p extension for a
        /// packed one.
        void loadField(ValueId address,
                       ValueId object,
                       FieldAccess const& field,
                       intermediate::Extension extension);
        /// struct.set and array.set: the write barrier first where @p field holds a reference.
        void storeField(ValueId address, ValueId object, ValueId value, FieldAccess const& field);
        /// An array element's address: the array checked not null, then its index against its length.
        [[nodiscard]] ValueId elementAddress(ValueId array, ValueId index, FieldAccess const& element);
        /// testCast of @p reference against @p target, a reference type.
        [[nodiscard]] ValueId testCast(ValueId reference, binary::ValueType const& target);
        /// call_indirect's type check of a callee whose TypeId @p actual is not the expected type's @p
        /// expected
        /// (@p mismatch), where that type is not final (P20b): a cold block asks the CastSlow stub whether
        /// the callee's type is declared below it (D11), and traps IndirectCallTypeMismatch where not. A
        /// final type has no subtype, so an unequal TypeId traps at once, as before garbage collection.
        void checkCalleeSubtype(ValueId mismatch, ValueId actual, ValueId expected);

        /// A bulk array instruction of @p kind on the top of the stack (BulkArrayTable).
        void bulkArray(binary::Instruction const& instruction, intermediate::BulkArrayKind kind);

        // --- memories, tables, indirect calls
        [[nodiscard]] Outcome memoryInstruction(binary::Instruction const& instruction);
        void access(binary::Instruction const& instruction, MemoryAccessRow const& row);
        void memorySize(uint32_t memory);
        void tableGet(uint32_t table);
        void tableSet(uint32_t table);
        void tableSize(uint32_t table);
        void stubCall(binary::Instruction const& instruction, StubCallRow const& row);
        [[nodiscard]] ValueId guardedAccess(
            uint32_t memory, uint64_t offset, uint8_t size, AccessKind kind, ValueId index);

        // --- the threads proposal (Atomics.hpp)
        [[nodiscard]] bool isShared(uint32_t memory) const noexcept;
        void reloadSharedBounds();
        void reloadSharedBoundsBesides(std::optional<uint32_t> fresh);
        [[nodiscard]] ValueId memory0Bound();
        void settleContext();
        void atomicPoll();
        void atomicAccess(binary::Instruction const& instruction, binary::AtomicAccessRow const& row);
        void plainAtomicAccess(binary::AtomicAccessRow const& row,
                               uint32_t memory,
                               ValueId address,
                               std::span<ValueId const> values);
        [[nodiscard]] Outcome atomicStub(binary::Instruction const& instruction, AtomicStubRow const& stub);
        void atomicFence();
        [[nodiscard]] Outcome callIndirect(binary::Instruction const& instruction, CallFormRow const& form);
        [[nodiscard]] MemoryValues memoryValues(uint32_t memory);
        [[nodiscard]] Outcome checkTables(binary::Instruction const& instruction) const;
        [[nodiscard]] ValueId checkTable(uint32_t table, ValueId index, runtime::TrapCode code);
        [[nodiscard]] ValueId narrowed(ValueId value, binary::AddressType type);

        // --- control
        [[nodiscard]] Outcome open(ConstructKind kind, uint32_t index);
        void openTryTable(Frame& frame, binary::Instruction const& instruction);
        /// Pops the innermost construct, whose end was reached: a try_table's handler is no longer around.
        void popFrame();
        [[nodiscard]] Outcome openLoop(Frame& frame);
        void openIf(Frame& frame, uint32_t index, ValueId condition);
        void beginElse();
        [[nodiscard]] Outcome end();
        [[nodiscard]] Outcome seal();
        [[nodiscard]] Outcome branch(uint32_t depth);
        [[nodiscard]] Outcome branchIf(uint32_t index, uint32_t depth);
        [[nodiscard]] Outcome branchTable(binary::Instruction const& instruction);
        void emitReturn();
        [[nodiscard]] Outcome fillEdge(BlockId edge, uint32_t depth);
        /// fillEdge()'s edge itself, without keeping what the path after it knows of the stored countdown and
        /// the context values.
        [[nodiscard]] Outcome fillEdgeBlock(BlockId edge, uint32_t depth);
        /// A back edge's poll at LoopBackEdge, as @p poll says, then its jump to @p frame's header.
        void backEdge(Frame const& frame, BackEdgePoll poll);
        /// A landing pad's edge to the loop @p frame: a jump to the loop's exception back edge for the pad's
        /// poll, which prepareLandings() made and the first pad to take it fills: it polls and jumps to the
        /// header. Each pad stays a block of its own, whose moves the allocator places there, but no pad
        /// polls: a poll's out-of-line slow path keeps every caller-saved register, so a poll per pad would
        /// make the code grow with a try_table's calls times its clauses.
        [[nodiscard]] Outcome exceptionBackEdge(Frame& frame);
        [[nodiscard]] Outcome forwardEdge(Frame& frame,
                                          BranchKind kind,
                                          std::optional<ValueId> condition,
                                          std::optional<BlockId> continuation);
        [[nodiscard]] std::span<ValueId const> edgeArguments(Edge const& edge) const;
        void collectUnion();
        [[nodiscard]] ValueId endValue(Frame const& frame,
                                       std::span<ValueId const> arguments,
                                       std::size_t position) const;
        [[nodiscard]] uint64_t compareEnds(Frame const& frame);
        [[nodiscard]] bool everyEdgeStoredItsCountdown(Frame const& frame) const;
        void addMergeParameters(Frame const& frame,
                                BlockId label,
                                std::span<Type const> resultTypes,
                                std::span<RootReference const> resultRoots);
        void settleEdges(Frame const& frame, uint64_t parameters);
        void noteModification(uint32_t local, ValueId entry);
        void dropModifications(uint32_t begin);
        [[nodiscard]] uint32_t nextStamp() noexcept;
        [[nodiscard]] Outcome charge(uint64_t arguments);
        [[nodiscard]] uint32_t skipDeadCode(uint32_t index) noexcept;

        // --- helpers
        [[nodiscard]] Frame& frameAt(uint32_t depth) noexcept { return _frames[_frames.size() - 1 - depth]; }
        [[nodiscard]] std::span<Type const> paramTypes(Frame const& frame) const noexcept;
        [[nodiscard]] std::span<uint32_t const> setOf(Frame const& frame) const noexcept;
        [[nodiscard]] uint64_t widthOf(Frame const& frame, uint32_t values) const noexcept;
        [[nodiscard]] std::span<ValueId const> loopArguments(Frame const& frame);
        [[nodiscard]] BlockId labelOf(Frame& frame);
        [[nodiscard]] Outcome reserve(uint64_t operands, uint64_t immediates);
        [[nodiscard]] Outcome checkPools() const;
        [[nodiscard]] PoolEntries pools() const noexcept;
        void holdToCeiling() const noexcept;
        [[nodiscard]] Outcome checkBlockParameters(uint64_t count) const;
        [[nodiscard]] std::expected<void, CompileError> pushTypes(std::span<binary::ValueType const> types);
        [[nodiscard]] std::optional<binary::BranchLikelihood> hintAt(uint32_t index) noexcept;
        [[nodiscard]] ValueId emitValue(Operation operation,
                                        Type type,
                                        std::span<ValueId const> operands,
                                        std::span<uint64_t const> immediates = {});
        void emitEffect(Operation operation,
                        std::span<ValueId const> operands,
                        std::span<uint64_t const> immediates = {});
        [[nodiscard]] ValueId emitPoll(runtime::PollSite site, ValueId countdown);
        [[nodiscard]] ValueId constant(Type type, uint64_t bits);
        [[nodiscard]] ValueId zeroOf(Type type, binary::HeapType const& heap);
        void loadContext();
        /// The step countdown loaded again, alone: after a stub that only takes steps
        /// (StubContext::Countdown).
        void loadCountdown();
        void storeCountdown();
        void storeCountdownForTrap();
        /// Whether the execution state holds the live countdown: stored since it last changed.
        [[nodiscard]] bool holdsTheCountdown() const noexcept { return _storedCountdown == _context[0]; }
        void trapIf(ValueId condition, runtime::TrapCode code);
        [[nodiscard]] ValueId pop() noexcept;
        [[nodiscard]] std::span<ValueId const> top(uint32_t count) const noexcept;
        void switchTo(BlockId block) noexcept
        {
            _builder.switchTo(block);
            _memoryValues.clear(); // reused within a block only
            _heapBase.reset();
        }
        [[nodiscard]] BlockId createBlock(Hotness hotness = Hotness::Normal);
        /// Ends the current block with a jump to a new block, which it returns.
        [[nodiscard]] BlockId jumpToNewBlock();

        TranslationInput const& _input;
        binary::Module const& _module;
        binary::Function const& _code;
        binary::FuncType const& _type;
        std::span<binary::Instruction const> _body;
        LoopAssignments const& _assignments;
        uint32_t _functionIndex;
        uint64_t _frameCost;
        std::pmr::memory_resource& _memory;
        Function _function;
        /// The cancellation, as the function's growth polls it (Function::growAhead()).
        CancellationInterruption _interruption;
        intermediate::InterruptionPoll _growth; ///< The function's growth, polled every instruction read.
        Builder _builder;
        std::pmr::vector<ValueId> _stack;
        std::pmr::vector<ValueId> _locals;
        std::pmr::vector<Type> _localTypes;
        std::pmr::vector<Frame> _frames;
        std::pmr::vector<Type> _frameTypes;
        std::pmr::vector<RootReference>
            _frameRoots; ///< Per _frameTypes entry, whether a root (rootTypeOf()).
        std::pmr::vector<RootReference> _localRoots; ///< Per local, whether its type is a root's.
        std::pmr::vector<RootReference> _valueRoots; ///< Per value, whether it is a root.
        std::pmr::vector<ValueId> _roots;            ///< The current safepoint's roots.
        std::pmr::vector<Landing> _landings;         ///< The current safepoint's exception edges.
        std::pmr::vector<BranchTo> _landingTargets;  ///< Their targets, passing the locals.
        std::pmr::vector<ValueId> _savedLocals;      ///< The locals at the safepoint.
        std::pmr::vector<ValueId> _savedStack;       ///< The operand stack at the safepoint.
        std::pmr::vector<ValueId> _callResults;      ///< A safepoint call's results.
        std::pmr::vector<ValueId> _snapshots;
        std::pmr::vector<Edge> _edges;
        std::pmr::vector<ValueId> _arguments;
        std::pmr::vector<Merge> _merges;
        std::pmr::vector<uint32_t> _edgeList;     ///< The sealed end's edges.
        std::pmr::vector<Modification> _modified; ///< Every open construct's list, outermost first.
        std::pmr::vector<uint32_t> _modifiedAt;   ///< Per local, its innermost modification, or none.
        std::pmr::vector<PassedLocal> _passed;    ///< Every forward edge's locals.
        std::pmr::vector<UnionMember> _union;     ///< The sealed end's locals, each once.
        std::pmr::vector<uint32_t> _unionIndex;   ///< Per local of the union, its index in _union.
        std::pmr::vector<uint32_t> _differing;    ///< The union's differing locals, by index in _union.
        std::pmr::vector<uint32_t> _localStamps;  ///< Per local, the stamp of the scan that last saw it.
        std::pmr::vector<ValueId> _edgeScratch;   ///< One edge's values of the differing locals.
        std::pmr::vector<ValueId> _merged;        ///< The results and context values after the end.
        std::pmr::vector<Type> _resultScratch;
        std::pmr::vector<uint32_t> _edgeStamps; ///< Per depth, the br_table that last made its edge.
        std::pmr::vector<uint32_t> _edgeBlocks; ///< Per depth, that edge's block.
        std::pmr::vector<uint32_t> _edgeDepths; ///< The current br_table's distinct depths.
        /// The memories but memory 0 whose base and bound the current block has, by memory index: cleared at
        /// every block's start and after every call or stub, so that each value dominates its uses.
        std::pmr::map<uint32_t, MemoryValues> _memoryValues;
        /// The context values; memory 0's bound may be StaleBound, loaded at its next use (memory0Bound()).
        std::array<ValueId, MemoryContextValues> _context {};
        uint32_t _contextCount;
        std::optional<ValueId> _storedCountdown; ///< The countdown the execution state holds, if known.
        std::array<std::optional<ValueId>, intermediate::TypeTable.size()> _zeros {};
        std::array<std::optional<ValueId>, std::to_underlying(binary::AbstractHeapType::None) + 1> _nulls {};
        /// The GC heap's base in the current block, since its last safepoint (heapBase()).
        std::optional<ValueId> _heapBase;
        /// Whether the function reaches the GC heap: then every loop has the heap's base loaded ahead of it
        /// (openLoop()).
        HeapUse _heapUse = heapUseOf(_body);
        /// Per struct type index, its fields' offsets, worked out once (fieldOf()).
        std::pmr::map<uint32_t, std::pmr::vector<uint32_t>> _fieldOffsets;
        std::span<binary::BranchHint const> _hints;
        std::size_t _hintCursor = 0;
        ExceptionSites _sites;                     ///< Whether the calls are safepoints.
        uint32_t _innermostHandler = NoHandler;    ///< The innermost try_table with clauses around.
        uint64_t _exceptionEdges = 0;              ///< Charged against CompileLimits::maxExceptionEdges.
        uint64_t _stackMapSlots = 0;               ///< Charged against CompileLimits::maxStackMapSlots.
        binary::FuncType const* _callee = nullptr; ///< The type of the call being translated.
        Reach _reach = Reach::Reachable;
        uint32_t _nextOrdinal = 0;
        uint32_t _lastScope = 0;                 ///< The last Frame::scope given out.
        std::pmr::vector<NonNullProof> _nonNull; ///< Per value, its proof; up to the last value proved.
        uint32_t _tableStamp = 0;
        uint32_t _stamp = 0;
        uint64_t _branchArguments = 0; ///< Charged against CompileLimits::maxBranchArguments.
        uint64_t _unitsRead = 0;       ///< The WebAssembly instructions and br_table labels read so far.
        uint64_t _nextCancellationPoll =
            0; ///< The units of work (IR instructions and units read) of the next poll.
        /// The latest reservation's ceiling, held where the build enforces it (TranslationCeilingCheck).
        ReservationCeiling _ceiling { PoolEntries {}, PoolEntries {} };
    };

    Translation::Translation(TranslationInput const& input,
                             LoopAssignments const& assignments,
                             std::pmr::memory_resource& memory):
        _input { input },
        _module { input.module.module() },
        _code { _module.code[input.codeIndex] },
        _type { _module.funcType(_module.functions[input.codeIndex]) },
        _body { _code.body },
        _assignments { assignments },
        _functionIndex { input.index.importedFunctionCount() + input.codeIndex },
        _frameCost { input.module.frameCost(input.codeIndex) },
        _memory { memory },
        _function { memory },
        _interruption { input.cancellation },
        _growth { &_interruption },
        _builder { _function },
        _stack(&memory),
        _locals(&memory),
        _localTypes(&memory),
        _frames(&memory),
        _frameTypes(&memory),
        _frameRoots(&memory),
        _localRoots(&memory),
        _valueRoots(&memory),
        _roots(&memory),
        _landings(&memory),
        _landingTargets(&memory),
        _savedLocals(&memory),
        _savedStack(&memory),
        _callResults(&memory),
        _snapshots(&memory),
        _edges(&memory),
        _arguments(&memory),
        _merges(&memory),
        _edgeList(&memory),
        _modified(&memory),
        _modifiedAt(&memory),
        _passed(&memory),
        _union(&memory),
        _unionIndex(&memory),
        _differing(&memory),
        _localStamps(&memory),
        _edgeScratch(&memory),
        _merged(&memory),
        _resultScratch(&memory),
        _edgeStamps(&memory),
        _edgeBlocks(&memory),
        _edgeDepths(&memory),
        _memoryValues(&memory),
        _contextCount { input.index.memoryCount() > 0 ? static_cast<uint32_t>(MemoryContextValues) : 1U },
        _storedCountdown {},
        _fieldOffsets(&memory),
        // Every call is a safepoint where the compile says so, where the module uses exception handling, and
        // where objects are traced (P20 Decision D5: any callee may collect), as exceptionSitesFor() decides
        // it from the same features for a compile.
        _sites { input.exceptionSites == ExceptionSites::AtEveryCall
                         || input.tracedReferences == TracedReferences::ExceptionsAndObjects
                     ? ExceptionSites::AtEveryCall
                     : input.index.exceptionSites() },
        _nonNull(&memory)
    {
        // The hints of this function: a run of the module's, which are ordered by function.
        auto const& hints = _module.branchHints;
        auto const first = std::ranges::lower_bound(
            hints, _functionIndex, {}, [](binary::BranchHint const& hint) { return hint.function; });
        auto const last = std::ranges::upper_bound(
            first, hints.end(), _functionIndex, {}, [](binary::BranchHint const& hint) {
                return hint.function;
            });
        _hints = std::span { first, last };
    }

    std::expected<Function, CompileError> Translation::run()
    {
        if (auto entered = enter(); !entered)
            return std::unexpected { entered.error() };
        auto const& limits = _input.limits;
        auto index = uint32_t { 0 };
        while (index < _body.size())
        {
            if (auto const work = _function.instructionCount() + _unitsRead; work >= _nextCancellationPoll)
            {
                if (_input.cancellation.poll() == CancellationState::Cancelled)
                    return refusal(CompileErrorCode::Cancelled, _input.codeIndex);
                _nextCancellationPoll = work + CancellationInterval;
            }
            if (_function.growAhead(_growth) == intermediate::WalkControl::Stop)
                return refusal(CompileErrorCode::Cancelled, _input.codeIndex);
            if (_reach == Reach::Unreachable)
                index = skipDeadCode(index);
            auto const& instruction = _body[index];
            _unitsRead +=
                1 + (instruction.opcode == binary::Opcode::BrTable ? uint64_t { instruction.b } : 0);
            // Room for the instruction's fixed part, which it emits beyond what it reserves: the pools never
            // pass the cap, however many narrow instructions run between two wide. An instruction that
            // outran its reservation is refused here, at the next one (checkPools()).
            if (auto reserved = reserve(0, 0); !reserved)
                return std::unexpected { reserved.error() };
            if (auto translated = translateInstruction(index); !translated)
                return std::unexpected { translated.error() };
            if (_function.instructionCount() > limits.maxFunctionInstructions)
                return refusal(CompileErrorCode::TooManyInstructions,
                               _input.codeIndex,
                               _function.instructionCount(),
                               limits.maxFunctionInstructions);
            ++index;
        }
        Require(_frames.empty());
        // The last instruction's emission, which no next instruction's reservation checks.
        holdToCeiling();
        if (auto checked = checkPools(); !checked)
            return std::unexpected { checked.error() }; // uncovered(pool-backstop-never-fires)
        return std::move(_function);
    }

    uint32_t Translation::skipDeadCode(uint32_t index) noexcept
    {
        // Dead code runs to the innermost construct's else, while its then arm is translated, or to its end.
        auto const& frame = _frames.back();
        auto target = static_cast<uint32_t>(_body.size() - 1);
        if (frame.kind != ConstructKind::Function)
        {
            auto const& opening = _body[frame.bodyIndex];
            auto const hasElse = frame.kind == ConstructKind::If && opening.elseIndex != opening.endIndex;
            target = hasElse && frame.elseArm == ElseArm::Pending ? opening.elseIndex : opening.endIndex;
        }
        ISOLINE_INVARIANT(target >= index);
        _nextOrdinal = _assignments.firstAtOrAfter(target);
        return target;
    }

    Translation::Outcome Translation::enter()
    {
        // Before the entry's parameters, whose run is sized once to hold exactly them.
        if (auto reserved =
                reserve(_type.params.size() + _code.localCount, uint64_t { 2 } * _code.localCount);
            !reserved)
            return reserved;
        auto const entry = createBlock();
        _builder.reserveParameters(entry, _type.params.size());
        switchTo(entry);
        for (auto const& parameter: _type.params)
        {
            auto const type = irTypeOf(parameter, _input.codeIndex, _input.features);
            if (!type)
                return std::unexpected { type.error() };
            _locals.push_back(_builder.addParameter(entry, *type));
            _localTypes.push_back(*type);
            _localRoots.push_back(rootTypeOf(parameter));
            markRoot(_locals.back(), parameter);
        }

        // The callee's entry, in the reference's order: the poll, then the frame (depth, stack, native).
        emitEffect(Operation::PollStored, {}, std::array { immediateOf(runtime::PollSite::FunctionEntry) });
        emitEffect(Operation::EnterFrame, {}, std::array { _frameCost });
        loadContext();
        for (auto const& run: _code.locals)
        {
            auto const type = irTypeOf(run.type, _input.codeIndex, _input.features);
            if (!type)
                return std::unexpected { type.error() };
            auto const zero = zeroOf(*type, run.type.heap);
            _locals.insert(_locals.end(), run.count, zero);
            _localTypes.insert(_localTypes.end(), run.count, *type);
            _localRoots.insert(_localRoots.end(), run.count, rootTypeOf(run.type));
        }

        _modifiedAt.assign(_locals.size(), Unnumbered);
        _localStamps.assign(_locals.size(), 0);
        _unionIndex.assign(_locals.size(), 0);
        auto frame = Frame { .kind = ConstructKind::Function,
                             .bodyIndex = 0,
                             .typesBegin = 0,
                             .resultCount = static_cast<uint32_t>(_type.results.size()) };
        frame.scope = nextScope();
        if (auto pushed = pushTypes(_type.results); !pushed)
            return pushed;
        _frames.push_back(frame);
        return {};
    }

    Translation::Outcome Translation::translateInstruction(uint32_t index)
    {
        using binary::Opcode;
        auto const& instruction = _body[index];
        if (auto checked = checkOpcodeWithin(instruction.opcode, _input.codeIndex, _input.features); !checked)
            return checked;
        if (auto const form = callFormOf(instruction.opcode))
            return callOf(instruction, *form);
        switch (instruction.opcode)
        {
            case Opcode::Unreachable:
                storeCountdownForTrap();
                _builder.trap(runtime::TrapCode::Unreachable);
                _reach = Reach::Unreachable;
                return {};
            case Opcode::Nop: return {};
            case Opcode::Block: return open(ConstructKind::Block, index);
            case Opcode::TryTable: return open(ConstructKind::TryTable, index);
            case Opcode::Throw: return throwOf(instruction.a);
            case Opcode::ThrowRef: return throwReference();
            case Opcode::Loop: return open(ConstructKind::Loop, index);
            case Opcode::If: return open(ConstructKind::If, index);
            case Opcode::Else:
                if (_reach == Reach::Reachable)
                {
                    if (auto reserved = reserve(widthOf(_frames.back(), _frames.back().resultCount), 2);
                        !reserved)
                        return reserved;
                    if (auto passed = forwardEdge(_frames.back(), BranchKind::Jump, {}, {}); !passed)
                        return passed;
                }
                beginElse();
                return {};
            case Opcode::End: return end();
            case Opcode::Br: return branch(instruction.a);
            case Opcode::BrIf: return branchIf(index, instruction.a);
            case Opcode::BrTable: return branchTable(instruction);
            case Opcode::Return: return branch(static_cast<uint32_t>(_frames.size() - 1));
            case Opcode::Drop: std::ignore = pop(); return {};
            case Opcode::Select:
            case Opcode::SelectTyped: select(instruction); return {};
            case Opcode::LocalGet: _stack.push_back(_locals[instruction.a]); return {};
            case Opcode::LocalSet:
                noteModification(instruction.a, _locals[instruction.a]);
                _locals[instruction.a] = pop();
                return {};
            case Opcode::LocalTee:
                noteModification(instruction.a, _locals[instruction.a]);
                _locals[instruction.a] = _stack.back();
                return {};
            case Opcode::GlobalGet: {
                if (auto const* constant = _input.index.constantInitializer(instruction.a))
                    return numeric(*constant, *numericOperationOf(constant->opcode));
                auto const type =
                    irTypeOf(_input.index.globalType(instruction.a).type, _input.codeIndex, _input.features);
                if (!type)
                    return std::unexpected { type.error() };
                _stack.push_back(emitValue(Operation::LoadGlobal,
                                           *type,
                                           {},
                                           std::array { uint64_t { instruction.a }, immediateOf(*type) }));
                markRoot(_stack.back(), _input.index.globalType(instruction.a).type);
                return {};
            }
            case Opcode::GlobalSet: {
                // The cell's type, as global.get checks it: a Ref the compiler cannot represent never
                // reaches a cell either way.
                if (auto type = irTypeOf(
                        _input.index.globalType(instruction.a).type, _input.codeIndex, _input.features);
                    !type)
                    return std::unexpected { type.error() };
                auto const value = pop();
                emitEffect(
                    Operation::StoreGlobal, std::array { value }, std::array { uint64_t { instruction.a } });
                return {};
            }
            case Opcode::RefNull: {
                if (auto type = irTypeOf(instruction.type, _input.codeIndex, _input.features); !type)
                    return std::unexpected { type.error() };
                // Every engine holds a null as its hierarchy's bottom (runtime::nullReference()).
                _stack.push_back(
                    emitValue(Operation::RefNull,
                              Type::Ref,
                              {},
                              std::array { immediateOf(
                                  runtime::bottomOf(instruction.type.heap,
                                                    runtime::SectionKinds { .types = _module.types })
                                      .kind) }));
                return {};
            }
            case Opcode::RefIsNull: {
                auto const reference = pop();
                _stack.push_back(emitValue(Operation::RefIsNull, Type::I32, std::array { reference }));
                return {};
            }
            case Opcode::RefFunc:
                _stack.push_back(
                    emitValue(Operation::RefFunc, Type::Ref, {}, std::array { uint64_t { instruction.a } }));
                return {};
            case Opcode::RefAsNonNull:
                trapIf(emitValue(Operation::RefIsNull, Type::I32, std::array { _stack.back() }),
                       runtime::TrapCode::NullReference);
                proveNonNull(_stack.back());
                return {};
            case Opcode::BrOnNull: return branchOnNull(index, instruction.a);
            case Opcode::BrOnNonNull: return branchOnNonNull(index, instruction.a);
            case Opcode::MemorySize: memorySize(instruction.a); return {};
            case Opcode::AtomicFence: atomicFence(); return {};
            default: break;
        }
        if (isGarbageCollectionInstruction(instruction.opcode))
            return garbageCollection(index);
        if (auto const* stub = atomicStubOf(instruction.opcode))
        {
            if (stub->poll == StubPoll::Inline)
                atomicPoll();
            return atomicStub(instruction, *stub);
        }
        if (auto const* atomic = binary::atomicAccessOf(instruction.opcode))
        {
            atomicAccess(instruction, *atomic);
            return {};
        }
        if (auto checked = checkTables(instruction); !checked)
            return checked;
        if (instruction.opcode == Opcode::TableSize)
        {
            tableSize(instruction.a);
            return {};
        }
        if (auto const operation = numericOperationOf(instruction.opcode))
            return numeric(instruction, *operation);
        if (auto const vector = vectorInstructionOf(instruction.opcode, _input.mode))
            return vectorInstruction(instruction, *vector);
        return memoryInstruction(instruction);
    }

    Translation::Outcome Translation::numeric(binary::Instruction const& instruction, Operation operation)
    {
        auto const& row = intermediate::operationRow(operation);
        auto const count = intermediate::operandSignatureRow(row.operands).count;
        if (row.result == intermediate::ResultRule::Multiple)
            return wideNumeric(instruction, operation, count);
        auto const resultType = intermediate::fixedTypeOf(row.result);
        Require(resultType.has_value());
        if (row.immediates == intermediate::ImmediateSchema::Value)
        {
            _stack.push_back(emitValue(operation, *resultType, {}, std::array { instruction.c }));
            return {};
        }
        auto operands = std::array<ValueId, 2> {};
        std::ranges::copy(top(count), operands.begin());
        auto const used = std::span { operands }.first(count);
        auto const rule = numericRuleOf(operation);
        switch (rule.check)
        {
            case NumericCheck::None: break;
            case NumericCheck::ZeroDivisor:
            case NumericCheck::ZeroDivisorOrOverflow: checkDivision(rule.check, used[0], used[1]); break;
            case NumericCheck::Truncation: checkTruncation(operation, used[0]); break;
        }
        auto result = emitValue(operation, *resultType, used);
        if (rule.nan == NanResult::Canonicalized && _input.mode == runtime::ExecutionMode::Deterministic)
            result = emitValue(Operation::CanonicalizeNan, *resultType, std::array { result });
        _stack.resize(_stack.size() - count);
        _stack.push_back(result);
        return {};
    }

    Translation::Outcome Translation::vectorInstruction(binary::Instruction const& instruction,
                                                        VectorInstruction const& vector)
    {
        auto const& row = intermediate::operationRow(vector.operation);
        auto const count = intermediate::operandSignatureRow(row.operands).count;
        auto result = ValueId {};
        switch (vector.form)
        {
            case VectorForm::Operation: {
                auto const resultType = intermediate::fixedTypeOf(row.result);
                Require(resultType.has_value());
                result = emitValue(vector.operation, *resultType, top(count));
            }
            break;
            case VectorForm::Constant: {
                // Its sixteen bytes, lowest lane byte first: the low 64 bits, then the high ones.
                auto const constant = runtime::v128FromBytes(binary::v128LiteralOf(_module, instruction));
                result = emitValue(Operation::V128Const, Type::V128, {}, constant.lanes);
            }
            break;
            case VectorForm::Shuffle: {
                auto lanes = std::array<uint64_t, intermediate::VectorBytes> {};
                std::ranges::transform(binary::v128LiteralOf(_module, instruction),
                                       lanes.begin(),
                                       [](std::byte lane) { return std::to_integer<uint64_t>(lane); });
                result = emitValue(Operation::Shuffle, Type::V128, top(count), lanes);
            }
            break;
            case VectorForm::ExtractLane: {
                auto const kind = binary::signatureInfo(binary::opcodeInfo(instruction.opcode).signature)
                                      .resultKinds()
                                      .front();
                auto const type =
                    irTypeOf(binary::ValueType { .kind = kind }, _input.codeIndex, _input.features);
                Require(type.has_value()); // a lane is a number
                result = emitValue(Operation::ExtractLane,
                                   *type,
                                   top(count),
                                   std::array { uint64_t { instruction.lane },
                                                uint64_t { vector.size },
                                                immediateOf(vector.extension),
                                                immediateOf(*type) });
            }
            break;
            case VectorForm::ReplaceLane:
                result = emitValue(Operation::ReplaceLane,
                                   Type::V128,
                                   top(count),
                                   std::array { uint64_t { instruction.lane }, uint64_t { vector.size } });
                break;
            case VectorForm::Load:
            case VectorForm::LoadLane:
            case VectorForm::Store:
            case VectorForm::StoreLane: vectorAccess(instruction, vector); return {};
        }
        if (vector.canonicalized)
            result = emitValue(Operation::CanonicalizeNanVector,
                               Type::V128,
                               std::array { result },
                               std::array { immediateOf(*vector.canonicalized) });
        _stack.resize(_stack.size() - count);
        _stack.push_back(result);
        return {};
    }

    void Translation::vectorAccess(binary::Instruction const& instruction, VectorInstruction const& vector)
    {
        // As a scalar access (access()): checkMemory(index, base, bound) [memory, offset, size], then the
        // access of the address it returns. A lane's load or store and v128.store take a vector too.
        auto const memory = instruction.b;
        auto const offset = instruction.c;
        auto const value = vector.form == VectorForm::Load ? ValueId {} : pop();
        auto const index = pop();
        if (intermediate::staticEndOverflows(offset, vector.size))
        {
            // No index fits: a memory64 access past 2^64 - 1 traps, its operands evaluated.
            storeCountdownForTrap();
            _builder.trap(runtime::TrapCode::OutOfBoundsMemoryAccess);
            _reach = Reach::Unreachable;
            return;
        }
        auto const isStore = vector.form == VectorForm::Store || vector.form == VectorForm::StoreLane;
        auto const address =
            guardedAccess(memory, offset, vector.size, isStore ? AccessKind::Store : AccessKind::Load, index);
        auto const lane = uint64_t { instruction.lane };
        switch (vector.form)
        {
            case VectorForm::Load:
                _stack.push_back(emitValue(
                    Operation::LoadVector,
                    Type::V128,
                    std::array { address },
                    std::array { uint64_t { memory }, uint64_t { vector.size }, immediateOf(vector.load) }));
                return;
            case VectorForm::LoadLane:
                _stack.push_back(
                    emitValue(Operation::LoadLane,
                              Type::V128,
                              std::array { address, value },
                              std::array { uint64_t { memory }, uint64_t { vector.size }, lane }));
                return;
            case VectorForm::Store:
                emitEffect(Operation::Store,
                           std::array { address, value },
                           std::array { uint64_t { memory }, uint64_t { vector.size } });
                return;
            case VectorForm::StoreLane:
                emitEffect(Operation::StoreLane,
                           std::array { address, value },
                           std::array { uint64_t { memory }, uint64_t { vector.size }, lane });
                return;
            case VectorForm::Operation:          // uncovered(vector-access-of-another-form)
            case VectorForm::Constant:           // uncovered(vector-access-of-another-form)
            case VectorForm::Shuffle:            // uncovered(vector-access-of-another-form)
            case VectorForm::ExtractLane:        // uncovered(vector-access-of-another-form)
            case VectorForm::ReplaceLane: break; // uncovered(vector-access-of-another-form)
        }
        core::unreachable(); // uncovered(vector-access-of-another-form)
    } // uncovered(vector-access-of-another-form)

    Translation::Outcome Translation::wideNumeric(binary::Instruction const& instruction,
                                                  Operation operation,
                                                  uint32_t count)
    {
        // Its results are its instruction's, as the signature pushes them: a 128-bit value's low half, then
        // its high half. No check precedes it: wide arithmetic traps nowhere.
        _resultScratch.clear();
        for (auto const kind:
             binary::signatureInfo(binary::opcodeInfo(instruction.opcode).signature).resultKinds())
        {
            auto const type = irTypeOf(binary::ValueType { .kind = kind }, _input.codeIndex, _input.features);
            Require(type.has_value()); // a numeric result is a number
            _resultScratch.push_back(*type);
        }
        auto const results = _builder.emit(operation, _resultScratch, top(count));
        _stack.resize(_stack.size() - count);
        _stack.insert(_stack.end(), results.begin(), results.end());
        return {};
    }

    void Translation::checkDivision(NumericCheck check, ValueId lhs, ValueId rhs)
    {
        auto const& integer = checkOperationsOf(_function.typeOf(rhs));
        trapIf(emitValue(integer.isZero, Type::I32, std::array { rhs }),
               runtime::TrapCode::IntegerDivideByZero);
        if (check != NumericCheck::ZeroDivisorOrOverflow)
            return;
        auto const minimum = constant(integer.type, integer.minimum);
        auto const minusOne = constant(integer.type, integer.minusOne);
        auto const isMinimum = emitValue(integer.equal, Type::I32, std::array { lhs, minimum });
        auto const isMinusOne = emitValue(integer.equal, Type::I32, std::array { rhs, minusOne });
        trapIf(emitValue(Operation::I32And, Type::I32, std::array { isMinimum, isMinusOne }),
               runtime::TrapCode::IntegerOverflow);
    }

    void Translation::checkTruncation(Operation operation, ValueId operand)
    {
        auto const bounds = intermediate::truncationBoundsOf(operation);
        Require(bounds.has_value());
        auto const& floating = checkOperationsOf(_function.typeOf(operand));
        trapIf(emitValue(floating.equal, Type::I32, std::array { operand, operand }),
               runtime::TrapCode::InvalidConversionToInteger);
        auto const lower = constant(floating.type, bounds->lower);
        auto const upper = constant(floating.type, bounds->upper);
        auto const aboveLower = emitValue(floating.greater, Type::I32, std::array { operand, lower });
        auto const belowUpper = emitValue(floating.less, Type::I32, std::array { operand, upper });
        auto const inRange = emitValue(Operation::I32And, Type::I32, std::array { aboveLower, belowUpper });
        trapIf(emitValue(Operation::I32Eqz, Type::I32, std::array { inRange }),
               runtime::TrapCode::IntegerOverflow);
    }

    Translation::Outcome Translation::callOf(binary::Instruction const& instruction, CallFormRow const& form)
    {
        switch (form.callee)
        {
            case CalleeKind::Function: return call(instruction, form);
            case CalleeKind::Table: return callIndirect(instruction, form);
            case CalleeKind::Reference: break;
        }
        return callReference(instruction, form); // CalleeKind::Reference; -Wswitch holds a new kind to a case
    }

    Translation::Outcome Translation::call(binary::Instruction const& instruction, CallFormRow const& form)
    {
        auto const callee = instruction.a;
        // Before anything is stored or reserved for a callee: a context slot access has none.
        auto const slots = _input.contextSlots;
        if (auto const listed =
                std::ranges::lower_bound(slots, callee, {}, &runtime::ContextSlotImport::function);
            listed != slots.end() && listed->function == callee)
        {
            accessContextSlot(listed->access);
            // A tail call's results are this function's, on top of the stack as its return takes them.
            return form.ending == CallEnding::Tail ? branch(static_cast<uint32_t>(_frames.size() - 1))
                                                   : Outcome {};
        }
        auto const& type = _module.funcType(_input.index.functionType(callee));
        if (auto typed = calleeTypes(type); !typed)
            return typed;
        if (auto reserved = reserve(type.params.size() + type.results.size(), 0); !reserved)
            return reserved;
        auto const arguments = static_cast<uint32_t>(type.params.size());
        // The callee reads the countdown from the execution state: stored unless it holds this one already.
        if (_storedCountdown != _context[0])
            storeCountdown();
        auto const imported = callee < _input.index.importedFunctionCount();
        auto const operation = imported ? form.onImport : form.operation;
        auto const charge =
            !imported && chargesOnlyItsEntry(_module.code[callee - _input.index.importedFunctionCount()].body)
                ? CalleeCharge::EntryOnly
                : CalleeCharge::Unknown;
        if (auto ended = endCall(
                form, operation, top(arguments), std::array { uint64_t { callee } }, arguments, charge);
            !ended)
            return ended;
        // A defined callee polls at its entry, flag included, before it returns: a call at a loop's own level
        // covers every back edge translated after it in that loop.
        if (form.entryPoll == CalleeEntryPoll::WhenDefined && !imported
            && _frames.back().kind == ConstructKind::Loop)
            _frames.back().interruptCover = LoopInterruptCover::ByCallee;
        return {};
    }

    void Translation::accessContextSlot(runtime::ContextSlotAccess access)
    {
        auto const operation = contextSlotOperationOf(access);
        auto const slot = std::array { uint64_t { access.slot } };
        if (access.direction == runtime::ContextSlotDirection::Set)
        {
            emitEffect(operation, std::array { pop() }, slot);
            return;
        }
        auto const type = access.width == runtime::ContextSlotWidth::Bits32 ? Type::I32 : Type::I64;
        _stack.push_back(emitValue(operation, type, {}, slot));
    }

    Translation::Outcome Translation::endCall(CallFormRow const& form,
                                              Operation operation,
                                              std::span<ValueId const> operands,
                                              std::span<uint64_t const> immediates,
                                              uint32_t arguments,
                                              CalleeCharge charge)
    {
        if (form.ending == CallEnding::Tail)
        {
            // The reference's tailCall: every check of the callee has trapped or passed with the frame still
            // charged, the countdown stored before them (as for a call); then the frame is released and the
            // callee entered, whose FunctionEntry poll reads the stored countdown. Its results are this
            // function's.
            Require(holdsTheCountdown());
            emitEffect(Operation::LeaveFrame, {}, std::array { _frameCost });
            std::ignore = _builder.emit(operation, {}, operands, immediates);
            _stack.resize(_stack.size() - arguments);
            _reach = Reach::Unreachable;
            return {};
        }
        if (isSafepointing())
            return safepointCall(operation, operands, immediates, arguments, charge);
        auto const results = _builder.emit(operation, _resultScratch, operands, immediates);
        _stack.resize(_stack.size() - arguments);
        _stack.insert(_stack.end(), results.begin(), results.end());
        afterCall(charge);
        return {};
    }

    void Translation::afterCall(CalleeCharge charge)
    {
        _heapBase.reset(); // the callee may have collected (D5)
        if (charge == CalleeCharge::Unknown)
        {
            loadContext();
            return;
        }
        // The state holds the countdown the callee left, which this one is: no store needed before a next
        // call.
        _context[0] = emitValue(Operation::CountdownPastEntry, Type::I64, std::array { _context[0] });
        _storedCountdown = _context[0];
    }

    Translation::Outcome Translation::safepointCall(Operation operation,
                                                    std::span<ValueId const> operands,
                                                    std::span<uint64_t const> immediates,
                                                    uint32_t arguments,
                                                    CalleeCharge charge)
    {
        auto const site = collectRoots(arguments);
        if (!site)
            return std::unexpected { site.error() };
        auto const own = PoolEntries { .operands = uint64_t { operands.size() } + _resultScratch.size(),
                                       .immediates = immediates.size() };
        if (auto prepared = prepareLandings(own); !prepared)
            return prepared;
        auto const results = _builder.emitSafepoint(
            operation, _resultScratch, operands, immediates, *site, _roots, _landingTargets);
        _callResults.assign(results.begin(), results.end());
        if (!_landings.empty())
        {
            // Only the block's jump follows a call with exception edges: its pads and the jump are the
            // block's successors.
            auto const continuation = createBlock();
            _builder.jump(continuation, {});
            if (auto filled = fillLandings(); !filled)
                return filled;
            switchTo(continuation);
        }
        _stack.resize(_stack.size() - arguments);
        Require(_callee != nullptr);
        for (auto const [position, result]: core::views::enumerate(_callResults))
        {
            markRoot(result, _callee->results[static_cast<std::size_t>(position)]);
            _stack.push_back(result);
        }
        afterCall(charge);
        return {};
    }

    Translation::Outcome Translation::throwOf(uint32_t tag)
    {
        // The stub reads the payload and the countdown its sweep charges from the execution state: stored
        // unless it holds this one already. A safepoint whose roots exclude the payload, which the stub moves
        // into the exception (P5b Decision D16).
        auto const payload = static_cast<uint32_t>(_input.index.tagType(tag).params.size());
        if (_storedCountdown != _context[0])
            storeCountdown();
        auto const site = collectRoots(payload);
        if (!site)
            return std::unexpected { site.error() };
        if (auto prepared = prepareLandings(PoolEntries { .operands = payload, .immediates = 1 }); !prepared)
            return prepared;
        std::ignore = _builder.emitSafepoint(Operation::Throw,
                                             {},
                                             top(payload),
                                             std::array { uint64_t { tag } },
                                             *site,
                                             _roots,
                                             _landingTargets);
        if (auto filled = fillLandings(); !filled)
            return filled;
        _stack.resize(_stack.size() - payload);
        _reach = Reach::Unreachable;
        return {};
    }

    Translation::Outcome Translation::throwReference()
    {
        // As throw, of the exnref on top: the stub traps on a null.
        if (_storedCountdown != _context[0])
            storeCountdown();
        auto const site = collectRoots(1);
        if (!site)
            return std::unexpected { site.error() };
        if (auto prepared = prepareLandings(PoolEntries { .operands = 1, .immediates = 0 }); !prepared)
            return prepared;
        std::ignore =
            _builder.emitSafepoint(Operation::ThrowReference, {}, top(1), {}, *site, _roots, _landingTargets);
        if (auto filled = fillLandings(); !filled)
            return filled;
        std::ignore = pop();
        _reach = Reach::Unreachable;
        return {};
    }

    std::expected<SafepointSite, CompileError> Translation::collectRoots(uint32_t above)
    {
        // The reference's root set at the site (P3's exception-roots contract, P20 Decision D6's abstract
        // stack): every local, then every operand below the safepoint's own, each visited; the traced
        // references among them (rootTypeOf(): exnrefs, and objects and externrefs under garbage collection)
        // are read, dead ones included, the rest only counted. The allocator narrows them to the live ones
        // under RootPolicy::Live (SafepointRoots::MovingLive).
        Require(above <= _stack.size());
        _roots.clear();
        auto const below = std::span { _stack }.first(_stack.size() - above);
        for (auto const value: _locals)
            if (rootOf(value) == RootReference::Yes)
                _roots.push_back(value);
        for (auto const value: below)
            if (rootOf(value) == RootReference::Yes)
                _roots.push_back(value);
        // Each root is one slot of the safepoint's stack map (P5b Decision D16): the cap holds here, as the
        // roots are listed, rather than once every safepoint's slots are placed after code generation.
        if (!withinStackMapSlotCap(_stackMapSlots, _roots.size(), _input.limits))
            return refusal(CompileErrorCode::TooManyStackMapSlots,
                           _input.codeIndex,
                           _stackMapSlots + _roots.size(),
                           _input.limits.maxStackMapSlots);
        _stackMapSlots += _roots.size();
        auto const items = uint64_t { _locals.size() } + below.size();
        return SafepointSite { .opaqueCount = static_cast<uint32_t>(items - _roots.size()),
                               .labelDepth = static_cast<uint32_t>(_frames.size() - 1),
                               .handler = _innermostHandler };
    }

    Translation::Outcome Translation::prepareLandings(PoolEntries own)
    {
        // One exception edge per clause the site may unwind to in this function: the innermost try_table's
        // clauses first, each in order, then the next one out's (the handler records' parent chain, which
        // holds only try_tables with clauses, so the walk costs what the edges do).
        _landings.clear();
        _landingTargets.clear();
        auto const& handlers = _function.handlers();
        auto payloads = uint64_t { 0 };
        // A loop's exception back edge, made here by the first pad that needs it, within this reservation.
        auto backEdges = uint64_t { 0 };
        for (auto handler = _innermostHandler; handler != NoHandler; handler = handlers[handler].parent)
        {
            auto const& record = handlers[handler];
            auto const tryDepth = static_cast<uint32_t>(_frames.size() - 1 - record.labelDepth);
            auto const& frame = frameAt(tryDepth);
            Require(frame.kind == ConstructKind::TryTable && frame.handler == handler);
            auto const clauses = binary::catchClausesOf(_code, _body[frame.bodyIndex]);
            if (!withinEdgeCap(_exceptionEdges + _landings.size(), clauses.size(), _input.limits))
                return refusal(CompileErrorCode::TooManyExceptionEdges,
                               _input.codeIndex,
                               _exceptionEdges + _landings.size() + clauses.size(),
                               _input.limits.maxExceptionEdges);
            for (auto const& clause: clauses)
            {
                _landings.push_back(Landing { .tryDepth = tryDepth, .clause = clause });
                payloads +=
                    binary::catchesByTag(clause.kind) ? _input.index.tagType(clause.tag).params.size() : 0;
                if (auto& target = frameAt(tryDepth + 1 + clause.label); target.kind == ConstructKind::Loop)
                    if (auto& shared = target.exceptionBackEdges[std::to_underlying(
                            backEdgePollOf(_input.mode, _input.observerPolls, target.interruptCover))];
                        shared == Unnumbered)
                    {
                        shared = std::to_underlying(createBlock(Hotness::Cold));
                        backEdges += (2 * widthOf(target, target.paramCount)) + PadFixedPart;
                    }
            }
        }
        // The safepoint itself: its own operands and immediates, a root each, and its site's four immediates
        // (emitSafepoint()); each edge adds its arguments (the locals) and two immediates, reserved below.
        auto const site =
            PoolEntries { .operands = own.operands + _roots.size(), .immediates = own.immediates + 4 };
        if (_landings.empty())
            return reserve(site.operands, site.immediates);
        _exceptionEdges += _landings.size();
        auto const locals = uint64_t { _locals.size() };
        auto const edges = uint64_t { _landings.size() };
        if (auto checked = checkBlockParameters(locals); !checked)
            return checked;
        // Each edge passes the locals; its pad's own branch is charged as it is made (forwardEdge()).
        if (auto charged = charge(edges * locals); !charged)
            return charged;
        // Per edge: its arguments, its pad's parameters, and at most the locals again, the caught values
        // twice (read, then passed), the context values and the rest of a pad's fixed part. Per exception
        // back edge made: its parameters, its jump's arguments and its poll (exceptionBackEdge()).
        if (auto reserved =
                reserve(site.operands + (edges * ((3 * locals) + PadFixedPart)) + (2 * (payloads + edges))
                            + backEdges,
                        site.immediates + (edges * PadFixedPart) + (2 * (payloads + edges)) + backEdges);
            !reserved)
            return reserved;
        for (auto& landing: _landings)
        {
            landing.pad = createBlock(Hotness::Cold);
            _builder.reserveParameters(landing.pad, locals);
            for (auto const local: std::views::iota(std::size_t { 0 }, _locals.size()))
                markRoot(_builder.addParameter(landing.pad, _localTypes[local]), _localRoots[local]);
            _landingTargets.push_back(BranchTo { .block = landing.pad, .arguments = _locals });
        }
        return {};
    }

    Translation::Outcome Translation::fillLandings()
    {
        if (_landings.empty())
            return {};
        // Each pad starts from the state at the safepoint, which it changes as its own path: the locals (its
        // parameters), the stack (cut to its try_table's height, the caught values pushed), the context.
        _savedLocals.assign(_locals.begin(), _locals.end());
        _savedStack.assign(_stack.begin(), _stack.end());
        auto const stored = _storedCountdown;
        auto const context = _context;
        auto outcome = Outcome {};
        for (auto const& landing: _landings)
        {
            outcome = fillLanding(landing);
            _locals.assign(_savedLocals.begin(), _savedLocals.end());
            _stack.assign(_savedStack.begin(), _savedStack.end());
            _storedCountdown = stored;
            _context = context;
            if (!outcome)
                break;
        }
        return outcome;
    }

    Translation::Outcome Translation::fillLanding(Landing const& landing)
    {
        // The pad of one clause (P5b Decision D15): the caught values from ExecutionState::hostScratch, the
        // payload's then the exnref's, the context values loaded again (the unwinding left the countdown in
        // the state), then on to the clause's label as a branch from outside the try_table.
        switchTo(landing.pad);
        auto const parameters = _function.operands(_function.block(landing.pad).parameters);
        _locals.assign(parameters.begin(), parameters.end());
        _stack.resize(frameAt(landing.tryDepth).height);
        auto const payload = binary::catchesByTag(landing.clause.kind)
                                 ? std::span { _input.index.tagType(landing.clause.tag).params }
                                 : std::span<binary::ValueType const> {};
        auto const caught = [&](uint32_t cell, binary::ValueType const& type) {
            auto const irType = irTypeOf(type, _input.codeIndex, _input.features);
            Require(irType.has_value()); // the tag's type was checked where the tag is
            _stack.push_back(emitValue(
                Operation::CaughtValue, *irType, {}, std::array { uint64_t { cell }, immediateOf(*irType) }));
            markRoot(_stack.back(), type);
        };
        for (auto const [cell, type]: core::views::enumerate(payload))
            caught(static_cast<uint32_t>(cell), type);
        if (binary::handsReference(landing.clause.kind))
            caught(exceptionReferenceCell(payload), binary::ExnRef);
        loadContext();
        auto const depth = landing.tryDepth + 1 + landing.clause.label;
        if (auto& target = frameAt(depth); target.kind == ConstructKind::Loop)
            return exceptionBackEdge(target);
        return fillEdgeBlock(landing.pad, depth);
    }

    void Translation::markRoot(ValueId value, RootReference reference)
    {
        if (reference == RootReference::No)
            return;
        auto const index = std::size_t { std::to_underlying(value) };
        if (_valueRoots.size() <= index)
            _valueRoots.resize(std::max<std::size_t>(index + 1, _function.valueCount()), RootReference::No);
        // The function keeps the record for the verifier (ReferenceNotRooted), once per value.
        if (std::exchange(_valueRoots[index], reference) == RootReference::No)
            _function.markTraced(value);
    }

    RootReference Translation::rootOf(ValueId value) const noexcept
    {
        auto const index = std::size_t { std::to_underlying(value) };
        return index < _valueRoots.size() ? _valueRoots[index] : RootReference::No;
    }

    Translation::Outcome Translation::calleeTypes(binary::FuncType const& type)
    {
        // A callee's results into _resultScratch, its parameters checked: each a type the compiler compiles.
        _callee = &type;
        _resultScratch.clear();
        for (auto const& result: type.results)
        {
            auto const resultType = irTypeOf(result, _input.codeIndex, _input.features);
            if (!resultType)
                return std::unexpected { resultType.error() };
            _resultScratch.push_back(*resultType);
        }
        for (auto const& parameter: type.params)
            if (auto checked = irTypeOf(parameter, _input.codeIndex, _input.features); !checked)
                return std::unexpected { checked.error() };
        return {};
    }

    void Translation::select(binary::Instruction const& instruction)
    {
        auto const condition = pop();
        auto const second = pop();
        auto const first = pop();
        _stack.push_back(
            emitValue(Operation::Select, _function.typeOf(first), std::array { first, second, condition }));
        // Whether the result holds an exnref is its type's, a typed select's (an untyped one selects numbers
        // only), never one operand's: either may be a constant null that no root reads.
        if (instruction.opcode == binary::Opcode::SelectTyped)
            for (auto const& type: binary::selectTypesOf(_code, instruction))
                markRoot(_stack.back(), type);
    }

    Translation::Outcome Translation::memoryInstruction(binary::Instruction const& instruction)
    {
        if (auto const row = scalarAccessOf(instruction.opcode))
        {
            access(instruction, *row);
            return {};
        }
        // Every other instruction a compiled feature has is a stub's (MemoryTranslation's coverage test);
        // checkOpcode() refused those of a deferred one.
        auto const stub = stubCallOf(instruction.opcode);
        Require(stub.has_value());
        if (stub->tables == StubTables::Imported && instruction.a >= _input.index.importedTableCount())
        {
            // A defined table's element, inline.
            if (instruction.opcode == binary::Opcode::TableGet)
                tableGet(instruction.a);
            else
                tableSet(instruction.a);
            return {};
        }
        stubCall(instruction, *stub);
        return {};
    }

    void Translation::access(binary::Instruction const& instruction, MemoryAccessRow const& row)
    {
        // checkMemory(index, base, bound) [memory, offset, size], then a load or store of its address. The
        // index keeps the memory's address type: an I32's high half never reaches the address (GuardTable).
        auto const memory = instruction.b;
        auto const offset = instruction.c;
        // A store's value (only a store reads it); a plain id rather than an optional, which GCC 14's
        // -Wmaybe-uninitialized misreads across the switch below.
        auto const value = row.kind == AccessKind::Store ? pop() : ValueId {};
        auto const index = pop();
        if (intermediate::staticEndOverflows(offset, row.size))
        {
            // No index fits: a memory64 access past 2^64 - 1 traps, its operands evaluated.
            storeCountdownForTrap();
            _builder.trap(runtime::TrapCode::OutOfBoundsMemoryAccess);
            _reach = Reach::Unreachable;
            return;
        }
        auto const address = guardedAccess(memory, offset, row.size, row.kind, index);
        switch (row.kind)
        {
            case AccessKind::Load:
                _stack.push_back(emitValue(Operation::Load,
                                           row.type,
                                           std::array { address },
                                           std::array { uint64_t { memory },
                                                        uint64_t { row.size },
                                                        immediateOf(row.extension),
                                                        immediateOf(row.type) }));
                break;
            case AccessKind::Store:
                emitEffect(Operation::Store,
                           std::array { address, value },
                           std::array { uint64_t { memory }, uint64_t { row.size } });
                break;
        }
    }

    ValueId Translation::guardedAccess(
        uint32_t memory, uint64_t offset, uint8_t size, AccessKind kind, ValueId index)
    {
        auto const [base, bound] = memoryValues(memory);
        auto const immediates = std::array { uint64_t { memory }, offset, uint64_t { size } };
        auto const strategy = runtime::boundsStrategyFor(
            _input.boundsMode == BoundsMode::GuardPages ? std::optional { _input.layout } : std::nullopt,
            _input.index.memoryType(memory),
            runtime::MemoryAccess { .offset = offset,
                                    .size = size,
                                    .kind = kind == AccessKind::Store ? runtime::AccessKind::Store
                                                                      : runtime::AccessKind::Load },
            _input.storeAtomicity);
        // The strategy's guard, as its row says: its operation, and whether it compares against the bound.
        auto const& guard = intermediate::strategyGuardRowOf(strategy);
        // A trap site, either way: a check's trap path stores the countdown named to it, and an access that
        // may fault in the guard pages names it to the fault handler, which reads it from the register the
        // allocator keeps it in there (machine::MemoryOperand::countdown, FaultSite::stepCountdown).
        storeCountdownForTrap();
        auto const operands = std::array { index, base, bound };
        return emitValue(guard.operation,
                         Type::Pointer,
                         std::span { operands }.first(
                             guard.operands == intermediate::StrategyOperands::IndexBaseBound ? 3 : 2),
                         immediates);
    }

    void Translation::memorySize(uint32_t memory)
    {
        // The bound in pages: shifted by the page size's log2, none for a page of one byte.
        auto const& type = _input.index.memoryType(memory);
        auto size = memoryValues(memory).bound;
        if (isShared(memory))
        {
            // A sequentially consistent read of the length (D3), in the Atomic set: the other shared
            // memories' bounds are loaded again, and this one's bound is what it read.
            size = emitValue(Operation::SharedMemorySize, Type::I64, {}, std::array { uint64_t { memory } });
            reloadSharedBoundsBesides(memory);
            if (memory == 0)
                _context[std::to_underlying(ContextValue::Memory0Bound)] = size;
            else
                _memoryValues.insert_or_assign(
                    memory, MemoryValues { .base = memoryValues(memory).base, .bound = size });
        }
        if (type.pageSizeLog2 != 0)
            size = emitValue(Operation::I64ShrU,
                             Type::I64,
                             std::array { size, constant(Type::I64, uint64_t { type.pageSizeLog2 }) });
        _stack.push_back(narrowed(size, type.limits.addressType));
    }

    void Translation::tableGet(uint32_t table)
    {
        auto const index = pop();
        auto const element = checkTable(table, index, runtime::TrapCode::OutOfBoundsTableAccess);
        _stack.push_back(emitValue(
            Operation::LoadTableElement, Type::Ref, std::array { element }, tableElementImmediates(table)));
        markRoot(_stack.back(), _input.index.tableType(table).element);
    }

    void Translation::tableSet(uint32_t table)
    {
        auto const value = pop();
        auto const index = pop();
        auto const element = checkTable(table, index, runtime::TrapCode::OutOfBoundsTableAccess);
        emitEffect(
            Operation::StoreTableElement, std::array { element, value }, tableElementImmediates(table));
    }

    void Translation::tableSize(uint32_t table)
    {
        auto const size = emitValue(Operation::TableSize, Type::I64, {}, std::array { uint64_t { table } });
        _stack.push_back(narrowed(size, _input.index.tableType(table).limits.addressType));
    }

    void Translation::stubCall(binary::Instruction const& instruction, StubCallRow const& row)
    {
        // The indices as I32 constants, then the operands, an I32 zero-extended (RuntimeStub). The countdown
        // is stored before and reloaded after, every other context value too for a stub that may grow a
        // memory (StubContext).
        auto arguments = std::array<ValueId, MaxStubIndices + MaxStubOperands> {};
        auto count = std::size_t { 0 };
        auto const indices = std::to_array({ instruction.a, instruction.b });

        for (auto const index: std::span { indices }.first(indexCountOf(row.indices)))
            arguments[count++] = constant(Type::I32, uint64_t { index });
        for (auto const operand: top(row.operands))
            arguments[count++] = _function.typeOf(operand) == Type::I32
                                     ? emitValue(Operation::I64ExtendI32U, Type::I64, std::array { operand })
                                     : operand;
        _stack.resize(_stack.size() - row.operands);
        auto result = std::optional<Type> {};
        switch (row.result)
        {
            case StubResult::None: break;
            case StubResult::MemoryAddress:
            case StubResult::TableAddress: result = Type::I64; break;
            case StubResult::Reference: result = Type::Ref; break;
        }
        // A shared memory's bytes are reached in relaxed steps (D5): its row's shared stub, decided
        // statically.
        auto const isFirstShared = row.memories == StubMemories::First || row.memories == StubMemories::Both
                                       ? isShared(instruction.a)
                                       : false;
        auto const isSecondShared = row.memories == StubMemories::Second || row.memories == StubMemories::Both
                                        ? isShared(instruction.b)
                                        : false;
        auto const stub = isFirstShared || isSecondShared ? *row.sharedStub : row.stub;
        storeCountdown();
        auto const results =
            _builder.emit(Operation::CallStub,
                          result ? std::span<Type const> { &*result, 1 } : std::span<Type const> {},
                          std::span { arguments }.first(count),
                          std::array { immediateOf(stub) });
        // Read before loadContext() emits more; a plain id (a result row's stub has its one result), not an
        // optional, which GCC 14 at -O2 reads as maybe uninitialized (-Wmaybe-uninitialized).
        auto const value = results.empty() ? ValueId {} : results.front();
        // Countdown is the one narrowing of Reloaded; any other context, a new one too, reloads every value,
        // which is right after any stub. An if, not a switch: a switch's implicit default is a branch no
        // StubContext takes.
        if (row.context == StubContext::Countdown)
            loadCountdown();
        else
            loadContext();
        switch (row.result)
        {
            case StubResult::None: break;
            case StubResult::MemoryAddress:
                _stack.push_back(narrowed(value, _input.index.memoryType(instruction.a).limits.addressType));
                break;
            case StubResult::TableAddress:
                _stack.push_back(narrowed(value, _input.index.tableType(instruction.a).limits.addressType));
                break;
            case StubResult::Reference:
                _stack.push_back(value);
                markRoot(value, _input.index.tableType(instruction.a).element);
                break;
        }
    }

    Translation::Outcome Translation::callIndirect(binary::Instruction const& instruction,
                                                   CallFormRow const& form)
    {
        // The reference's order, all before the callee's FunctionEntry poll: the slot (UndefinedElement
        // past the table's end), a null one (UninitializedElement), its type (IndirectCallTypeMismatch),
        // read from its dispatch row. Both slot traps name the index. The row is the slot's own
        // (runtime::RefSlot), null exactly for a null reference: the word is never read.
        auto const typeIndex = instruction.a;
        auto const table = instruction.b;
        auto const& type = _module.funcType(typeIndex);
        if (auto typed = calleeTypes(type); !typed)
            return typed;
        if (auto checked = checkTables(instruction); !checked)
            return checked;
        if (auto reserved = reserve(type.params.size() + type.results.size() + 1, 0); !reserved)
            return reserved;
        auto const index = pop();
        // Stored once for the call, before its trap sites, which then store nothing.
        if (_storedCountdown != _context[0])
            storeCountdown();
        auto const rowOf = [&] {
            auto const slot = checkTable(table, index, runtime::TrapCode::UndefinedElement);
            return emitValue(Operation::LoadTableRow,
                             Type::Pointer,
                             std::array { slot, index },
                             std::array { uint64_t { table },
                                          uint64_t { runtime::RefSlot::layout().rowOffset },
                                          immediateOf(runtime::TrapCode::UninitializedElement) });
        };
        auto row = rowOf();
        auto const actual = emitValue(Operation::LoadDispatchType, Type::I32, std::array { row });
        auto const expected =
            emitValue(Operation::TypeId, Type::I32, {}, std::array { uint64_t { typeIndex } });
        auto const mismatch = emitValue(Operation::I32Ne, Type::I32, std::array { actual, expected });
        if (_module.types[typeIndex].finality == binary::Finality::Final)
            trapIf(mismatch, runtime::TrapCode::IndirectCallTypeMismatch);
        else
        {
            // The slow path's stub ends the row's guarded stretch (MemoryMotionTable): the call takes the row
            // checked anew, which no trap of it can fail now.
            checkCalleeSubtype(mismatch, actual, expected);
            row = rowOf();
        }
        auto const arguments = static_cast<uint32_t>(type.params.size());
        _arguments.clear();
        _arguments.push_back(row);
        auto const passed = top(arguments);
        _arguments.insert(_arguments.end(), passed.begin(), passed.end());
        // The countdown was stored before checkTable, the first trap site, and has not changed since.
        return endCall(form,
                       form.operation,
                       _arguments,
                       std::array { uint64_t { typeIndex }, uint64_t { table } },
                       arguments,
                       CalleeCharge::Unknown);
    }

    bool Translation::isShared(uint32_t memory) const noexcept
    {
        return _input.index.memoryType(memory).sharing == binary::Sharing::Shared;
    }

    void Translation::reloadSharedBounds()
    {
        reloadSharedBoundsBesides(std::nullopt);
    }

    void Translation::reloadSharedBoundsBesides(std::optional<uint32_t> fresh)
    {
        // The Atomic set's effect (D4): another agent's grow of a shared memory may be visible from here on,
        // so each shared memory's bound is read again before the next access that checks against it; its
        // base never moves. Memory 0's is a context value, marked stale here and loaded at its next use
        // (memory0Bound()); another memory's is loaded again at its next use in the block. The memory @p
        // fresh names, whose length the instruction itself just read, keeps that.
        if (_contextCount > 1 && isShared(0) && fresh != 0U)
            _context[std::to_underlying(ContextValue::Memory0Bound)] = StaleBound;
        std::erase_if(_memoryValues, [this, fresh](auto const& entry) {
            return entry.first != fresh && isShared(entry.first);
        });
    }

    ValueId Translation::memory0Bound()
    {
        // Loaded where it is next needed, not after every atomic, so that a spin loop of atomics loads
        // nothing (D4). That is as fresh as an eager load: a grow by another agent becomes visible to this
        // one only through a synchronizing operation (an atomic, memory.size, a call or, under an observer,
        // a schedule point), each of which marks the bound stale, and no such operation lies between the
        // load and the access that uses it. So the access checks against a bound read after the last
        // synchronizing operation on its path, as with the eager load, and a grow that only a later one
        // would show stays invisible to it either way.
        auto& bound = _context[std::to_underlying(ContextValue::Memory0Bound)];
        if (bound == StaleBound)
        {
            auto const& row = intermediate::ContextValueTable[std::to_underlying(ContextValue::Memory0Bound)];
            bound = emitValue(Operation::LoadContext,
                              row.type,
                              {},
                              std::array { immediateOf(row.value), immediateOf(row.type) });
        }
        return bound;
    }

    void Translation::settleContext()
    {
        // An edge passes its context values as arguments, so a stale bound is loaded on the edge: a block
        // parameter holds a value. Where nothing after the edge uses it, the parameter and the load go with
        // dead code (a spin loop's back edge, whose exit loads the bound again where it is used).
        if (_contextCount > 1)
            std::ignore = memory0Bound();
    }

    void Translation::atomicPoll()
    {
        // The Atomic poll before every threads instruction but a wait, when the store has an observer (D10):
        // a schedule point, after which the shared bounds are read again, so that an atomic's own bounds
        // check reads the bound after its poll (D4).
        if (!emitsPoll(runtime::PollSite::Atomic, _input.observerPolls))
            return;
        _context[0] = emitPoll(runtime::PollSite::Atomic, _context[0]);
        if (reloadsSharedBounds(runtime::PollSite::Atomic, _input.observerPolls))
            reloadSharedBounds();
    }

    void Translation::atomicAccess(binary::Instruction const& instruction, binary::AtomicAccessRow const& row)
    {
        // The operands, then the poll, then the checks in AtomicTrapOrderTable's order against the bound read
        // after the poll, then the access: sequentially consistent on a shared memory, plain on an unshared
        // one (D3), whose alignment check stays.
        auto const memory = instruction.b;
        auto const offset = instruction.c;
        auto const width = row.widthBytes;
        auto const operandCount = binary::atomicOperationRow(row.operation).valueOperands;
        auto values = std::array<ValueId, 2> {};
        for (auto const position: std::views::iota(uint8_t { 0 }, operandCount) | std::views::reverse)
            values[position] = pop();
        auto const index = pop();
        atomicPoll();
        auto const immediates = std::array { uint64_t { memory }, offset, uint64_t { width } };
        auto address = ValueId {};
        auto const [checks, count] = accessChecks();
        for (auto const check: std::span { checks }.first(count))
        {
            if (check == Operation::CheckAlignment)
            {
                storeCountdownForTrap();
                emitEffect(Operation::CheckAlignment, std::array { index }, immediates);
                continue;
            }
            if (intermediate::staticEndOverflows(offset, width))
            {
                // No index fits: a memory64 access past 2^64 - 1 traps, its other checks made.
                storeCountdownForTrap();
                _builder.trap(runtime::TrapCode::OutOfBoundsMemoryAccess);
                _reach = Reach::Unreachable;
                return;
            }
            // The bounds check, as the access's strategy guards it: in guard mode the access itself may be
            // the trap site, a fault in the guard pages or past a shared memory's committed length (D4).
            // Checked for alignment first, an atomic never straddles a page, so no store of it tears: it is
            // guarded as the least demanding access, a load.
            address = guardedAccess(memory, offset, width, AccessKind::Load, index);
        }
        auto const type = row.value.kind == binary::ValueKind::I64 ? Type::I64 : Type::I32;
        auto const operands = std::span { values }.first(operandCount);
        if (row.unshared == binary::UnsharedLowering::Plain && !isShared(memory))
        {
            plainAtomicAccess(row, memory, address, operands);
            return;
        }
        auto const operation = sharedOperationOf(row.operation);
        switch (row.operation)
        {
            case binary::AtomicOperation::Load:
                _stack.push_back(emitValue(operation,
                                           type,
                                           std::array { address },
                                           std::array { uint64_t { memory },
                                                        uint64_t { width },
                                                        immediateOf(intermediate::Extension::Zero),
                                                        immediateOf(type) }));
                break;
            case binary::AtomicOperation::Store:
                emitEffect(operation,
                           std::array { address, operands[0] },
                           std::array { uint64_t { memory }, uint64_t { width } });
                break;
            case binary::AtomicOperation::CompareExchange:
                _stack.push_back(
                    emitValue(operation,
                              type,
                              std::array { address, operands[0], operands[1] },
                              std::array { uint64_t { memory }, uint64_t { width }, immediateOf(type) }));
                break;
            case binary::AtomicOperation::Add:
            case binary::AtomicOperation::Sub:
            case binary::AtomicOperation::And:
            case binary::AtomicOperation::Or:
            case binary::AtomicOperation::Xor:
            case binary::AtomicOperation::Exchange:
                _stack.push_back(emitValue(operation,
                                           type,
                                           std::array { address, operands[0] },
                                           std::array { uint64_t { memory },
                                                        uint64_t { width },
                                                        immediateOf(row.operation),
                                                        immediateOf(type) }));
                break;
        }
        reloadSharedBounds();
    }

    void Translation::plainAtomicAccess(binary::AtomicAccessRow const& row,
                                        uint32_t memory,
                                        ValueId address,
                                        std::span<ValueId const> values)
    {
        // binary::UnsharedLowering::Plain: no other agent observes an unshared memory, so the access is plain
        // loads and stores of its width, a narrow one zero-extending what it reads and wrapping what it
        // writes.
        auto const type = row.value.kind == binary::ValueKind::I64 ? Type::I64 : Type::I32;
        auto const width = uint64_t { row.widthBytes };
        auto const store = [&](ValueId value) {
            emitEffect(
                Operation::Store, std::array { address, value }, std::array { uint64_t { memory }, width });
        };
        // What the access reads, pushed as its result: every operation but a store reads first.
        auto const loaded = [&] {
            auto const old = emitValue(Operation::Load,
                                       type,
                                       std::array { address },
                                       std::array { uint64_t { memory },
                                                    width,
                                                    immediateOf(intermediate::Extension::Zero),
                                                    immediateOf(type) });
            _stack.push_back(old);
            return old;
        };
        // What the bytes held, and the replacement written where they equal the expected value, wrapped to
        // the width as the bytes read are (Review Focus 4); else what they held, written back.
        auto const compareExchange = [&] {
            auto const old = loaded();
            auto expected = values[0];
            if (width < (type == Type::I64 ? uint64_t { 8 } : uint64_t { 4 }))
                expected =
                    emitValue(type == Type::I64 ? Operation::I64And : Operation::I32And,
                              type,
                              std::array { expected, constant(type, (uint64_t { 1 } << (8 * width)) - 1) });
            auto const isEqual = emitValue(type == Type::I64 ? Operation::I64Eq : Operation::I32Eq,
                                           Type::I32,
                                           std::array { old, expected });
            store(emitValue(Operation::Select, type, std::array { values[1], old, isEqual }));
        };
        switch (row.operation)
        {
            case binary::AtomicOperation::Store: store(values[0]); return;
            case binary::AtomicOperation::Load: loaded(); return;
            case binary::AtomicOperation::Exchange:
                loaded();
                store(values[0]);
                return;
            case binary::AtomicOperation::CompareExchange: compareExchange(); return;
            case binary::AtomicOperation::Add:
            case binary::AtomicOperation::Sub:
            case binary::AtomicOperation::And:
            case binary::AtomicOperation::Or:
            case binary::AtomicOperation::Xor: break;
        }
        auto const old = loaded();
        auto const operation = plainOperationOf(row.operation, type);
        Require(operation.has_value());
        store(emitValue(*operation, type, std::array { old, values[0] }));
    }

    Translation::Outcome Translation::atomicStub(binary::Instruction const& instruction,
                                                 AtomicStubRow const& stub)
    {
        auto const operands = stub.operands;
        // wait32, wait64 and notify run in their stub (D7): (memory, address, offset, operands...), an I32
        // among them zero-extended; the stub makes their checks in AtomicTrapOrderTable's order, a wait's
        // AtomicWait poll too. A stub reloads every context value after it, which a wait and a notify need:
        // both are in the Atomic set.
        auto const memory = instruction.b;
        auto arguments = std::array<ValueId, MaxAtomicStubArguments> {};
        auto const values = top(operands);
        arguments[0] = constant(Type::I32, uint64_t { memory });
        arguments[2] = constant(Type::I64, instruction.c);
        auto position = std::size_t { 1 };
        for (auto const value: values)
        {
            arguments[position] = _function.typeOf(value) == Type::I32
                                      ? emitValue(Operation::I64ExtendI32U, Type::I64, std::array { value })
                                      : value;
            position = position == 1 ? 3 : position + 1;
        }
        storeCountdown();
        auto const result = Type::I64;
        auto const own = std::span { arguments }.first(operands + AtomicStubImmediates);
        auto const immediates = std::array { immediateOf(stub.stub) };
        auto value = ValueId {};
        if (stub.suspension == StubSuspension::MaySuspend && isSafepointing())
        {
            // A wait may suspend its fiber while another of the store sweeps the exceptions: where calls are
            // sites, its call is one too, whose roots are those below its own operands. No edges: no
            // exception unwinds through a stub but a throw's.
            auto const site = collectRoots(operands);
            if (!site)
                return std::unexpected { site.error() };
            if (auto reserved = reserve(own.size() + 1 + _roots.size(), immediates.size() + 4); !reserved)
                return reserved;
            value = _builder
                        .emitSafepoint(Operation::CallStub,
                                       std::span<Type const> { &result, 1 },
                                       own,
                                       immediates,
                                       *site,
                                       _roots,
                                       {})
                        .front();
        }
        else
            value = _builder.emit(Operation::CallStub, std::span<Type const> { &result, 1 }, own, immediates)
                        .front();
        _stack.resize(_stack.size() - operands);
        loadContext();
        _stack.push_back(emitValue(Operation::I32WrapI64, Type::I32, std::array { value }));
        return {};
    }

    void Translation::atomicFence()
    {
        atomicPoll();
        emitEffect(Operation::Fence, {});
        reloadSharedBounds();
    }

    Translation::Outcome Translation::callReference(binary::Instruction const& instruction,
                                                    CallFormRow const& form)
    {
        // The reference's order, before the callee's FunctionEntry poll: a null reference traps
        // NullFunctionReference, which a reference proved not null here never does (nullnessOf()). Nothing
        // else is checked: the validator typed the reference, and the store issued its address (P5b Decision
        // D8).
        auto const typeIndex = instruction.a;
        auto const& type = _module.funcType(typeIndex);
        if (auto typed = calleeTypes(type); !typed)
            return typed;
        if (auto reserved = reserve(type.params.size() + type.results.size() + 1, 0); !reserved)
            return reserved;
        auto const reference = pop();
        // Stored once for the call, before its trap site, which then stores nothing.
        if (_storedCountdown != _context[0])
            storeCountdown();
        auto const row = emitValue(Operation::CheckFunctionReference,
                                   Type::Pointer,
                                   std::array { reference },
                                   std::array { immediateOf(runtime::TrapCode::NullFunctionReference),
                                                immediateOf(nullnessOf(reference)) });
        auto const arguments = static_cast<uint32_t>(type.params.size());
        _arguments.clear();
        _arguments.push_back(row);
        auto const passed = top(arguments);
        _arguments.insert(_arguments.end(), passed.begin(), passed.end());
        return endCall(form,
                       form.operation,
                       _arguments,
                       std::array { uint64_t { typeIndex } },
                       arguments,
                       CalleeCharge::Unknown);
    }

    Translation::Outcome Translation::branchOnNull(uint32_t index, uint32_t depth)
    {
        // Branches without the reference where it is null; falls through with it, non-null, where not.
        auto const reference = pop();
        _stack.push_back(emitValue(Operation::RefIsNull, Type::I32, std::array { reference }));
        auto outcome = branchIf(index, depth);
        _stack.push_back(reference);
        proveNonNull(reference);
        return outcome;
    }

    void Translation::proveNonNull(ValueId reference)
    {
        if (nullnessOf(reference) == intermediate::Nullness::NonNull)
            return;
        auto const slot = std::size_t { std::to_underlying(reference) };
        if (_nonNull.size() <= slot)
            _nonNull.resize(slot + 1);
        _nonNull[slot] = NonNullProof { .depth = static_cast<uint32_t>(_frames.size() - 1),
                                        .scope = _frames.back().scope };
    }

    intermediate::Nullness Translation::nullnessOf(ValueId reference) const noexcept
    {
        // A proof holds while the construct it was made in is open and in the same scope: its end, or an if's
        // else, is a point that paths without the proof reach.
        auto const slot = std::size_t { std::to_underlying(reference) };
        if (slot >= _nonNull.size())
            return intermediate::Nullness::MaybeNull;
        auto const& proof = _nonNull[slot];
        auto const holds = proof.depth < _frames.size() && _frames[proof.depth].scope == proof.scope;
        return holds ? intermediate::Nullness::NonNull : intermediate::Nullness::MaybeNull;
    }

    Translation::Outcome Translation::branchOnNonNull(uint32_t index, uint32_t depth)
    {
        // Branches with the reference, the label's last value, where it is not null; falls through without
        // it.
        auto const isNull = emitValue(Operation::RefIsNull, Type::I32, std::array { _stack.back() });
        _stack.push_back(emitValue(Operation::I32Eqz, Type::I32, std::array { isNull }));
        auto outcome = branchIf(index, depth);
        std::ignore = pop();
        return outcome;
    }

    MemoryValues Translation::memoryValues(uint32_t memory)
    {
        // Memory 0's are context values; another memory's are loaded once per block.
        if (memory == 0)
            return MemoryValues { .base = _context[std::to_underlying(ContextValue::Memory0Base)],
                                  .bound = memory0Bound() };
        if (auto const found = _memoryValues.find(memory); found != _memoryValues.end())
            return found->second;
        auto const immediates = std::array { uint64_t { memory } };
        auto const values =
            MemoryValues { .base = emitValue(Operation::MemoryBase, Type::Pointer, {}, immediates),
                           .bound = emitValue(Operation::MemoryBound, Type::I64, {}, immediates) };
        _memoryValues.emplace(memory, values);
        return values;
    }

    ValueId Translation::checkTable(uint32_t table, ValueId index, runtime::TrapCode code)
    {
        // A trap site: the countdown stored first.
        storeCountdownForTrap();
        return emitValue(Operation::CheckTable,
                         Type::Pointer,
                         std::array { index },
                         std::array { uint64_t { table }, immediateOf(code) });
    }

    Translation::Outcome Translation::checkTables(binary::Instruction const& instruction) const
    {
        // A table's elements travel as one-word Refs: its element type must be one the compiler compiles
        // (checkValueTypeWithin()), as a global's is where global.get meets it.
        auto const check = [this](uint32_t table) {
            return checkValueTypeWithin(
                _input.index.tableType(table).element, _input.codeIndex, _input.features);
        };
        switch (instruction.opcode)
        {
            case binary::Opcode::TableGet:
            case binary::Opcode::TableSet:
            case binary::Opcode::TableSize:
            case binary::Opcode::TableGrow:
            case binary::Opcode::TableFill: return check(instruction.a);
            case binary::Opcode::TableInit:
            case binary::Opcode::CallIndirect:
            case binary::Opcode::ReturnCallIndirect: return check(instruction.b);
            case binary::Opcode::TableCopy:
                return check(instruction.a).and_then([&] { return check(instruction.b); });
            default: return {};
        }
    }

    ValueId Translation::narrowed(ValueId value, binary::AddressType type)
    {
        // A 32-bit memory's or table's size is an I32, its I64's low half.
        if (type == binary::AddressType::I32)
            return emitValue(Operation::I32WrapI64, Type::I32, std::array { value });
        return value;
    }

    Translation::Outcome Translation::open(ConstructKind kind, uint32_t index)
    {
        auto const& instruction = _body[index];
        auto const blockType = instruction.blockType();
        auto params = std::span<binary::ValueType const> {};
        auto results = std::span<binary::ValueType const> {};
        switch (blockType.kind)
        {
            case binary::BlockType::Kind::Empty: break;
            case binary::BlockType::Kind::Value: results = std::span { &instruction.type, 1 }; break;
            case binary::BlockType::Kind::TypeIndex:
                params = _module.funcType(blockType.typeIndex).params;
                results = _module.funcType(blockType.typeIndex).results;
                break;
        }
        auto condition = std::optional<ValueId> {};
        if (kind == ConstructKind::If)
            condition = pop();
        auto frame = Frame { .kind = kind,
                             .bodyIndex = index,
                             .ordinal = kind == ConstructKind::Loop ? _nextOrdinal++ : Unnumbered,
                             .height = static_cast<uint32_t>(_stack.size() - params.size()),
                             .typesBegin = static_cast<uint32_t>(_frameTypes.size()),
                             .paramCount = static_cast<uint32_t>(params.size()),
                             .resultCount = static_cast<uint32_t>(results.size()),
                             .modifiedBegin = static_cast<uint32_t>(_modified.size()) };
        frame.scope = nextScope();
        if (auto pushed = pushTypes(params); !pushed)
            return pushed;
        if (auto pushed = pushTypes(results); !pushed)
            return pushed;
        _frames.push_back(frame);
        switch (kind)
        {
            case ConstructKind::Loop: return openLoop(_frames.back());
            case ConstructKind::If:
                if (auto reserved = reserve(uint64_t { frame.paramCount } + _contextCount, 8); !reserved)
                    return reserved;
                openIf(_frames.back(), index, *condition);
                return {};
            case ConstructKind::TryTable: openTryTable(_frames.back(), instruction); return {};
            case ConstructKind::Block:
            case ConstructKind::Function: return {};
        }
        return {}; // uncovered(construct-kind-without-case)
    }

    Translation::Outcome Translation::openLoop(Frame& frame)
    {
        auto const width = widthOf(frame, frame.paramCount);
        if (auto checked = checkBlockParameters(width); !checked)
            return checked;
        // The jump's arguments, then the header's parameters in a run sized once to hold exactly them.
        if (auto reserved = reserve(2 * width, 2); !reserved)
            return reserved;
        // The heap's base ahead of the loop, where the function reaches the heap: where no collection site
        // lies in the loop, the loop's own heapBases become this one (ShareHeapBases), and with it the
        // selector's checks of the arrays it reads; elsewhere dead code removes it.
        if (_heapUse == HeapUse::Reaches)
            std::ignore = heapBase();
        auto const header = createBlock();
        _builder.reserveParameters(header, width);
        _builder.jump(header, loopArguments(frame));
        switchTo(header);
        // Its parameters, in the merge order: the loop's params, its set, the context values. Each local
        // of the set differs from its value before the loop: a modification a branch out of it passes.
        auto const params = paramTypes(frame);
        for (auto const [position, type]: core::views::enumerate(params))
        {
            _stack[frame.height + position] = _builder.addParameter(header, type);
            markRoot(_stack[frame.height + position], _frameRoots[frame.typesBegin + position]);
        }
        for (auto const local: setOf(frame))
        {
            noteModification(local, _locals[local]);
            _locals[local] = _builder.addParameter(header, _localTypes[local]);
            markRoot(_locals[local], _localRoots[local]);
        }
        for (auto const position: std::views::iota(uint32_t { 0 }, _contextCount))
            _context[position] =
                _builder.addParameter(header, intermediate::ContextValueTable[position].type);
        _storedCountdown.reset();
        frame.label = std::to_underlying(header);
        return {};
    }

    void Translation::openIf(Frame& frame, uint32_t index, ValueId condition)
    {
        auto const hint = hintAt(index);
        auto const thenArm =
            createBlock(hint == binary::BranchLikelihood::Unlikely ? Hotness::Cold : Hotness::Normal);
        auto const elseArm =
            createBlock(hint == binary::BranchLikelihood::Likely ? Hotness::Cold : Hotness::Normal);
        // The state the else arm starts from: the params and the context values. Its locals are the if's
        // entry values, which its list of modifications records.
        frame.snapshotBegin = static_cast<uint32_t>(_snapshots.size());
        auto const params = top(frame.paramCount);
        _snapshots.insert(_snapshots.end(), params.begin(), params.end());
        _snapshots.insert(_snapshots.end(), _context.begin(), _context.begin() + _contextCount);
        frame.storedAtEntry = _storedCountdown;
        frame.elseBlock = std::to_underlying(elseArm);
        _builder.branch(condition, thenArm, {}, elseArm, {});
        switchTo(thenArm);
    }

    void Translation::openTryTable(Frame& frame, binary::Instruction const& instruction)
    {
        // Its handler record, when it has clauses: the labels open inside it, its own included, the handler
        // around it, and its clauses. One without clauses catches nothing and is a label only, so a
        // safepoint's walk over the handlers around it costs only what its exception edges do.
        frame.parentHandler = _innermostHandler;
        auto const clauses = binary::catchClausesOf(_code, instruction);
        if (clauses.empty())
            return;
        frame.handler = _function.addHandler(
            HandlerRecord { .labelDepth = static_cast<uint32_t>(_frames.size() - 1),
                            .parent = _innermostHandler,
                            .clausesBegin = static_cast<uint32_t>(_function.catches().size()),
                            .clausesCount = static_cast<uint32_t>(clauses.size()) });
        for (auto const& clause: clauses)
            _function.addCatch(CatchRecord { .kind = clause.kind, .tag = clause.tag });
        _innermostHandler = frame.handler;
    }

    void Translation::popFrame()
    {
        auto const& frame = _frames.back();
        if (frame.kind == ConstructKind::TryTable)
            _innermostHandler = frame.parentHandler;
        _frames.pop_back();
    }

    void Translation::beginElse()
    {
        auto& frame = _frames.back();
        Require(frame.kind == ConstructKind::If);
        dropModifications(frame.modifiedBegin);
        auto const snapshot = std::span { _snapshots }.subspan(frame.snapshotBegin);
        _stack.resize(frame.height);
        _stack.insert(_stack.end(), snapshot.begin(), snapshot.begin() + frame.paramCount);
        for (auto const value: std::views::iota(uint32_t { 0 }, _contextCount))
            _context[value] = snapshot[frame.paramCount + value];
        _storedCountdown = frame.storedAtEntry;
        frame.elseArm = ElseArm::Begun;
        frame.scope = nextScope(); // the then arm's proofs do not reach the else arm
        switchTo(BlockId { frame.elseBlock });
        _reach = Reach::Reachable;
    }

    Translation::Outcome Translation::end()
    {
        auto& frame = _frames.back();
        switch (frame.kind)
        {
            case ConstructKind::Function:
                if (_reach == Reach::Reachable)
                {
                    if (auto reserved = reserve(frame.resultCount, 0); !reserved)
                        return reserved;
                    emitReturn();
                }
                _frames.pop_back();
                _reach = Reach::Unreachable;
                return {};
            case ConstructKind::Loop: {
                // A loop's end is no label: its path goes on, its modifications become its parent's.
                auto const done = frame;
                if (_reach == Reach::Unreachable)
                {
                    dropModifications(done.modifiedBegin);
                    _stack.resize(done.height);
                }
                _frames.pop_back();
                _frameTypes.resize(done.typesBegin);
                _frameRoots.resize(done.typesBegin);
                return {};
            }
            case ConstructKind::If:
                if (frame.elseArm == ElseArm::Pending)
                {
                    // No else: the else arm passes the if's entry state to its end.
                    if (_reach == Reach::Reachable)
                    {
                        if (auto reserved = reserve(widthOf(frame, frame.resultCount), 2); !reserved)
                            return reserved;
                        if (auto passed = forwardEdge(frame, BranchKind::Jump, {}, {}); !passed)
                            return passed;
                    }
                    beginElse();
                }
                break;
            case ConstructKind::Block:
            case ConstructKind::TryTable: break;
        }
        return seal();
    }

    std::span<ValueId const> Translation::edgeArguments(Edge const& edge) const
    {
        // An edge's operands end with its arguments: its results, the locals it passed, the context values.
        auto const& instruction = _function.instruction(edge.instruction);
        auto const count = _function.immediates(instruction.immediates)[EdgeArgumentCount];
        return _function.operands(instruction.operands).last(static_cast<std::size_t>(count));
    }

    void Translation::collectUnion()
    {
        // Each local of the union, from the edges' own lists only, so that this costs what they passed,
        // which forwardEdge() charged: how many edges passed it, the first value and whether every one
        // passed that. An edge that did not pass a local passes its entry value, implicitly.
        auto const unionStamp = nextStamp();
        _union.clear();
        for (auto const index: _edgeList)
            for (auto const& passed:
                 std::span { _passed }.subspan(_edges[index].passedBegin, _edges[index].passedCount))
            {
                if (_localStamps[passed.local] != unionStamp)
                {
                    _localStamps[passed.local] = unionStamp;
                    _unionIndex[passed.local] = static_cast<uint32_t>(_union.size());
                    _union.push_back(
                        UnionMember { .local = passed.local, .entry = passed.entry, .first = passed.value });
                }
                auto& member = _union[_unionIndex[passed.local]];
                ++member.passedBy;
                if (passed.value != member.first)
                    member.merge = Merge::Differs;
            }
        for (auto& member: _union)
        {
            auto const isEverywhere = member.passedBy == _edgeList.size();
            if (!isEverywhere && member.first != member.entry)
                member.merge = Merge::Differs;
            member.merged = isEverywhere ? member.first : member.entry;
        }
    }

    ValueId Translation::endValue(Frame const& frame,
                                  std::span<ValueId const> arguments,
                                  std::size_t position) const
    {
        // A merge's ends are its results, then its context values: the first and last of an edge's arguments.
        auto const ends = std::size_t { frame.resultCount } + _contextCount;
        return position < frame.resultCount ? arguments[position]
                                            : arguments[arguments.size() - ends + position];
    }

    uint64_t Translation::compareEnds(Frame const& frame)
    {
        // The results and context values, a constant few per edge: compared with the first edge's.
        auto const ends = std::size_t { frame.resultCount } + _contextCount;
        auto const first = edgeArguments(_edges[_edgeList.front()]);
        _merges.assign(ends, Merge::Same);
        for (auto const index: std::span { _edgeList }.subspan(1))
        {
            auto const arguments = edgeArguments(_edges[index]);
            for (auto const position: std::views::iota(std::size_t { 0 }, ends))
                if (endValue(frame, arguments, position) != endValue(frame, first, position))
                    _merges[position] = Merge::Differs;
        }
        _merged.clear();
        for (auto const position: std::views::iota(std::size_t { 0 }, ends))
            _merged.push_back(endValue(frame, first, position));
        auto parameters = static_cast<uint64_t>(std::ranges::count(_merges, Merge::Differs));
        _differing.clear();
        for (auto const [index, member]: core::views::enumerate(_union))
            if (member.merge == Merge::Differs)
            {
                member.slot = static_cast<uint32_t>(_differing.size());
                _differing.push_back(static_cast<uint32_t>(index));
            }
        return parameters + _differing.size();
    }

    void Translation::addMergeParameters(Frame const& frame,
                                         BlockId label,
                                         std::span<Type const> resultTypes,
                                         std::span<RootReference const> resultRoots)
    {
        // In merge order: the results, the union's locals, the context values.
        auto const ends = std::size_t { frame.resultCount } + _contextCount;
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { frame.resultCount }))
            if (_merges[position] == Merge::Differs)
            {
                _merged[position] = _builder.addParameter(label, resultTypes[position]);
                markRoot(_merged[position], resultRoots[position]);
            }
        for (auto& member: _union)
            if (member.merge == Merge::Differs)
            {
                member.merged = _builder.addParameter(label, _localTypes[member.local]);
                markRoot(member.merged, _localRoots[member.local]);
            }
        for (auto const position: std::views::iota(std::size_t { frame.resultCount }, ends))
            if (_merges[position] == Merge::Differs)
                _merged[position] = _builder.addParameter(
                    label, intermediate::ContextValueTable[position - frame.resultCount].type);
    }

    void Translation::settleEdges(Frame const& frame, uint64_t parameters)
    {
        // Each edge passes the parameters' arguments only, in a run of its own: its differing results,
        // the entry value of each differing local unless its own list passed another, its differing
        // context values. This costs the parameters per edge, charged by seal(), and its own list.
        auto const ends = std::size_t { frame.resultCount } + _contextCount;
        for (auto const index: _edgeList)
        {
            auto const& current = _edges[index];
            auto const arguments = edgeArguments(current);
            _edgeScratch.clear();
            for (auto const member: _differing)
                _edgeScratch.push_back(_union[member].entry);
            for (auto const& passed: std::span { _passed }.subspan(current.passedBegin, current.passedCount))
                if (auto const& member = _union[_unionIndex[passed.local]]; member.merge == Merge::Differs)
                    _edgeScratch[member.slot] = passed.value;
            auto const& terminator = _function.instruction(current.instruction);
            _arguments.clear();
            if (terminator.operation == Operation::Branch)
                _arguments.push_back(_function.operands(terminator.operands)[0]);
            for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { frame.resultCount }))
                if (_merges[position] == Merge::Differs)
                    _arguments.push_back(arguments[position]);
            _arguments.insert(_arguments.end(), _edgeScratch.begin(), _edgeScratch.end());
            for (auto const position: std::views::iota(std::size_t { frame.resultCount }, ends))
                if (_merges[position] == Merge::Differs)
                    _arguments.push_back(endValue(frame, arguments, position));
            _builder.replaceOperands(current.instruction, _arguments);
            _function.immediates(_function.instruction(current.instruction).immediates)[EdgeArgumentCount] =
                parameters;
        }
    }

    Translation::Outcome Translation::seal()
    {
        auto fallthrough = Fallthrough::Absent;
        if (_reach == Reach::Reachable)
        {
            if (auto reserved = reserve(widthOf(_frames.back(), _frames.back().resultCount), 2); !reserved)
                return reserved;
            if (auto passed = forwardEdge(_frames.back(), BranchKind::Jump, {}, {}); !passed)
                return passed;
            fallthrough = Fallthrough::Present;
        }
        auto const frame = _frames.back();
        auto const resultTypes = std::pmr::vector<Type>(
            _frameTypes.begin() + frame.typesBegin + frame.paramCount,
            _frameTypes.begin() + frame.typesBegin + frame.paramCount + frame.resultCount,
            &_memory);
        auto const resultRoots = std::pmr::vector<RootReference>(
            _frameRoots.begin() + frame.typesBegin + frame.paramCount,
            _frameRoots.begin() + frame.typesBegin + frame.paramCount + frame.resultCount,
            &_memory);
        _frameTypes.resize(frame.typesBegin);
        _frameRoots.resize(frame.typesBegin);
        _snapshots.resize(frame.kind == ConstructKind::If ? frame.snapshotBegin : _snapshots.size());
        _stack.resize(frame.height);
        if (frame.edges == Unnumbered)
        {
            dropModifications(frame.modifiedBegin);
            popFrame();
            _reach = Reach::Unreachable; // no path reaches the end
            return {};
        }

        _edgeList.clear();
        auto edge = frame.edges;
        while (edge != Unnumbered)
        {
            _edgeList.push_back(edge);
            edge = _edges[edge].next;
        }
        collectUnion();
        auto const parameters = compareEnds(frame);
        // Read before settleEdges() rewrites the edges' arguments to the differing ones.
        auto const countdownStored = everyEdgeStoredItsCountdown(frame);
        if (auto checked = checkBlockParameters(parameters); !checked)
            return checked;
        if (auto charged = charge(parameters * _edgeList.size()); !charged)
            return charged;
        if (auto reserved = reserve(((parameters + 1) * _edgeList.size()) + parameters, 2); !reserved)
            return reserved;
        auto const label = BlockId { frame.label };
        _builder.reserveParameters(label, parameters);
        addMergeParameters(frame, label, resultTypes, resultRoots);
        settleEdges(frame, parameters);

        // The path after the end. A single edge that is the fallthrough leaves the path as it was: its
        // modifications become the parent's as they are. Otherwise the construct's are undone and the
        // merged locals that differ from their entry values are the parent's modifications.
        popFrame();
        switchTo(label);
        _stack.insert(_stack.end(), _merged.begin(), _merged.begin() + frame.resultCount);
        if (fallthrough == Fallthrough::Absent || _edgeList.size() != 1)
        {
            dropModifications(frame.modifiedBegin);
            for (auto const& member: _union)
            {
                if (member.merged == member.entry)
                    continue;
                noteModification(member.local, member.entry);
                _locals[member.local] = member.merged;
            }
        }
        for (auto const value: std::views::iota(uint32_t { 0 }, _contextCount))
            _context[value] = _merged[frame.resultCount + value];
        // Where every edge had stored the countdown it passes, the state holds the merged one: a store before
        // an access after the end (a faulting one's) would store what is there already.
        _storedCountdown = countdownStored ? std::optional { _context[0] } : std::nullopt;
        _reach = Reach::Reachable;
        return {};
    }

    bool Translation::everyEdgeStoredItsCountdown(Frame const& frame) const
    {
        return std::ranges::all_of(_edgeList, [&](uint32_t index) {
            auto const& edge = _edges[index];
            return edge.storedCountdown == endValue(frame, edgeArguments(edge), frame.resultCount);
        });
    }

    Translation::Outcome Translation::branch(uint32_t depth)
    {
        auto& frame = frameAt(depth);
        auto const values = frame.kind == ConstructKind::Loop ? frame.paramCount : frame.resultCount;
        if (auto reserved = reserve(widthOf(frame, values), 8); !reserved)
            return reserved;
        auto outcome = Outcome {};
        switch (frame.kind)
        {
            case ConstructKind::Function: emitReturn(); break;
            case ConstructKind::Loop: outcome = fillEdge(jumpToNewBlock(), depth); break;
            case ConstructKind::Block:
            case ConstructKind::If:
            case ConstructKind::TryTable: outcome = forwardEdge(frame, BranchKind::Jump, {}, {}); break;
        }
        _reach = Reach::Unreachable;
        return outcome;
    }

    Translation::Outcome Translation::branchIf(uint32_t index, uint32_t depth)
    {
        auto const condition = pop();
        auto& frame = frameAt(depth);
        auto const values = frame.kind == ConstructKind::Loop ? frame.paramCount : frame.resultCount;
        if (auto reserved = reserve(widthOf(frame, values), 12); !reserved)
            return reserved;
        auto const hint = hintAt(index);
        auto const continuation =
            createBlock(hint == binary::BranchLikelihood::Likely ? Hotness::Cold : Hotness::Normal);
        auto const takenHotness =
            hint == binary::BranchLikelihood::Unlikely ? Hotness::Cold : Hotness::Normal;
        auto outcome = Outcome {};
        if ((frame.kind == ConstructKind::Block || frame.kind == ConstructKind::If
             || frame.kind == ConstructKind::TryTable)
            && takenHotness == Hotness::Normal)
            outcome = forwardEdge(frame, BranchKind::Branch, condition, continuation);
        else
        {
            // A loop's back edge polls, a return leaves the frame, and a cold forward edge is a block of
            // its own: each in a block only the taken branch enters.
            auto const edge = createBlock(takenHotness);
            _builder.branch(condition, edge, {}, continuation, {});
            outcome = fillEdge(edge, depth);
        }
        switchTo(continuation);
        return outcome;
    }

    Translation::Outcome Translation::branchTable(binary::Instruction const& instruction)
    {
        auto const index = pop();
        auto const labels = binary::labelsOf(_code, instruction);
        // No target but the default: whatever the index, a branch to it. A switch of no cases would leave the
        // allocator an edge out of a block whose terminator reads a register.
        if (labels.size() == 1)
        {
            static_cast<void>(index);
            return branch(labels.front());
        }
        // One edge block per distinct target, made once however often the table names it.
        if (_edgeStamps.size() < _frames.size())
        {
            _edgeStamps.resize(_frames.size(), Unnumbered);
            _edgeBlocks.resize(_frames.size(), Unnumbered);
        }
        ++_tableStamp;
        _edgeDepths.clear();
        // The switch's one operand, its index (its targets take no arguments), then each edge block's: its
        // jump's or return's arguments, a loop's back-edge poll before its jump, and a stale bound's load
        // (EdgeSettle). Per distinct target, so a constant per edge is no fixed part of the instruction: a
        // thousand loops are a thousand polls.
        auto demand = uint64_t { 1 };
        for (auto const depth: labels)
            if (_edgeStamps[depth] != _tableStamp)
            {
                _edgeStamps[depth] = _tableStamp;
                _edgeDepths.push_back(depth);
                auto const& frame = frameAt(depth);
                demand +=
                    EdgeSettle
                    + (frame.kind == ConstructKind::Loop ? widthOf(frame, frame.paramCount) + LoopEdgePoll
                                                         : widthOf(frame, frame.resultCount));
            }
        if (auto reserved = reserve(demand, (2 * labels.size()) + (8 * _edgeDepths.size())); !reserved)
            return reserved;
        for (auto const depth: _edgeDepths)
            _edgeBlocks[depth] = std::to_underlying(createBlock());
        auto targets = std::pmr::vector<BranchTo>(&_memory);
        targets.reserve(labels.size() - 1);
        for (auto const depth: labels.first(labels.size() - 1))
            targets.push_back(BranchTo { .block = BlockId { _edgeBlocks[depth] } });
        _builder.switchOn(index, targets, BranchTo { .block = BlockId { _edgeBlocks[labels.back()] } });
        _reach = Reach::Unreachable;
        for (auto const depth: _edgeDepths)
            if (auto filled = fillEdge(BlockId { _edgeBlocks[depth] }, depth); !filled)
                return filled;
        return {};
    }

    Translation::Outcome Translation::fillEdge(BlockId edge, uint32_t depth)
    {
        // The edge is a path of its own: a countdown it stores (a return's) is not stored on the path that
        // goes on after it, whichever branch made the edge (br_if, br_table, br to a loop), and neither is a
        // context value it defines (a loop edge's poll, a forward edge's settled bound): defined in the edge
        // block, it dominates neither the continuation nor a sibling edge of the same br_table.
        auto const stored = _storedCountdown;
        auto const context = _context;
        auto const filled = fillEdgeBlock(edge, depth);
        _storedCountdown = stored;
        _context = context;
        return filled;
    }

    Translation::Outcome Translation::fillEdgeBlock(BlockId edge, uint32_t depth)
    {
        switchTo(edge);
        auto& frame = frameAt(depth);
        switch (frame.kind)
        {
            case ConstructKind::Function: emitReturn(); return {};
            case ConstructKind::Loop: {
                if (auto charged = charge(uint64_t { frame.paramCount } + setOf(frame).size()); !charged)
                    return charged;
                backEdge(frame, backEdgePollOf(_input.mode, _input.observerPolls, frame.interruptCover));
                return {};
            }
            case ConstructKind::Block:
            case ConstructKind::If:
            case ConstructKind::TryTable: return forwardEdge(frame, BranchKind::Jump, {}, {});
        }
        return {}; // uncovered(construct-kind-without-case)
    }

    void Translation::backEdge(Frame const& frame, BackEdgePoll poll)
    {
        // The edge's poll changes the context values on the edge only (fillEdge restores them). Its step is
        // always charged; its interrupt test only where no call covers the edge (BackEdgePolls.hpp).
        switch (poll)
        {
            case BackEdgePoll::InterruptAndCountdown:
                _context[0] = emitPoll(runtime::PollSite::LoopBackEdge, _context[0]);
                break;
            case BackEdgePoll::CountdownOnly:
                _context[0] = emitValue(Operation::PollCountdown,
                                        Type::I64,
                                        std::array { _context[0] },
                                        std::array { immediateOf(runtime::PollSite::LoopBackEdge) });
                break;
        }
        if (reloadsSharedBounds(runtime::PollSite::LoopBackEdge, _input.observerPolls))
            reloadSharedBounds();
        _builder.jump(BlockId { frame.label }, loopArguments(frame));
    }

    Translation::Outcome Translation::exceptionBackEdge(Frame& frame)
    {
        // The pad's jump passes what a branch to the header would (loopArguments()). Every pad that takes it
        // is a back edge taken once: the shared block's poll charges its step, as the pad's own did. The
        // block was made, and its contents reserved, with the safepoint's pads (prepareLandings()); the first
        // pad to jump to it fills it.
        if (auto charged = charge(uint64_t { frame.paramCount } + setOf(frame).size()); !charged)
            return charged;
        auto const poll = backEdgePollOf(_input.mode, _input.observerPolls, frame.interruptCover);
        auto const block = BlockId { frame.exceptionBackEdges[std::to_underlying(poll)] };
        auto const filled = !_function.block(block).instructions.empty();
        if (!filled)
            _builder.reserveParameters(block, widthOf(frame, frame.paramCount));
        _builder.jump(block, loopArguments(frame));
        if (filled)
            return {};
        // Its parameters, in the header's order (openLoop()): the loop's params, its set, the context values.
        // It changes the state as a path of its own, which fillLandings() restores after the pad.
        switchTo(block);
        _stack.resize(frame.height);
        for (auto const [position, type]: core::views::enumerate(paramTypes(frame)))
        {
            _stack.push_back(_builder.addParameter(block, type));
            markRoot(_stack.back(), _frameRoots[frame.typesBegin + position]);
        }
        for (auto const local: setOf(frame))
        {
            _locals[local] = _builder.addParameter(block, _localTypes[local]);
            markRoot(_locals[local], _localRoots[local]);
        }
        for (auto const position: std::views::iota(uint32_t { 0 }, _contextCount))
            _context[position] = _builder.addParameter(block, intermediate::ContextValueTable[position].type);
        _storedCountdown.reset();
        backEdge(frame, poll);
        return {};
    }

    Translation::Outcome Translation::forwardEdge(Frame& frame,
                                                  BranchKind kind,
                                                  std::optional<ValueId> condition,
                                                  std::optional<BlockId> continuation)
    {
        // The arguments: the results, the locals modified on this path since the construct's entry (the
        // lists of the construct and of every construct inside it, each local once, its entry value the
        // outermost list's), and the context values.
        auto const scanned = _modified.size() - frame.modifiedBegin;
        if (auto charged = charge(frame.resultCount + scanned); !charged)
            return charged;
        settleContext();
        _arguments.clear();
        auto const results = top(frame.resultCount);
        _arguments.insert(_arguments.end(), results.begin(), results.end());
        auto const passedBegin = static_cast<uint32_t>(_passed.size());
        auto const stamp = nextStamp();
        for (auto const& modification: std::span { _modified }.subspan(frame.modifiedBegin))
        {
            if (_localStamps[modification.local] == stamp)
                continue;
            _localStamps[modification.local] = stamp;
            auto const value = _locals[modification.local];
            _passed.push_back(
                PassedLocal { .local = modification.local, .value = value, .entry = modification.entry });
            _arguments.push_back(value);
        }
        _arguments.insert(_arguments.end(), _context.begin(), _context.begin() + _contextCount);
        auto const label = labelOf(frame);
        switch (kind)
        {
            case BranchKind::Jump: _builder.jump(label, _arguments); break;
            case BranchKind::Branch:
                // The taken target's arguments are the branch's last operands: the continuation takes none.
                _builder.branch(*condition, label, _arguments, *continuation, {});
                break;
        }
        _edges.push_back(Edge { .instruction = _function.instructionCount() - 1,
                                .passedBegin = passedBegin,
                                .passedCount = static_cast<uint32_t>(_passed.size() - passedBegin),
                                .next = frame.edges,
                                .storedCountdown = _storedCountdown });
        frame.edges = static_cast<uint32_t>(_edges.size() - 1);
        return {};
    }

    void Translation::noteModification(uint32_t local, ValueId entry)
    {
        auto const& innermost = _frames.back();
        auto const previous = _modifiedAt[local];
        if (previous != Unnumbered && previous >= innermost.modifiedBegin)
            return; // already in the innermost list
        _modifiedAt[local] = static_cast<uint32_t>(_modified.size());
        _modified.push_back(Modification { .local = local, .entry = entry, .previous = previous });
    }

    void Translation::dropModifications(uint32_t begin)
    {
        // Latest first, so that a local listed twice ends at its outermost entry value.
        while (_modified.size() > begin)
        {
            auto const& modification = _modified.back();
            _locals[modification.local] = modification.entry;
            _modifiedAt[modification.local] = modification.previous;
            _modified.pop_back();
        }
    }

    uint32_t Translation::nextStamp() noexcept
    {
        return ++_stamp;
    }

    Translation::Outcome Translation::charge(uint64_t arguments)
    {
        _branchArguments += arguments;
        if (_branchArguments > _input.limits.maxBranchArguments)
            return refusal(CompileErrorCode::TooManyBranchArguments,
                           _input.codeIndex,
                           _branchArguments,
                           _input.limits.maxBranchArguments);
        return {};
    }

    void Translation::emitReturn()
    {
        auto const results = _frames.front().resultCount;
        // The caller reads the countdown from the execution state: stored unless it holds this one already.
        if (_storedCountdown != _context[0])
            storeCountdown();
        emitEffect(Operation::LeaveFrame, {}, std::array { _frameCost });
        _builder.ret(top(results));
    }

    std::span<Type const> Translation::paramTypes(Frame const& frame) const noexcept
    {
        return std::span { _frameTypes }.subspan(frame.typesBegin, frame.paramCount);
    }

    std::span<uint32_t const> Translation::setOf(Frame const& frame) const noexcept
    {
        // Only a loop has a set: its edges pass it.
        ISOLINE_PRECONDITION(frame.ordinal != Unnumbered);
        return _assignments.locals(frame.ordinal);
    }

    uint64_t Translation::widthOf(Frame const& frame, uint32_t values) const noexcept
    {
        // A loop's edges pass its set; a forward edge at most the modifications listed since its entry.
        auto const locals =
            frame.kind == ConstructKind::Loop ? setOf(frame).size() : _modified.size() - frame.modifiedBegin;
        return uint64_t { values } + locals + _contextCount;
    }

    std::span<ValueId const> Translation::loopArguments(Frame const& frame)
    {
        settleContext();
        _arguments.clear();
        auto const stacked = top(frame.paramCount);
        _arguments.insert(_arguments.end(), stacked.begin(), stacked.end());
        for (auto const local: setOf(frame))
            _arguments.push_back(_locals[local]);
        _arguments.insert(_arguments.end(), _context.begin(), _context.begin() + _contextCount);
        return _arguments;
    }

    BlockId Translation::labelOf(Frame& frame)
    {
        if (frame.label == Unnumbered)
            frame.label = std::to_underlying(createBlock());
        return BlockId { frame.label };
    }

    Translation::Outcome Translation::checkPools() const
    {
        // The backstop: an append that outran its reservation took a pool past the cap. Pools only grow
        // while a function is translated, so the pools as they stand tell whether any append before did. The
        // same refusal as the reservation's, naming its check; a reservation short of what its emitter
        // appends is a defect the tests' sweeps require never to happen.
        auto const pooled = std::max(_function.operandPoolSize(), _function.immediatePoolSize());
        auto const limit = translationPoolCap(_input.limits);
        if (pooled <= limit)
            return {};
        // uncovered-begin(pool-backstop-never-fires)
        return refusal(CompileErrorCode::PoolTooLarge, _input.codeIndex, pooled, limit, PoolCheck::Backstop);
        // uncovered-end(pool-backstop-never-fires)
    }

    Translation::Outcome Translation::reserve(uint64_t operands, uint64_t immediates)
    {
        holdToCeiling();
        if (auto checked = checkPools(); !checked)
            return checked; // uncovered(pool-backstop-never-fires)
        auto const limit = translationPoolCap(_input.limits);
        auto const reserved =
            PoolEntries { .operands = operands + FixedEmission, .immediates = immediates + FixedEmission };
        auto const pooled = pools();
        auto const demand =
            std::max(pooled.operands + reserved.operands, pooled.immediates + reserved.immediates);
        if (demand > limit)
            return refusal(
                CompileErrorCode::PoolTooLarge, _input.codeIndex, demand, limit, PoolCheck::Reservation);
        if constexpr (TranslationCeilingCheck == CeilingCheck::Enforced)
            _ceiling = ReservationCeiling { pooled, reserved };
        return {};
    }

    PoolEntries Translation::pools() const noexcept
    {
        return PoolEntries { .operands = _function.operandPoolSize(),
                             .immediates = _function.immediatePoolSize() };
    }

    void Translation::holdToCeiling() const noexcept
    {
        // Every append since the latest reservation within what it reserved, whatever the pools' fill: a
        // construct that outran its reservation ends the process here, in the first test that drives it.
        if constexpr (TranslationCeilingCheck == CeilingCheck::Enforced)
            _ceiling.check(pools());
    }

    Translation::Outcome Translation::checkBlockParameters(uint64_t count) const
    {
        if (count > _input.limits.maxBlockParameters)
            return refusal(CompileErrorCode::TooManyBlockParameters,
                           _input.codeIndex,
                           count,
                           _input.limits.maxBlockParameters);
        return {};
    }

    std::expected<void, CompileError> Translation::pushTypes(std::span<binary::ValueType const> types)
    {
        for (auto const& type: types)
        {
            auto const irType = irTypeOf(type, _input.codeIndex, _input.features);
            if (!irType)
                return std::unexpected { irType.error() };
            _frameTypes.push_back(*irType);
            _frameRoots.push_back(rootTypeOf(type));
        }
        return {};
    }

    std::optional<binary::BranchLikelihood> Translation::hintAt(uint32_t index) noexcept
    {
        while (_hintCursor < _hints.size() && _hints[_hintCursor].instruction < index)
            ++_hintCursor;
        if (_hintCursor < _hints.size() && _hints[_hintCursor].instruction == index)
            return _hints[_hintCursor].likelihood;
        return std::nullopt;
    }

    ValueId Translation::emitValue(Operation operation,
                                   Type type,
                                   std::span<ValueId const> operands,
                                   std::span<uint64_t const> immediates)
    {
        return _builder.emit(operation, std::array { type }, operands, immediates)[0];
    }

    void Translation::emitEffect(Operation operation,
                                 std::span<ValueId const> operands,
                                 std::span<uint64_t const> immediates)
    {
        std::ignore = _builder.emit(operation, {}, operands, immediates);
    }

    /// A poll at @p site on @p countdown: the interrupt flag's address, then the poll on both.
    /// @return The countdown after the poll.
    ValueId Translation::emitPoll(runtime::PollSite site, ValueId countdown)
    {
        auto const flag = emitValue(Operation::InterruptFlagAddress, Type::Pointer, {});
        return emitValue(
            Operation::Poll, Type::I64, std::array { countdown, flag }, std::array { immediateOf(site) });
    }

    ValueId Translation::constant(Type type, uint64_t bits)
    {
        return emitValue(checkOperationsOf(type).constant, type, {}, std::array { bits });
    }

    ValueId Translation::zeroOf(Type type, binary::HeapType const& heap)
    {
        // One zero per type, one null per heap, defined in the entry block, which dominates every use.
        if (type == Type::Ref)
        {
            // A null as every engine holds it: its hierarchy's bottom (runtime::nullReference()).
            auto const bottom =
                runtime::bottomOf(heap, runtime::SectionKinds { .types = _module.types }).kind;
            auto& null = _nulls[std::to_underlying(bottom)];
            if (!null)
                null = emitValue(Operation::RefNull, Type::Ref, {}, std::array { immediateOf(bottom) });
            return *null;
        }
        auto& zero = _zeros[std::to_underlying(type)];
        if (!zero)
            zero = type == Type::V128
                       ? emitValue(Operation::V128Const, Type::V128, {}, std::array<uint64_t, 2> {})
                       : constant(type, 0);
        return *zero;
    }

    void Translation::loadContext()
    {
        _memoryValues.clear(); // a call or stub may have grown any memory
        _heapBase.reset();     // and a call or allocation may have collected (D5)
        for (auto const position: std::views::iota(uint32_t { 0 }, _contextCount))
        {
            auto const& row = intermediate::ContextValueTable[position];
            _context[position] = emitValue(Operation::LoadContext,
                                           row.type,
                                           {},
                                           std::array { immediateOf(row.value), immediateOf(row.type) });
        }
        _storedCountdown = _context[0];
    }

    void Translation::loadCountdown()
    {
        _heapBase.reset(); // a stub may have suspended the fiber while another collected
        auto const& row = intermediate::ContextValueTable[std::to_underlying(ContextValue::StepCountdown)];
        _context[0] = emitValue(Operation::LoadContext,
                                row.type,
                                {},
                                std::array { immediateOf(row.value), immediateOf(row.type) });
        _storedCountdown = _context[0];
    }

    void Translation::storeCountdown()
    {
        emitEffect(Operation::StoreContext,
                   std::array { _context[0] },
                   std::array { immediateOf(ContextValue::StepCountdown) });
        _storedCountdown = _context[0];
    }

    void Translation::storeCountdownForTrap()
    {
        // Stored only on the trap path: the trap sites after it in the block store the countdown it names as
        // they trap, and the state stays unstored for the calls, stubs and exits, which store it themselves.
        if (_storedCountdown != _context[0])
            emitEffect(Operation::TrapCountdown, std::array { _context[0] }, {});
    }

    void Translation::trapIf(ValueId condition, runtime::TrapCode code)
    {
        // A trap site: the countdown stored right before it, after its condition (intermediate::verify()).
        storeCountdownForTrap();
        emitEffect(Operation::TrapIf, std::array { condition }, std::array { immediateOf(code) });
    }

    ValueId Translation::pop() noexcept
    {
        ISOLINE_PRECONDITION(!_stack.empty());
        auto const value = _stack.back();
        _stack.pop_back();
        return value;
    }

    std::span<ValueId const> Translation::top(uint32_t count) const noexcept
    {
        ISOLINE_PRECONDITION(count <= _stack.size());
        return std::span { _stack }.last(count);
    }

    BlockId Translation::jumpToNewBlock()
    {
        auto const block = createBlock();
        _builder.jump(block, {});
        return block;
    }

    BlockId Translation::createBlock(Hotness hotness)
    {
        auto const block = _builder.createBlock();
        _function.block(block).hotness = hotness;
        return block;
    }

    ValueId Translation::heapBase()
    {
        // Loaded again after every safepoint: a collection may flip the semispaces or move the heap (D4).
        if (!_heapBase)
            _heapBase = emitValue(Operation::HeapBase, Type::Pointer, {});
        return *_heapBase;
    }

    void Translation::checkNotNull(ValueId reference, runtime::TrapCode code)
    {
        if (nullnessOf(reference) == intermediate::Nullness::NonNull)
            return;
        trapIf(emitValue(Operation::RefIsNull, Type::I32, std::array { reference }), code);
        proveNonNull(reference);
    }

    std::optional<uint64_t> Translation::inlineBytesOf(Operation operation,
                                                       uint32_t operands,
                                                       std::span<uint64_t const> immediates) const
    {
        auto const& composite = _module.types[immediates[0]].composite;
        auto bytes = uint64_t { 0 };
        if (operation == Operation::AllocateStruct)
            bytes = garbagecollection::layoutOf(composite).fixedBytes;
        else if (immediates[1] == immediateOf(intermediate::ArraySource::Fixed))
            bytes = garbagecollection::arrayBytes(garbagecollection::layoutOf(composite), operands);
        else
            return std::nullopt; // an array of a length the guest computes, or of a segment's
        if (bytes > InlineObjectBytes)
            return std::nullopt;
        return bytes;
    }

    std::optional<ValueId> Translation::reserveInline(Operation operation,
                                                      uint32_t operands,
                                                      std::span<uint64_t const> immediates)
    {
        if (auto const bytes = inlineBytesOf(operation, operands, immediates))
            return emitValue(Operation::ReserveObject, Type::Ref, {}, std::array { immediates[0], *bytes });
        if (operation != Operation::AllocateArray
            || (immediates[1] != immediateOf(intermediate::ArraySource::Fill)
                && immediates[1] != immediateOf(intermediate::ArraySource::Default)))
            return std::nullopt;
        // align8(header + length * element bytes) (arrayBytes()), in an i64 that a u32 length cannot wrap.
        auto const layout = garbagecollection::layoutOf(_module.types[immediates[0]].composite);
        Require(std::has_single_bit(layout.elementBytes));
        auto const length = emitValue(Operation::I64ExtendI32U, Type::I64, top(operands).last(1));
        auto const elements =
            layout.elementBytes == 1
                ? length
                : emitValue(
                      Operation::I64Shl,
                      Type::I64,
                      std::array { length,
                                   constant(Type::I64,
                                            static_cast<uint64_t>(std::countr_zero(layout.elementBytes))) });
        constexpr auto Alignment = uint64_t { garbagecollection::ObjectAlignment };
        auto const isAligned = layout.fixedBytes % Alignment == 0 && layout.elementBytes % Alignment == 0;
        auto bytes = emitValue(
            Operation::I64Add,
            Type::I64,
            std::array { elements,
                         constant(Type::I64, layout.fixedBytes + (isAligned ? 0 : Alignment - 1)) });
        if (!isAligned)
            bytes = emitValue(
                Operation::I64And, Type::I64, std::array { bytes, constant(Type::I64, ~(Alignment - 1)) });
        if (immediates[1] == immediateOf(intermediate::ArraySource::Fill))
        {
            // An array.new past runtime::InlineFillElements asks for more than the inline window ever holds,
            // so that reserveArray refuses it and the runtime fills it.
            auto const isLong =
                emitValue(Operation::I32GtU,
                          Type::I32,
                          std::array { top(operands).back(),
                                       constant(Type::I32, uint64_t { runtime::InlineFillElements }) });
            bytes = emitValue(
                Operation::Select,
                Type::I64,
                std::array {
                    constant(Type::I64, runtime::InlineAllocationWindowBytes + Alignment), bytes, isLong });
        }
        return emitValue(
            Operation::ReserveArray, Type::Ref, std::array { bytes }, std::array { immediates[0] });
    }

    void Translation::fillInline(ValueId reserved, ValueId length, ValueId value, FieldAccess const& element)
    {
        // for (index = 0; index < length; ++index): the index always within the length the header holds, so
        // checkArrayIndex never traps here, and nothing in the loop is a safepoint. The body loads the heap's
        // base itself, as every block does (switchTo()): a base is good only within its stretch, which a
        // block's merge of edges may end (MemoryStretches).
        auto const header = createBlock();
        auto const body = createBlock();
        auto const done = createBlock();
        auto const index = _builder.addParameter(header, Type::I32);
        _builder.jump(header, std::array { constant(Type::I32, 0) });
        switchTo(header);
        _builder.branch(
            emitValue(Operation::I32LtU, Type::I32, std::array { index, length }), body, {}, done, {});
        switchTo(body);
        auto const address = emitValue(
            Operation::CheckArrayIndex,
            Type::Pointer,
            std::array { heapBase(), reserved, index },
            std::array { uint64_t { element.size }, immediateOf(runtime::TrapCode::ArrayOutOfBounds) });
        storeField(address, reserved, value, element);
        _builder.jump(header,
                      std::array { emitValue(
                          Operation::I32Add, Type::I32, std::array { index, constant(Type::I32, 1) }) });
        switchTo(done);
    }

    void Translation::initializeInline(ValueId reserved,
                                       Operation operation,
                                       uint32_t operands,
                                       std::span<uint64_t const> immediates)
    {
        auto const type = static_cast<uint32_t>(immediates[0]);
        auto const base = heapBase();
        auto const word = [&](uint64_t offset, ValueId value) {
            emitEffect(Operation::StoreField,
                       std::array { base, reserved, value },
                       std::array { offset, uint64_t { sizeof(uint32_t) } });
        };
        auto const values = top(operands);
        if (operation != Operation::AllocateArray)
        {
            initializeStructInline(reserved, type, values);
            return;
        }
        word(garbagecollection::ObjectTypeIdOffset,
             emitValue(Operation::TypeId, Type::I32, {}, std::array { uint64_t { type } }));
        if (immediates[1] != immediateOf(intermediate::ArraySource::Fixed))
        {
            // array.new (value, length) and array.new_default (length): the window is zero, so a default
            // element needs no store unless it is a reference, whose null is its bottom's word (D2).
            auto const length = values.back();
            word(garbagecollection::ArrayLengthOffset, length);
            auto const& storage = std::get<binary::ArrayType>(_module.types[type].composite).element.storage;
            auto const element = fieldAccessOf(storage, garbagecollection::ArrayHeaderBytes);
            if (immediates[1] == immediateOf(intermediate::ArraySource::Fill))
                fillInline(reserved, length, values.front(), element);
            else if (element.reference == FieldReference::Yes)
            {
                auto const bottom =
                    runtime::bottomOf(element.value.heap, runtime::SectionKinds { .types = _module.types })
                        .kind;
                fillInline(reserved,
                           length,
                           emitValue(Operation::RefNull, Type::Ref, {}, std::array { immediateOf(bottom) }),
                           element);
            }
            return;
        }
        word(garbagecollection::ArrayLengthOffset, constant(Type::I32, operands));
        auto const& element = std::get<binary::ArrayType>(_module.types[type].composite).element;
        for (auto const [index, value]: core::views::enumerate(values))
        {
            auto const access = fieldAccessOf(
                element.storage,
                garbagecollection::ArrayHeaderBytes
                    + (static_cast<uint64_t>(index)
                       * garbagecollection::storageRowOf(garbagecollection::storageKindOf(element.storage))
                             .bytes));
            storeField(base, reserved, value, access);
        }
    }

    void Translation::initializeStructInline(ValueId reserved, uint32_t type, std::span<ValueId const> values)
    {
        auto const base = heapBase();
        auto const& fields = std::get<binary::StructType>(_module.types[type].composite).fields;
        auto offsets = garbagecollection::FieldOffsets {};
        auto accesses = std::vector<FieldAccess> {};
        accesses.reserve(fields.size());
        for (auto const& field: fields)
            accesses.push_back(
                fieldAccessOf(field.storage, offsets.next(garbagecollection::storageKindOf(field.storage))));
        // From the last field down, and the header last: the first store's bound check reaches the object's
        // end, so that a selector's per-object check (machine::Fact::ReachGrows) adds none for the later
        // ones.
        for (auto const index: std::views::iota(std::size_t { 0 }, accesses.size()) | std::views::reverse)
        {
            auto const& access = accesses[index];
            if (!values.empty())
                storeField(base, reserved, values[index], access);
            else if (access.reference == FieldReference::Yes)
            {
                // struct.new_default: a numeric default is the window's zero, a null its bottom's word (D2).
                auto const bottom =
                    runtime::bottomOf(access.value.heap, runtime::SectionKinds { .types = _module.types })
                        .kind;
                storeField(base,
                           reserved,
                           emitValue(Operation::RefNull, Type::Ref, {}, std::array { immediateOf(bottom) }),
                           access);
            }
        }
        emitEffect(
            Operation::StoreField,
            std::array { base,
                         reserved,
                         emitValue(Operation::TypeId, Type::I32, {}, std::array { uint64_t { type } }) },
            std::array { uint64_t { garbagecollection::ObjectTypeIdOffset }, uint64_t { sizeof(uint32_t) } });
    }

    Translation::Outcome Translation::allocate(Operation operation,
                                               uint32_t operands,
                                               std::span<uint64_t const> immediates)
    {
        // The allocation polls at PollSite::Allocation, charging its steps, and may collect (D5): the
        // countdown stored, the root set below its operands recorded, the context loaded again after.
        if (_storedCountdown != _context[0])
            storeCountdown();
        auto const site = collectRoots(operands);
        if (!site)
            return std::unexpected { site.error() };
        // Its operands, its result, a root each and its immediates, the site's four among them; and its
        // inline path's: a store of each operand, its header's, and the branch around it.
        auto const inlineValues =
            InlineAllocationValues
            + (operation == Operation::AllocateArray ? InlineFillValues : uint64_t { 0 });
        if (auto reserved = reserve((2 * uint64_t { operands }) + 1 + _roots.size() + inlineValues,
                                    immediates.size() + 4 + (2 * uint64_t { operands }) + inlineValues);
            !reserved)
            return reserved;
        // The inline fast path (P20b): where the heap's view has room, reserveObject places the object and
        // charges its steps, and its header and fields are written here; elsewhere the allocation's stub
        // runs, the safepoint, as it would without one. Both join with the object's Ref.
        auto join = std::optional<BlockId> {};
        auto joined = ValueId {};
        if (auto const inlined = reserveInline(operation, operands, immediates))
        {
            auto const reserved = *inlined;
            auto const fast = createBlock();
            auto const slow = createBlock(Hotness::Cold);
            join = createBlock();
            joined = _builder.addParameter(*join, Type::Ref);
            _builder.branch(
                emitValue(Operation::RefIsNull, Type::I32, std::array { reserved }), slow, {}, fast, {});
            switchTo(fast);
            initializeInline(reserved, operation, operands, immediates);
            _builder.jump(*join, std::array { reserved });
            switchTo(slow);
        }
        auto result = _builder.emitSafepoint(operation,
                                             std::array { Type::Ref },
                                             top(operands),
                                             immediates,
                                             SafepointSite { .opaqueCount = site->opaqueCount,
                                                             .labelDepth = site->labelDepth,
                                                             .handler = NoHandler },
                                             _roots,
                                             {})[0];
        if (join)
        {
            _builder.jump(*join, std::array { result });
            switchTo(*join);
            result = joined;
        }
        _stack.resize(_stack.size() - operands);
        _stack.push_back(result);
        // The new object is a root at every later safepoint it is live past (D6): a reference to its type.
        markRoot(result,
                 binary::ValueType { .kind = binary::ValueKind::Ref,
                                     .nullable = binary::Nullable::No,
                                     .heap = { .kind = binary::AbstractHeapType::Concrete,
                                               .typeIndex = static_cast<uint32_t>(immediates[0]) } });
        afterCall(CalleeCharge::Unknown);
        return {};
    }

    void Translation::loadField(ValueId address,
                                ValueId object,
                                FieldAccess const& field,
                                intermediate::Extension extension)
    {
        auto const isPacked = field.size < intermediate::typeRow(field.type).bytes;
        auto const value =
            emitValue(Operation::LoadField,
                      field.type,
                      std::array { address, object },
                      std::array { field.offset,
                                   uint64_t { field.size },
                                   immediateOf(isPacked ? extension : intermediate::Extension::Zero),
                                   immediateOf(field.type) });
        markRoot(value, field.value);
        _stack.push_back(value);
    }

    void Translation::storeField(ValueId address, ValueId object, ValueId value, FieldAccess const& field)
    {
        if (field.reference == FieldReference::Yes)
            emitEffect(Operation::WriteBarrier, std::array { object });
        emitEffect(Operation::StoreField,
                   std::array { address, object, value },
                   std::array { field.offset, uint64_t { field.size } });
    }

    ValueId Translation::elementAddress(ValueId array, ValueId index, FieldAccess const& element)
    {
        checkNotNull(array, runtime::TrapCode::NullArrayReference);
        auto const base = heapBase();
        storeCountdownForTrap(); // a trap site
        return emitValue(
            Operation::CheckArrayIndex,
            Type::Pointer,
            std::array { base, array, index },
            std::array { uint64_t { element.size }, immediateOf(runtime::TrapCode::ArrayOutOfBounds) });
    }

    ValueId Translation::testCast(ValueId reference, binary::ValueType const& target)
    {
        // A cast never rewrites the reference (D2): it tests its kind, its view and, for a concrete target,
        // its header's TypeId by the supertype display (D11).
        auto const isConcrete = target.heap.kind == binary::AbstractHeapType::Concrete;
        return emitValue(Operation::TestCast,
                         Type::I32,
                         std::array { heapBase(), reference },
                         std::array { immediateOf(target.heap.kind),
                                      uint64_t { isConcrete ? target.heap.typeIndex : 0 },
                                      immediateOf(target.nullable) });
    }

    void Translation::checkCalleeSubtype(ValueId mismatch, ValueId actual, ValueId expected)
    {
        auto const slow = createBlock(Hotness::Cold);
        auto const join = createBlock();
        _builder.branch(mismatch, slow, {}, join, {});
        switchTo(slow);
        // A leaf stub: it reads the store's displays alone, so the countdown stored for the call's trap
        // sites stays where it is.
        auto const arguments =
            std::array { emitValue(Operation::I64ExtendI32U, Type::I64, std::array { actual }),
                         emitValue(Operation::I64ExtendI32U, Type::I64, std::array { expected }) };
        auto const result = Type::I64;
        auto const isSubtype = _builder
                                   .emit(Operation::CallStub,
                                         std::span<Type const> { &result, 1 },
                                         arguments,
                                         std::array { immediateOf(RuntimeStub::CastSlow) })
                                   .front();
        trapIf(emitValue(Operation::I64Eqz, Type::I32, std::array { isSubtype }),
               runtime::TrapCode::IndirectCallTypeMismatch);
        _builder.jump(join, {});
        switchTo(join);
    }

    void Translation::bulkArray(binary::Instruction const& instruction, intermediate::BulkArrayKind kind)
    {
        // A stub that checks, polls at PollSite::BulkGranule and writes the heap (D5), but never collects:
        // the countdown stored before, the context loaded after. A reference array's write barrier stands
        // before it (D4).
        auto const& row = intermediate::BulkArrayTable[std::to_underlying(kind)];
        auto const operands = top(row.operands);
        auto const destination = operands.front();
        auto const& element = std::get<binary::ArrayType>(_module.types[instruction.a].composite).element;
        auto const references = kind == intermediate::BulkArrayKind::InitElement
                                || fieldAccessOf(element.storage, 0).reference == FieldReference::Yes;
        if (_storedCountdown != _context[0])
            storeCountdown();
        if (references)
            emitEffect(Operation::WriteBarrier, std::array { destination });
        auto const source =
            kind == intermediate::BulkArrayKind::Fill ? uint64_t { 0 } : uint64_t { instruction.b };
        // A numeric or packed array.copy copies inline where both ranges fit and it takes one granule
        // (copyArrayInline), charging the granule's step as the stub's poll would; the stub takes every
        // other, and every trap but a null's, which is trapped on here first, as the stub would. A reference
        // array keeps the stub, whose copy tells the barrier of each element (D4).
        auto join = std::optional<BlockId> {};
        if (kind == intermediate::BulkArrayKind::Copy && !references)
        {
            auto const copy = std::array { operands[0], operands[1], operands[2], operands[3], operands[4] };
            checkNotNull(copy[0], runtime::TrapCode::NullArrayReference);
            checkNotNull(copy[2], runtime::TrapCode::NullArrayReference);
            auto const copied =
                emitValue(Operation::CopyArrayInline,
                          Type::I32,
                          std::array { heapBase(), copy[0], copy[1], copy[2], copy[3], copy[4] },
                          std::array { uint64_t { instruction.a } });
            auto const slow = createBlock(Hotness::Cold);
            join = createBlock();
            _builder.branch(copied, *join, {}, slow, {});
            switchTo(slow);
        }
        emitEffect(Operation::BulkArray,
                   top(row.operands),
                   std::array { immediateOf(kind), uint64_t { instruction.a }, source });
        if (join)
        {
            _builder.jump(*join, {});
            switchTo(*join);
        }
        _stack.resize(_stack.size() - row.operands);
        afterCall(CalleeCharge::Unknown);
    }

    Translation::Outcome Translation::garbageCollection(uint32_t index)
    {
        using binary::Opcode;
        using intermediate::ArraySource;
        using intermediate::BulkArrayKind;
        using intermediate::Extension;
        auto const& instruction = _body[index];
        auto const structOf = [this](uint32_t type) -> binary::StructType const& {
            return std::get<binary::StructType>(_module.types[type].composite);
        };
        auto const elementOf = [this](uint32_t type) {
            auto const& array = std::get<binary::ArrayType>(_module.types[type].composite);
            return fieldAccessOf(array.element.storage, garbagecollection::ArrayHeaderBytes);
        };
        auto const fieldOf = [&](uint32_t type, uint32_t field) {
            auto const& fields = structOf(type).fields;
            auto [found, inserted] = _fieldOffsets.try_emplace(type);
            if (inserted)
            {
                // Each field's offset, worked out once per type (D3: declaration order, natural alignment).
                found->second.reserve(fields.size());
                auto offsets = garbagecollection::FieldOffsets {};
                for (auto const& each: fields)
                    found->second.push_back(offsets.next(garbagecollection::storageKindOf(each.storage)));
            }
            return fieldAccessOf(fields[field].storage, found->second[field]);
        };
        auto const arrayImmediates = [&](ArraySource source, uint32_t segment) {
            return std::array { uint64_t { instruction.a }, immediateOf(source), uint64_t { segment } };
        };
        switch (instruction.opcode)
        {
            case Opcode::StructNew:
                return allocate(Operation::AllocateStruct,
                                static_cast<uint32_t>(structOf(instruction.a).fields.size()),
                                std::array { uint64_t { instruction.a } });
            case Opcode::StructNewDefault:
                return allocate(Operation::AllocateStruct, 0, std::array { uint64_t { instruction.a } });
            case Opcode::ArrayNew:
                return allocate(Operation::AllocateArray, 2, arrayImmediates(ArraySource::Fill, 0));
            case Opcode::ArrayNewDefault:
                return allocate(Operation::AllocateArray, 1, arrayImmediates(ArraySource::Default, 0));
            case Opcode::ArrayNewFixed:
                return allocate(
                    Operation::AllocateArray, instruction.b, arrayImmediates(ArraySource::Fixed, 0));
            case Opcode::ArrayNewData:
                return allocate(
                    Operation::AllocateArray, 2, arrayImmediates(ArraySource::Data, instruction.b));
            case Opcode::ArrayNewElem:
                return allocate(
                    Operation::AllocateArray, 2, arrayImmediates(ArraySource::Element, instruction.b));
            case Opcode::StructGet:
            case Opcode::StructGetS:
            case Opcode::StructGetU: {
                auto const object = pop();
                checkNotNull(object, runtime::TrapCode::NullStructReference);
                loadField(heapBase(),
                          object,
                          fieldOf(instruction.a, instruction.b),
                          instruction.opcode == Opcode::StructGetS ? Extension::Sign : Extension::Zero);
                return {};
            }
            case Opcode::StructSet: {
                auto const value = pop();
                auto const object = pop();
                checkNotNull(object, runtime::TrapCode::NullStructReference);
                storeField(heapBase(), object, value, fieldOf(instruction.a, instruction.b));
                return {};
            }
            case Opcode::ArrayGet:
            case Opcode::ArrayGetS:
            case Opcode::ArrayGetU: {
                auto const element = elementOf(instruction.a);
                auto const position = pop();
                auto const array = pop();
                loadField(elementAddress(array, position, element),
                          array,
                          element,
                          instruction.opcode == Opcode::ArrayGetS ? Extension::Sign : Extension::Zero);
                return {};
            }
            case Opcode::ArraySet: {
                auto const element = elementOf(instruction.a);
                auto const value = pop();
                auto const position = pop();
                auto const array = pop();
                storeField(elementAddress(array, position, element), array, value, element);
                return {};
            }
            case Opcode::ArrayLen: {
                auto const array = pop();
                checkNotNull(array, runtime::TrapCode::NullArrayReference);
                _stack.push_back(
                    emitValue(Operation::ArrayLength, Type::I32, std::array { heapBase(), array }));
                return {};
            }
            case Opcode::ArrayFill: bulkArray(instruction, BulkArrayKind::Fill); return {};
            case Opcode::ArrayCopy: bulkArray(instruction, BulkArrayKind::Copy); return {};
            case Opcode::ArrayInitData: bulkArray(instruction, BulkArrayKind::InitData); return {};
            case Opcode::ArrayInitElem: bulkArray(instruction, BulkArrayKind::InitElement); return {};
            case Opcode::RefTest:
            case Opcode::RefTestNull: {
                auto const reference = pop();
                _stack.push_back(testCast(reference, instruction.type));
                return {};
            }
            case Opcode::RefCast:
            case Opcode::RefCastNull: {
                auto const test = testCast(_stack.back(), instruction.type);
                trapIf(emitValue(Operation::I32Eqz, Type::I32, std::array { test }),
                       runtime::TrapCode::CastFailure);
                return {};
            }
            case Opcode::BrOnCast:
            case Opcode::BrOnCastFail: {
                // A test, then br_if's branch (whose selection may fuse the two, as it fuses a compare into
                // its branch): the reference is the label's last value either way.
                auto const test = testCast(_stack.back(), instruction.type);
                _stack.push_back(instruction.opcode == Opcode::BrOnCast
                                     ? test
                                     : emitValue(Operation::I32Eqz, Type::I32, std::array { test }));
                return branchIf(index, instruction.a);
            }
            case Opcode::AnyConvertExtern:
            case Opcode::ExternConvertAny: {
                auto const reference = pop();
                auto const top = instruction.opcode == Opcode::AnyConvertExtern
                                     ? binary::AbstractHeapType::Any
                                     : binary::AbstractHeapType::Extern;
                _stack.push_back(emitValue(Operation::ConvertView,
                                           Type::Ref,
                                           std::array { reference },
                                           std::array { immediateOf(top) }));
                // Either view may hold an object (D2): a root as its new type is.
                markRoot(_stack.back(),
                         binary::ValueType { .kind = binary::ValueKind::Ref, .heap = { .kind = top } });
                return {};
            }
            case Opcode::RefEq: {
                auto const rhs = pop();
                auto const lhs = pop();
                _stack.push_back(emitValue(Operation::RefEq, Type::I32, std::array { lhs, rhs }));
                return {};
            }
            case Opcode::RefI31:
                _stack.push_back(emitValue(Operation::RefI31, Type::Ref, std::array { pop() }));
                return {};
            case Opcode::I31GetS:
            case Opcode::I31GetU: {
                auto const reference = pop();
                checkNotNull(reference, runtime::TrapCode::NullI31Reference);
                auto const extension =
                    instruction.opcode == Opcode::I31GetS ? Extension::Sign : Extension::Zero;
                _stack.push_back(emitValue(Operation::I31Get,
                                           Type::I32,
                                           std::array { reference },
                                           std::array { immediateOf(extension) }));
                return {};
            }
            default: break; // uncovered(gc-opcode-without-case)
        }
        core::unreachable(); // uncovered(gc-opcode-without-case): every GC row has its case above
    } // uncovered(gc-opcode-without-case)
} // namespace

void ReservationCeiling::check(PoolEntries pools) const noexcept
{
    ISOLINE_INVARIANT(covers(pools));
}

std::expected<intermediate::Function, CompileError> translate(TranslationInput const& input,
                                                              std::pmr::memory_resource& memory)
{
    auto const& module = input.module.module();
    Require(input.codeIndex < module.code.size());
    auto const& code = module.code[input.codeIndex];
    if (auto const units = binary::bodyUnits(code); units > input.limits.maxFunctionBodyUnits)
        return refusal(
            CompileErrorCode::FunctionTooLarge, input.codeIndex, units, input.limits.maxFunctionBodyUnits);
    auto assignments = assignedLocalsPerLoop(code.body, input.limits.maxTotalBlockParameters, memory);
    if (!assignments)
    {
        auto error = assignments.error();
        error.function = input.codeIndex;
        return std::unexpected { error };
    }
    return Translation { input, *assignments, memory }.run();
}

uint64_t memoryAccessesOf(intermediate::Function const& function) noexcept
{
    using intermediate::Operation;
    auto const sitesOf = [](Operation operation) -> uint64_t {
        switch (operation)
        {
            case Operation::Load:
            case Operation::Store:
            case Operation::AtomicLoad:
            case Operation::AtomicStore:
            case Operation::LoadVector:
            case Operation::LoadLane:
            case Operation::StoreLane: return 1;
            case Operation::AtomicReadModifyWrite:
            case Operation::AtomicCompareExchange: return 2;
            default: return 0;
        }
    };
    auto accesses = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        accesses += sitesOf(function.instruction(index).operation);
    return accesses;
}

} // namespace isoline::compiler::translation
