// SPDX-License-Identifier: Apache-2.0
#include <isoline/interpreter/Lowering.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/interpreter/AggregateTable.hpp>
#include <isoline/interpreter/LoweringTable.hpp>
#include <isoline/interpreter/SlotCodec.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::interpreter
{

namespace
{
    using binary::Opcode;
    using binary::ValueType;

    /// What an entry of the abstract operand stack holds.
    enum class EntryKind : uint8_t
    {
        Slot,     ///< A value in its home slot.
        Local,    ///< A forwarded local.get: the local's current value, which no slot copies yet.
        Constant, ///< A constant, which no slot holds yet.
        Run,      ///< The values of a block's label, in their home slots: one entry for all of them.
    };

    /// The end of a forwarding chain: no older entry forwards the same local.
    inline constexpr auto NoEntry = std::numeric_limits<uint32_t>::max();

    /// The end of a chain of branches waiting for their target: no older branch waits for the same label.
    inline constexpr auto NoPending = std::numeric_limits<uint32_t>::max();

    /// The most code words a function may have: branch targets are 32-bit offsets, and NoPending is none.
    inline constexpr auto MaxCodeWords = uint64_t { NoPending } - 1;

    /// One entry of the abstract operand stack: one value, or a Run of them.
    struct Entry
    {
        EntryKind kind = EntryKind::Slot; ///< What it holds.
        ValueType type {};                ///< Its value's type; a Run's are runTypes.
        uint32_t slot = 0;   ///< Its home slot: the locals' slots plus the widths of the values below it.
        uint32_t height = 0; ///< The values below it.
        uint32_t local = 0;  ///< Local: the local it forwards.
        uint32_t olderForwarder = NoEntry;   ///< Local: the next entry below forwarding the same local.
        uint64_t constant = 0;               ///< Constant: its bits, an i32 or f32 zero-extended.
        ValueType const* runTypes = nullptr; ///< Run: the types of its values, which a block type names.
        uint32_t runCount = 0;               ///< Run: the number of its values.
        /// Run: whether its values are a function type's results or params (OperandNodeKind).
        OperandNodeKind runKind = OperandNodeKind::Results;
        uint32_t runType = 0; ///< Run: the module's index of that function type.
        uint32_t node =
            NoNode; ///< Its node of the operand tree (stackNode()); NoNode until a site needs one.
        uint32_t nodeCount = 0; ///< The values its node holds: a run's count when the node was made.
    };

    /// A run of a function's locals of one type: a parameter, or a declared run.
    struct LocalRun
    {
        uint32_t firstLocal = 0; ///< The index of its first local, the parameters counted.
        uint32_t firstSlot = 0;  ///< The slot of its first local.
        ValueType type {};       ///< The type of its locals.
    };

    /// Whether the instruction being lowered follows code that may run.
    enum class Reachability : uint8_t
    {
        Reachable,   ///< The previous instruction may fall through to it.
        Unreachable, ///< It is the else or end that dead code after a terminator ran to.
    };

    /// Where an operation writes its result.
    enum class ResultTarget : uint8_t
    {
        Operand, ///< Its home slot, as the operand stack's new top entry.
        Local,   ///< A local's slot: the local.set right after it, lowered with it.
        Tee,     ///< A local's slot, the local.tee right after it lowered with it: the new top forwards it.
    };

    /// An operation's result: its type, and the slot it is written to.
    struct Result
    {
        ValueType type {};                           ///< Its type.
        uint32_t slot = 0;                           ///< The slot it is written to.
        ResultTarget target = ResultTarget::Operand; ///< Whose slot that is.
        uint32_t local = 0;                          ///< Local and Tee: the local.
    };

    /// What a control instruction opened.
    enum class ControlKind : uint8_t
    {
        Function, ///< The function's body, whose label a branch returns through.
        Block,    ///< A block.
        Loop,     ///< A loop, whose label is its start.
        If,       ///< An if, before its else.
        Else,     ///< An if's else branch.
        TryTable, ///< A try_table: a block whose catch clauses catch what its body throws.
    };

    /// The slots of a function type's params and results, which a block type names.
    struct TypeSlots
    {
        uint64_t params = 0;  ///< The slots of its params.
        uint64_t results = 0; ///< The slots of its results.
    };

    /// The params and results of a block, and their slots.
    struct BlockSignature
    {
        std::span<ValueType const> params;  ///< Its params, on the stack when it is entered.
        std::span<ValueType const> results; ///< Its results.
        uint32_t paramSlots = 0;            ///< The slots of its params.
        uint32_t resultSlots = 0;           ///< The slots of its results.
        uint32_t typeIndex =
            0; ///< The module's index of its function type, where it has one; a run names it.
    };

    /// Where a branch to a label goes, and what it carries.
    struct Label
    {
        uint32_t slots = 0;       ///< The slots of the values it carries: a loop's params, a block's results.
        uint32_t destination = 0; ///< The first slot they go to: the block's base.
        LoopPoll poll = LoopPoll::No; ///< Whether the label is a loop's, so a branch to it polls.
    };

    /// One open block, loop, if or the function's body.
    struct Control
    {
        ControlKind kind = ControlKind::Block;            ///< What opened it.
        binary::Instruction const* instruction = nullptr; ///< Its instruction; null for the function.
        BlockSignature signature {};                      ///< Its params and results.
        uint32_t baseHeight = 0;                          ///< The values below its params.
        uint32_t baseSlot = 0;                            ///< The slot its params and its results start at.
        uint32_t loopStart = 0;                           ///< Loop: the code offset its label continues at.
        uint32_t pending = NoPending; ///< The newest branch waiting for its end, linked to the older.
        /// If: the word of the if's target, its else or end. Else, in a debug body: the word of the then
        /// branch's jump, which executes the end.
        uint32_t ifTarget = NoPending;
        uint32_t deadEnd = 0; ///< The body index of its end, where dead code inside it runs to.
        /// The newest catch clause waiting for its end, linked to the older through CatchRecord::target.
        uint32_t pendingCatches = NoPending;
        uint32_t outerHandler = NoHandler; ///< TryTable: the try_table around it, current again at its end.
    };

    /// The label of @p control.
    [[nodiscard]] Label labelOf(Control const& control) noexcept
    {
        if (control.kind == ControlKind::Loop)
            return { .slots = control.signature.paramSlots,
                     .destination = control.baseSlot,
                     .poll = LoopPoll::Yes };
        return { .slots = control.signature.resultSlots,
                 .destination = control.baseSlot,
                 .poll = LoopPoll::No };
    }

    /// The move of a value of each SlotClass from slot to slot, indexed by the class.
    inline constexpr auto MoveOperations =
        std::to_array<OperationId>({ OperationId::Move64, OperationId::Move128, OperationId::Move128 });

    /// The select of two values of each SlotClass, indexed by the class.
    inline constexpr auto SelectOperations =
        std::to_array<OperationId>({ OperationId::Select64, OperationId::Select128, OperationId::Select128 });

    /// The global.get of a global of each SlotClass into a slot, indexed by the class.
    inline constexpr auto GlobalGetOperations = std::to_array<OperationId>(
        { OperationId::GlobalGet64, OperationId::GlobalGet128, OperationId::GlobalGet128 });

    /// The global.set of a global of each SlotClass from a slot, indexed by the class.
    inline constexpr auto GlobalSetOperations = std::to_array<OperationId>(
        { OperationId::GlobalSet64, OperationId::GlobalSet128, OperationId::GlobalSet128 });

    /// The operation of @p table for values of @p type.
    [[nodiscard]] OperationId operationFor(std::span<OperationId const, 3> table,
                                           ValueType const& type) noexcept
    {
        return table[std::to_underlying(slotClassOf(type))];
    }

    /// The slots a value of @p type takes.
    [[nodiscard]] uint32_t widthOf(ValueType const& type) noexcept
    {
        return slotWidth(slotClassOf(type));
    }

    /// The type of the one result of an instruction whose signature is fixed.
    [[nodiscard]] ValueType resultTypeOf(Opcode opcode) noexcept
    {
        auto const& signature = binary::signatureInfo(binary::opcodeInfo(opcode).signature);
        return ValueType { .kind = signature.resultKinds().front() };
    }

    /// What every function's lowering reads of its module.
    struct ModuleContext
    {
        binary::Module const& module;               ///< The module.
        std::span<ValueType const> importedGlobals; ///< The value types of its imported globals, in order.
        std::span<uint32_t const>
            importedFunctions;                ///< The type indices of its imported functions, in order.
        std::span<TypeSlots const> typeSlots; ///< The slots of each type's params and results.
        /// The type of each memory, the imported ones first: its address type and its sharing decide which
        /// operation a load or store of it lowers to.
        std::span<binary::MemoryType const> memoryTypes;
        std::span<binary::TableType const> tables; ///< The type of each table, the imported ones first.
        std::span<uint32_t const> importedTags;    ///< The type indices of its imported tags, in order.
        /// By type index, where its fields' words begin in fieldWords (fieldTableOf()).
        std::span<uint64_t const> firstField;
        std::span<Word const> fieldWords; ///< Every struct type's fields' words (fieldWord()), type by type.

        /// The word of field @p field of the struct type @p type (fieldWord()): its offset and storage kind.
        [[nodiscard]] Word fieldWordOf(uint32_t type, uint32_t field) const
        {
            return fieldWords[static_cast<std::size_t>(firstField[type] + field)];
        }

        /// The type index of a tag, whose params are its payload's types.
        /// @param index The tag's index, the imported ones first.
        [[nodiscard]] uint32_t tagType(uint32_t index) const
        {
            if (index < importedTags.size())
                return importedTags[index];
            return module.tags.at(index - importedTags.size()).typeIndex;
        }

        /// The value type of a global.
        /// @param index The global's index, the imported ones first.
        [[nodiscard]] ValueType globalType(uint32_t index) const
        {
            if (index < importedGlobals.size())
                return importedGlobals[index];
            return module.globals.at(index - importedGlobals.size()).type.type;
        }

        /// Whether a function is imported.
        /// @param index The function's index, the imported ones first.
        [[nodiscard]] bool importsFunction(uint32_t index) const noexcept
        {
            return index < importedFunctions.size();
        }

        /// The type index of a function.
        /// @param index The function's index, the imported ones first.
        [[nodiscard]] uint32_t functionType(uint32_t index) const
        {
            if (importsFunction(index))
                return importedFunctions[index];
            return module.code.at(index - importedFunctions.size()).typeIndex;
        }
    };

    /// The slots of the params and results of each of @p module's types, allocated from @p resource: what
    /// a block of the type keeps on the stack, computed once for every function. A struct or array type,
    /// which no block or call may name, has none.
    [[nodiscard]] LoweringVector<TypeSlots> typeSlotsOf(binary::Module const& module,
                                                        std::pmr::memory_resource* resource)
    {
        auto const slotsOf = [](std::span<ValueType const> types) {
            auto slots = uint64_t { 0 };
            for (auto const& type: types)
                slots += widthOf(type);
            return slots;
        };
        auto slots = LoweringVector<TypeSlots>(resource);
        slots.reserve(module.types.size());
        for (auto const& type: module.types)
        {
            auto const* const function = binary::asFuncType(type);
            slots.push_back(function == nullptr ? TypeSlots { .params = 0, .results = 0 }
                                                : TypeSlots { .params = slotsOf(function->params),
                                                              .results = slotsOf(function->results) });
        }
        return slots;
    }

    /// Every struct field's word of a module (fieldWord()), by type: computed once for every function, so
    /// that a struct.get or a struct.set names its field in O(1), whatever the struct's width.
    struct FieldTable
    {
        LoweringVector<uint64_t> firstField; ///< By type index, where its fields' words begin in words.
        LoweringVector<Word> words;          ///< Every struct type's fields' words, type by type.
    };

    /// The fields of every struct type of @p module, counted: what fieldTableOf() holds a word for.
    [[nodiscard]] uint64_t structFieldsOf(binary::Module const& module) noexcept
    {
        auto fields = uint64_t { 0 };
        for (auto const& type: module.types)
            if (auto const* const structure = std::get_if<binary::StructType>(&type.composite))
                fields += structure->fields.size();
        return fields;
    }

    /// The field table of @p module, allocated from @p resource: each struct field's offset from its object's
    /// start (D3, garbagecollection::FieldOffsets) and storage kind.
    [[nodiscard]] FieldTable fieldTableOf(binary::Module const& module, std::pmr::memory_resource* resource)
    {
        auto table = FieldTable { .firstField = LoweringVector<uint64_t>(resource),
                                  .words = LoweringVector<Word>(resource) };
        table.firstField.reserve(module.types.size());
        table.words.reserve(structFieldsOf(module));
        for (auto const& type: module.types)
        {
            table.firstField.push_back(table.words.size());
            auto const* const structure = std::get_if<binary::StructType>(&type.composite);
            if (structure == nullptr)
                continue;
            auto offsets = garbagecollection::FieldOffsets {};
            for (auto const& field: structure->fields)
            {
                auto const kind = garbagecollection::storageKindOf(field.storage);
                table.words.push_back(fieldWord(offsets.next(kind), kind));
            }
        }
        return table;
    }

    /// The type of each of @p module's memories, the imported ones first, allocated from @p resource: which
    /// operation a load or store of it lowers to.
    [[nodiscard]] LoweringVector<binary::MemoryType> memoryTypesOf(binary::Module const& module,
                                                                   std::pmr::memory_resource* resource)
    {
        auto types = LoweringVector<binary::MemoryType>(resource);
        types.reserve(module.importedCount(binary::ExternKind::Memory) + module.memories.size());
        for (auto const& import: module.imports)
            if (import.kind == binary::ExternKind::Memory)
                types.push_back(import.memory);
        for (auto const& memory: module.memories)
            types.push_back(memory);
        return types;
    }

    /// The type of each of @p module's tables, the imported ones first, allocated from @p resource: what
    /// table.get pushes, and the address type of its indices and sizes.
    [[nodiscard]] LoweringVector<binary::TableType> tableTypesOf(binary::Module const& module,
                                                                 std::pmr::memory_resource* resource)
    {
        auto types = LoweringVector<binary::TableType>(resource);
        types.reserve(module.importedCount(binary::ExternKind::Table) + module.tables.size());
        for (auto const& import: module.imports)
            if (import.kind == binary::ExternKind::Table)
                types.push_back(import.table);
        for (auto const& table: module.tables)
            types.push_back(table.type);
        return types;
    }

    /// The value types of @p module's imported globals, in order, allocated from @p resource.
    [[nodiscard]] LoweringVector<ValueType> importedGlobalTypes(binary::Module const& module,
                                                                std::pmr::memory_resource* resource)
    {
        auto types = LoweringVector<ValueType>(resource);
        types.reserve(module.importedCount(binary::ExternKind::Global));
        for (auto const& import: module.imports)
            if (import.kind == binary::ExternKind::Global)
                types.push_back(import.global.type);
        return types;
    }

    /// The type indices of @p module's imports of @p kind, functions or tags, in order, allocated from
    /// @p resource.
    [[nodiscard]] LoweringVector<uint32_t> importedTypeIndices(binary::Module const& module,
                                                               binary::ExternKind kind,
                                                               std::pmr::memory_resource* resource)
    {
        auto types = LoweringVector<uint32_t>(resource);
        types.reserve(module.importedCount(kind));
        for (auto const& import: module.imports)
            if (import.kind == kind)
                types.push_back(import.typeIndex);
        return types;
    }

    /// Whether values of @p type may be references a collection traces (an exnref, a GC object, an
    /// externalized one): what no operand node reads from a local (materializeTracedForwarders()), so that a
    /// collection reads, and updates, every such reference where it is. Every reference outside func's
    /// hierarchy may be one.
    /// @param type A value type, in module form.
    /// @param types The module's type section, which names a concrete heap's composite kind.
    [[nodiscard]] bool holdsTracedReferences(ValueType const& type,
                                             std::span<binary::SubType const> types) noexcept
    {
        return type.kind == binary::ValueKind::Ref
               && runtime::bottomOf(type.heap, runtime::SectionKinds { types }).kind
                      != binary::AbstractHeapType::NoFunc;
    }

    /// Every local's chain head, by local index, NoEntry for one nobody forwards: an O(1) look-up whatever
    /// locals a body forwards. One table for the module, sized to its function of the most locals and
    /// allocated once, before any body is lowered, where a refusal is caught. Per function it would cost
    /// O(locals) a function: a three-byte declaration of 50'000 locals in each of a module's functions made
    /// lowering do 50'000 writes per function, unbounded by the body units.
    struct ChainTable
    {
        LoweringVector<uint32_t> heads; ///< Each local's newest forwarder.
    };

    /// The bytes of a module table of @p entries entries, each of the element type of @p Table: the member of
    /// ModuleContext or ChainTable that holds it, so that the table is counted as what it is allocated as.
    template <typename Table>
    [[nodiscard]] constexpr uint64_t tableBytes(uint64_t entries) noexcept
    {
        return entries * sizeof(typename Table::value_type);
    }

    /// The instructions of @p function that may start a forwarding chain: its local.gets and local.tees, and
    /// its br_on_nulls, which pop their reference, a forwarded local's chain ending with it, and push it
    /// again, so that the chain starts anew. Each pushes one forwarded local at most.
    [[nodiscard]] std::size_t forwardingInstructions(binary::Function const& function) noexcept
    {
        return static_cast<std::size_t>(
            std::ranges::count_if(function.body, [](binary::Instruction const& instruction) {
                return instruction.opcode == Opcode::LocalGet || instruction.opcode == Opcode::LocalTee
                       || instruction.opcode == Opcode::BrOnNull;
            }));
    }

    /// The locals of @p function of type @p type, its parameters counted.
    [[nodiscard]] uint64_t localsOf(binary::FuncType const& type, binary::Function const& function) noexcept
    {
        auto locals = uint64_t { type.params.size() };
        for (auto const& run: function.locals)
            locals += run.count;
        return locals;
    }

    /// The DebugStops of one function, in a debug body.
    struct FunctionStops
    {
        uint32_t firstOrdinal = 0;   ///< The ordinal of its first instruction.
        std::span<uint64_t> bits {}; ///< The module's set of stops, one bit per ordinal (debugStops()).
    };

    /// The lowering of one function's body: one forward pass over its instructions with an abstract
    /// operand stack whose entries are slots, forwarded locals, constants or runs of a block's values.
    ///
    /// Each entry's home slot is fixed by its height. A local.get pushes an entry that forwards the local,
    /// linked into the local's chain, which a local.set or local.tee of it materializes, and only its own.
    /// The chains' heads are a table indexed by local, the module's (ChainTable), so finding a local's chain
    /// is O(1) in the worst case, whatever locals the body forwards.
    /// Every entry that is not in its slot is in an index list too, which a block boundary or a conditional
    /// branch materializes whole and a terminator as far as its values reach: each entry is materialized at
    /// most once, so the work is linear in the body. The chains' table is the module's, one for every
    /// function (ChainTable), so a function's locals cost it nothing but the chains it starts. A branch to a
    /// block waits in a chain threaded through the target words of the branches waiting for the same end,
    /// which resolves them when it is lowered. Dead code after a terminator is skipped up to its block's else
    /// or end. Every container allocates from the lowering arena; the code's capacity is the function's
    /// bound, reserved beforehand.
    ///
    /// A debug body (BodyForm::Debug) has a DebugStop before every reachable instruction, ahead of which
    /// every entry is materialized; nothing is merged across one, so an entry not in its slot lives only from
    /// the local.get or constant that pushes it to the next stop. Its stops are those the reference
    /// interpreter executes, in its order: a branch to a block goes on after its end's stop, and only what
    /// runs into an end, the then branch's jump at an else and an if without an else among it, executes it.
    class FunctionLowering
    {
      public:
        /// Prepares the lowering of one function into @p function, whose code and local-initialization
        /// runs have their reserved capacity already.
        /// @param context The module.
        /// @param validated The validated module, for the function's frame shape and cost.
        /// @param codeIndex The function's index in the code section.
        /// @param function Where its code goes.
        /// @param form Which form of its body it is.
        /// @param stops Where a debug body's stops are recorded; no other form has any.
        /// @param chains The module's chain table, every head NoEntry; run() leaves it so again.
        /// @param resource The lowering arena.
        FunctionLowering(ModuleContext const& context,
                         validate::ValidatedModule const& validated,
                         uint32_t codeIndex,
                         LoweredFunction& function,
                         BodyForm form,
                         FunctionStops stops,
                         ChainTable& chains,
                         std::pmr::memory_resource* resource):
            _source { context.module.code.at(codeIndex) },
            _type { context.module.funcType(_source.typeIndex) },
            _context { context },
            _function { function },
            _form { form },
            _stops { stops },
            _code { function.code },
            _localRuns(resource),
            _stack(resource),
            _unmaterialized(resource),
            _chains { chains },
            _started(resource),
            _controls(resource),
            _top { layOutLocals() },
            _maxTop { _top }
        {
            _function.codeIndex = codeIndex;
            _function.frameCost = validated.frameCost(codeIndex);
            _function.resultSlots = static_cast<uint32_t>(_context.typeSlots[_source.typeIndex].results);
            auto const& shape = validated.frameShape(codeIndex);
            _stack.reserve(shape.maxOperands);
            _unmaterialized.reserve(shape.maxOperands);
            _controls.reserve(std::size_t { shape.maxLabels } + 1);
            Require(_chains.heads.size() >= localsOf(_type, _source));
            _started.reserve(forwardingInstructions(_source));
        }

        /// Lowers the body, then fits the code's capacity to its size.
        /// @return The abstract operand stack entries it touched (LoweringStats::work).
        [[nodiscard]] uint64_t run()
        {
            auto const body = std::span { _source.body };
            Require(!body.empty() && body.back().opcode == Opcode::End);
            enterControl(Control { .kind = ControlKind::Function,
                                   .signature = { .params = {},
                                                  .results = _type.results,
                                                  .paramSlots = 0,
                                                  .resultSlots = _function.resultSlots,
                                                  .typeIndex = _source.typeIndex },
                                   .baseSlot = _function.localSlots,
                                   .deadEnd = static_cast<uint32_t>(body.size() - 1) });
            if (_form == BodyForm::Debug)
                lowerBody(body, [this](auto const& instruction) { lowerDebugInstruction(instruction); });
            else
                lowerBody(body, [this](auto const& instruction) { lowerInstruction(instruction); });
            // Room for its results too: a frame that never pushes them (its body ends in a return_call, or
            // its end is dead code) still receives them in its slots, from a host function it tail-calls or
            // as the invocation's own, from its first slot on.
            _function.frameSlots = std::max(_maxTop, _function.localSlots + _function.resultSlots);
            // Reserved at the bound; the copy holds what the function needs, and frees the rest. The records
            // grew as lowering made them, and their copies drop the slack of the growth.
            _code = LoweringVector<Word>(_code.begin(), _code.end(), _code.get_allocator());
            shrinkToFit(_function.operands);
            shrinkToFit(_function.sites);
            shrinkToFit(_function.handlers);
            shrinkToFit(_function.catches);
            // The chains this function started, which lowering may leave started where dead code or a
            // terminator dropped their entries: the table is the next function's, every head NoEntry.
            for (auto const local: _started)
                _chains.heads[local] = NoEntry;
            return _work;
        }

      private:
        /// Lowers the instructions of @p body, dead code skipped.
        /// @param lower Lowers one of them: lowerInstruction() or lowerDebugInstruction(), chosen once per
        /// body, so that production lowering tests for a debug body at no instruction.
        template <typename Lower>
        void lowerBody(std::span<binary::Instruction const> body, Lower const& lower)
        {
            while (!_controls.empty())
            {
                lower(body[_position]);
                if (_controls.empty())
                    break;
                if (continuationAfter(body[_position].opcode) == Continuation::Dead)
                    skipDeadCode();
                else
                    ++_position;
            }
        }

        /// Replaces @p records by a copy of exactly their size, from the same arena.
        template <typename Record>
        static void shrinkToFit(LoweringVector<Record>& records)
        {
            if (records.capacity() > records.size())
                records = LoweringVector<Record>(records.begin(), records.end(), records.get_allocator());
        }

        /// Assigns the parameters and declared locals their slots, and derives the local-initialization runs.
        /// @return The slots of the parameters and declared locals: where the operand stack begins.
        [[nodiscard]] uint32_t layOutLocals()
        {
            _localRuns.reserve(_type.params.size() + _source.locals.size());
            // Counted in 64 bits: frameSlotsOf() refused every frame past MaxFrameSlots before this.
            auto slot = uint64_t { 0 };
            auto local = uint32_t { 0 };
            for (auto const& param: _type.params)
            {
                _localRuns.push_back(LocalRun {
                    .firstLocal = local, .firstSlot = static_cast<uint32_t>(slot), .type = param });
                ++local;
                slot += widthOf(param);
            }
            _function.paramSlots = static_cast<uint32_t>(slot);
            for (auto const& run: _source.locals)
            {
                if (run.count == 0)
                    continue;
                _localRuns.push_back(LocalRun {
                    .firstLocal = local, .firstSlot = static_cast<uint32_t>(slot), .type = run.type });
                auto const slots = uint64_t { run.count } * widthOf(run.type);
                appendLocalInit(static_cast<uint32_t>(slot), static_cast<uint32_t>(slots), run.type);
                local += run.count;
                slot += slots;
            }
            Require(slot <= MaxFrameSlots);
            _function.localSlots = static_cast<uint32_t>(slot);
            return _function.localSlots;
        }

        /// Appends the initialization of @p slotCount slots from @p slotBase, of declared locals of @p type,
        /// merging it into the previous run where both start alike.
        void appendLocalInit(uint32_t slotBase, uint32_t slotCount, ValueType const& type)
        {
            auto const kind = slotClassOf(type) == SlotClass::Reference ? LocalInit::Null : LocalInit::Zero;
            auto const heap =
                kind == LocalInit::Null
                    ? runtime::bottomOf(type.heap, runtime::SectionKinds { _context.module.types })
                    : binary::HeapType {};
            auto& runs = _function.localInit;
            if (!runs.empty() && runs.back().kind == kind && runs.back().heap == heap)
            {
                runs.back().slotCount += slotCount;
                return;
            }
            runs.push_back(
                LocalInitRun { .slotBase = slotBase, .slotCount = slotCount, .kind = kind, .heap = heap });
        }

        /// The run holding @p local.
        [[nodiscard]] LocalRun const& runOf(uint32_t local) const
        {
            auto const after = std::ranges::upper_bound(_localRuns, local, {}, &LocalRun::firstLocal);
            Require(after != _localRuns.begin());
            return *std::prev(after);
        }

        /// The slot of @p local.
        [[nodiscard]] uint32_t localSlot(uint32_t local) const
        {
            auto const& run = runOf(local);
            return run.firstSlot + ((local - run.firstLocal) * widthOf(run.type));
        }

        /// Lowers one reachable instruction, or the else or end dead code ran to.
        void lowerInstruction(binary::Instruction const& instruction)
        {
            auto const& row = loweringRow(instruction.opcode);
            switch (row.form)
            {
                case OperationForm::Unary:
                    if (!lowerFused(row, instruction))
                        lowerUnary(row);
                    return;
                case OperationForm::Binary:
                case OperationForm::BinaryImmediate:
                    if (!lowerAddedLoad(instruction) && !lowerMultiplyAdd(instruction)
                        && !lowerFused(row, instruction))
                        lowerBinary(row);
                    return;
                case OperationForm::Load: lowerLoad(row, instruction); return;
                case OperationForm::Store: lowerStore(row, instruction); return;
                default: lowerSpecial(instruction); return;
            }
        }

        /// Lowers one instruction of a debug body: its stop where it is executed, then the instruction.
        void lowerDebugInstruction(binary::Instruction const& instruction)
        {
            if (instruction.opcode == Opcode::End)
                stopAtEnd();
            else if (_reachability == Reachability::Reachable)
                stopHere();
            if (instruction.opcode == Opcode::Else)
                lowerDebugElse();
            else
                lowerInstruction(instruction);
        }

        /// Emits the stop of an end that something executes: the code before it, where that falls through, an
        /// if without an else whose condition was zero, and the then branch's jump at the else
        /// (Control::ifTarget). The branches to its block do not execute it: lowerEnd() resolves them, past
        /// the stop.
        void stopAtEnd()
        {
            auto& control = _controls.back();
            if (_reachability == Reachability::Reachable)
                materializeAll();
            else if (control.ifTarget == NoPending)
                return;
            else
            {
                replaceByResults(control);
                _reachability = Reachability::Reachable;
            }
            resolve(control.ifTarget);
            stopHere();
        }

        /// Lowers else in a debug body: the then branch executes the end after it, so its jump goes to the
        /// end's stop (stopAtEnd()), not past it as lowerElse()'s would.
        void lowerDebugElse()
        {
            auto jump = NoPending;
            if (_reachability == Reachability::Reachable)
            {
                emit(OperationId::Jump, {}, { NoPending });
                jump = static_cast<uint32_t>(_code.size() - 1);
                _reachability = Reachability::Unreachable;
            }
            lowerElse();
            _controls.back().ifTarget = jump;
        }

        /// Emits the DebugStop of the instruction being lowered, every operand in its home slot, and records
        /// it as a site and in the module's set of stops. A debug body's only.
        void stopHere()
        {
            materializeAll();
            auto const instruction = static_cast<uint32_t>(_position);
            auto const ordinal = _stops.firstOrdinal + instruction;
            auto const offset = _code.size();
            emit(OperationId::DebugStop, {}, { indexPairWord(instruction, ordinal) });
            addSite(offset);
            constexpr auto BitsPerWord = uint32_t { std::numeric_limits<uint64_t>::digits };
            _stops.bits[ordinal / BitsPerWord] |= uint64_t { 1 } << (ordinal % BitsPerWord);
        }

        /// Whether an instruction may be lowered as one operation with the next: not in a debug body, which
        /// stops between the two.
        [[nodiscard]] bool mergesInstructions() const noexcept { return _form != BodyForm::Debug; }

        /// Lowers an instruction of a Special row.
        void lowerSpecial(binary::Instruction const& instruction)
        {
            switch (instruction.opcode)
            {
                case Opcode::Nop: return;
                case Opcode::Unreachable: emit(OperationId::Unreachable, {}, {}); return;
                case Opcode::Block:
                    materializeAll();
                    enterBlock(instruction, ControlKind::Block, NoPending);
                    return;
                case Opcode::Loop:
                    materializeAll();
                    enterBlock(instruction, ControlKind::Loop, NoPending);
                    return;
                case Opcode::If: lowerIf(instruction); return;
                case Opcode::Else: lowerElse(); return;
                case Opcode::End: lowerEnd(); return;
                case Opcode::Br: lowerBr(instruction.a); return;
                case Opcode::BrIf:
                case Opcode::BrOnNull:
                case Opcode::BrOnNonNull: lowerConditionalBranch(instruction); return;
                case Opcode::BrOnCast:
                case Opcode::BrOnCastFail: lowerCastBranch(instruction); return;
                case Opcode::BrTable: lowerBrTable(instruction); return;
                case Opcode::Return: lowerReturn(); return;
                case Opcode::TryTable: lowerTryTable(instruction); return;
                case Opcode::Throw: lowerThrow(instruction.a); return;
                case Opcode::ThrowRef: lowerThrowRef(); return;
                case Opcode::Drop: std::ignore = pop(); return;
                case Opcode::Select:
                case Opcode::SelectTyped: lowerSelect(); return;
                case Opcode::LocalGet: pushLocal(instruction.a); return;
                case Opcode::LocalSet: std::ignore = setLocal(instruction.a); return;
                case Opcode::LocalTee: push(setLocal(instruction.a)); return;
                case Opcode::Call:
                case Opcode::CallIndirect:
                case Opcode::CallRef:
                case Opcode::ReturnCall:
                case Opcode::ReturnCallIndirect:
                case Opcode::ReturnCallRef: lowerCall(instruction); return;
                case Opcode::GlobalGet: lowerGlobalGet(instruction.a); return;
                case Opcode::GlobalSet: lowerGlobalSet(instruction.a); return;
                case Opcode::MemorySize: lowerMemorySize(instruction.a); return;
                case Opcode::MemoryGrow: lowerMemoryGrow(instruction.a); return;
                case Opcode::MemoryFill: lowerMemoryBulk(OperationId::MemoryFill, instruction.a, 0); return;
                case Opcode::MemoryCopy:
                    lowerMemoryBulk(OperationId::MemoryCopy, instruction.a, instruction.b);
                    return;
                case Opcode::MemoryInit:
                    lowerBulk(OperationId::MemoryInit, indexPairWord(instruction.a, instruction.b));
                    return;
                case Opcode::DataDrop: emit(OperationId::DataDrop, {}, { instruction.a }); return;
                case Opcode::TableFill:
                    lowerBulk(OperationId::TableFill, indexPairWord(instruction.a, 0));
                    return;
                case Opcode::TableCopy:
                    lowerBulk(OperationId::TableCopy, indexPairWord(instruction.a, instruction.b));
                    return;
                case Opcode::TableInit:
                    lowerBulk(OperationId::TableInit, indexPairWord(instruction.a, instruction.b));
                    return;
                case Opcode::ElemDrop: emit(OperationId::ElemDrop, {}, { instruction.a }); return;
                case Opcode::TableGet: lowerTableGet(instruction.a); return;
                case Opcode::TableSet: lowerTableSet(instruction.a); return;
                case Opcode::TableSize: lowerTableSize(instruction.a); return;
                case Opcode::TableGrow: lowerTableGrow(instruction.a); return;
                case Opcode::RefNull: lowerRefNull(instruction.type); return;
                case Opcode::RefFunc: lowerRefFunc(instruction.a); return;
                case Opcode::RefIsNull: lowerRefIsNull(); return;
                case Opcode::RefAsNonNull: lowerRefAsNonNull(); return;
                case Opcode::I32Const:
                case Opcode::I64Const:
                case Opcode::F32Const:
                case Opcode::F64Const:
                    push(Entry { .kind = EntryKind::Constant,
                                 .type = resultTypeOf(instruction.opcode),
                                 .constant = instruction.c });
                    return;
                case Opcode::V128Const: lowerV128Const(instruction); return;
                case Opcode::I8x16Shuffle: lowerShuffle(instruction); return;
                case Opcode::MemoryAtomicNotify:
                    lowerAtomicSynchronization(OperationId::AtomicNotify, instruction);
                    return;
                case Opcode::MemoryAtomicWait32:
                case Opcode::MemoryAtomicWait64:
                    lowerAtomicSynchronization(OperationId::AtomicWait, instruction);
                    return;
                case Opcode::AtomicFence:
                    lowerAtomicSynchronization(OperationId::AtomicFence, instruction);
                    return;
                default: break;
            }
            if (auto const* aggregate = aggregateOperationOf(instruction.opcode))
            {
                lowerAggregate(*aggregate, instruction);
                return;
            }
            if (auto const* atomic = binary::atomicAccessOf(instruction.opcode))
            {
                lowerAtomicAccess(*atomic, instruction);
                return;
            }
            if (auto const* lane = simdLaneRowOf(instruction.opcode))
            {
                lowerLaneOperation(*lane, instruction.lane);
                return;
            }
            if (auto const* wide = wideArithmeticRowOf(instruction.opcode))
            {
                lowerWideArithmetic(*wide);
                return;
            }
            auto const operation = simdKernelOperationOf(numerics::simdShape(instruction.opcode));
            // Every instruction of OpcodeTable is lowered by its row or by a case above.
            Require(operation != OperationId::Nop);
            lowerSimdKernel(instruction.opcode, operation);
        }

        /// The home slot of @p entry, once what it holds is there: a forwarded local is moved to it, a
        /// constant written to it (no v128 is a constant entry: v128.const writes its slots at once). What an
        /// operation reads from the slots its result replaces, or from the slots it finds right above another
        /// operand.
        [[nodiscard]] uint32_t homed(Entry const& entry)
        {
            if (entry.kind == EntryKind::Local || entry.kind == EntryKind::Constant)
                materialize(entry);
            return entry.slot;
        }

        /// Lowers v128.const into a fresh slot pair.
        void lowerV128Const(binary::Instruction const& instruction)
        {
            auto const slot = _top;
            auto const vector = runtime::v128FromBytes(binary::v128LiteralOf(_context.module, instruction));
            push(Entry { .type = ValueType { .kind = binary::ValueKind::V128 } });
            emit(OperationId::Const128, { slot }, { vector.lanes[0], vector.lanes[1] });
        }

        /// Lowers i8x16.shuffle: the result replaces the first operand, which is moved to its home slots
        /// first, and the 16 lane indices are two immediates, eight to the word.
        void lowerShuffle(binary::Instruction const& instruction)
        {
            auto second = pop();
            auto first = pop();
            auto const destination = homed(first);
            auto const secondSource = readable(second);
            auto const lanes = runtime::v128FromBytes(binary::v128LiteralOf(_context.module, instruction));
            emit(
                OperationId::I8x16Shuffle, { destination, secondSource }, { lanes.lanes[0], lanes.lanes[1] });
            push(Entry { .type = first.type });
        }

        /// Lowers a lane operation of @p row at lane @p lane: its result in its first operand's home slot.
        void lowerLaneOperation(SimdLaneRow const& row, uint8_t lane)
        {
            auto const result = resultTypeOf(row.opcode);
            if (row.shape == numerics::SimdShape::Splat)
            {
                auto scalar = pop();
                emit(row.operation, { scalar.slot, readable(scalar) }, {});
            }
            else if (row.shape == numerics::SimdShape::ExtractLane)
            {
                auto vector = pop();
                emit(row.operation, { vector.slot, readable(vector) }, { lane });
            }
            else
            {
                Require(row.shape == numerics::SimdShape::ReplaceLane);
                auto scalar = pop();
                auto vector = pop();
                auto const vectorSource = readable(vector);
                emit(row.operation, { vector.slot, vectorSource, readable(scalar) }, { lane });
            }
            push(Entry { .type = result });
        }

        /// Lowers wide arithmetic: its two results, low then high, in its first operand's home slot and the
        /// slot after it.
        void lowerWideArithmetic(WideArithmeticRow const& row)
        {
            auto const& signature = binary::signatureInfo(binary::opcodeInfo(row.opcode).signature);
            auto const i64 = ValueType { .kind = binary::ValueKind::I64 };
            if (signature.paramCount == 4)
            {
                auto rightHigh = pop();
                auto rightLow = pop();
                auto leftHigh = pop();
                auto leftLow = pop();
                auto const leftLowSource = readable(leftLow);
                auto const leftHighSource = readable(leftHigh);
                auto const rightLowSource = readable(rightLow);
                emit(row.operation,
                     { leftLow.slot, leftLowSource, leftHighSource, rightLowSource, readable(rightHigh) },
                     {});
                push(Entry { .type = i64 });
                push(Entry { .type = i64 });
                return;
            }
            auto right = pop();
            auto left = pop();
            auto const leftSource = readable(left);
            emit(row.operation, { left.slot, leftSource, readable(right) }, {});
            push(Entry { .type = i64 });
            push(Entry { .type = i64 });
        }

        /// Lowers a vector operator of a kernel shape to @p operation, its shape's generic one, whose last
        /// word is the operator's numerics kernel, resolved here once: its result in its first operand's home
        /// slot.
        void lowerSimdKernel(Opcode opcode, OperationId operation)
        {
            auto const& signature = binary::signatureInfo(binary::opcodeInfo(opcode).signature);
            auto const count = signature.paramCount;
            auto operands = std::array<Entry, 3> {};
            for (auto& operand: std::span { operands }.first(count) | std::views::reverse)
                operand = pop();
            auto sources = std::array<uint32_t, 3> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { count }))
                sources[index] = readable(operands[index]);
            auto const destination = operands[0].slot;
            auto const kernel = simdKernelWordOf(opcode);
            Require(kernel != 0);
            switch (count)
            {
                case 1: emit(operation, { destination, sources[0] }, { kernel }); break;
                case 2: emit(operation, { destination, sources[0], sources[1] }, { kernel }); break;
                default:
                    emit(operation, { destination, sources[0], sources[1], sources[2] }, { kernel });
                    break;
            }
            push(Entry { .type = resultTypeOf(opcode) });
        }

        /// Lowers a Unary row: its operand's slot to a result in the operand's home slot, or in a local
        /// (resultOf()).
        void lowerUnary(LoweringRow const& row)
        {
            auto operand = pop();
            auto const source = readable(operand);
            auto const result = resultOf(row.operation, resultTypeOf(row.opcode), operand.slot);
            emit(row.operation, { result.slot, source }, {});
            pushResult(result);
        }

        /// Lowers a Binary or BinaryImmediate row: a constant right operand folds into the immediate twin
        /// where the row has one, any other constant is materialized.
        void lowerBinary(LoweringRow const& row)
        {
            auto right = pop();
            auto left = pop();
            auto const leftSource = readable(left);
            auto const folds = row.form == OperationForm::BinaryImmediate && right.kind == EntryKind::Constant
                               && foldsImmediate(row.fold, resultTypeOf(row.opcode).kind, right.constant);
            auto const rightSource = folds ? 0 : readable(right);
            auto const result =
                resultOf(folds ? row.immediate : row.operation, resultTypeOf(row.opcode), left.slot);
            if (folds)
                emit(row.immediate, { result.slot, leftSource }, { right.constant });
            else
                emit(row.operation, { result.slot, leftSource, rightSource }, {});
            pushResult(result);
        }

        /// Lowers an i32.add and the scalar load of memory 0 right after it, which takes the sum for its
        /// address, as the load's added twin (LoweringRow::added): one operation for both, reading the two
        /// addends, where memory 0's addresses are i32 and neither addend is a constant (a constant right
        /// operand folds into the add's immediate twin instead).
        /// @return Whether it did; the load is then lowered too.
        [[nodiscard]] bool lowerAddedLoad(binary::Instruction const& instruction)
        {
            if (instruction.opcode != Opcode::I32Add)
                return false;
            // An add is never the body's last instruction, its end (run() requires it), so the next one
            // exists.
            auto const& load = _source.body[_position + 1];
            auto const& row = loweringRow(load.opcode);
            if (row.form != OperationForm::Load || row.added == row.operation
                || !registersHoldI32Memory(load.b) || _stack.back().kind == EntryKind::Constant
                || !mergesInstructions())
                return false;
            auto right = pop();
            auto left = pop();
            auto const leftSource = readable(left);
            auto const rightSource = readable(right);
            ++_position;
            auto const& access = binary::memoryAccessRowOf(row.opcode);
            auto const result = resultOf(row.added, ValueType { .kind = access.value }, left.slot);
            emit(row.added, { result.slot, leftSource, rightSource }, { load.c });
            pushResult(result);
            return true;
        }

        /// Whether either of the stack's top two values is a constant, decided on values, not entries: a Run
        /// entry holds several values (a call's results, a block's), none of them a constant, so the second
        /// value is the top entry's own where it is a Run of two or more, and else the next entry's.
        /// Precondition: the stack holds at least two values, as a validated binary operation's operands.
        [[nodiscard]] bool topValuesHoldAConstant() const
        {
            auto const& top = _stack.back();
            if (top.kind == EntryKind::Constant)
                return true;
            if (top.kind == EntryKind::Run && top.runCount >= 2)
                return false;
            return _stack[_stack.size() - 2].kind == EntryKind::Constant;
        }

        /// Lowers a mul and the add right after it that takes its product as one operation
        /// (MultiplyAddTable): the add's other operand is the entry below the factors, and the sum goes where
        /// the add's would. Neither factor may be a constant: a constant right factor folds into the mul's
        /// immediate twin, and the left one stays the mul's.
        /// @return Whether it did; the add is then lowered too.
        [[nodiscard]] bool lowerMultiplyAdd(binary::Instruction const& instruction)
        {
            // A mul is never the body's last instruction, its end (run() requires it), so the next one
            // exists.
            auto const& add = _source.body[_position + 1];
            auto const fusion = std::ranges::find_if(MultiplyAddTable, [&](MultiplyAddRow const& row) {
                return row.multiply == instruction.opcode && row.add == add.opcode;
            });
            // Validation typed the add: its other operand is on the stack, below the factors.
            if (fusion == MultiplyAddTable.end() || topValuesHoldAConstant() || !mergesInstructions())
                return false;
            auto right = pop();
            auto left = pop();
            auto addend = pop();
            auto const addendSource = readable(addend);
            auto const leftSource = readable(left);
            auto const rightSource = readable(right);
            ++_position;
            auto const result = resultOf(fusion->fused, resultTypeOf(fusion->add), addend.slot);
            emit(fusion->fused, { result.slot, leftSource, rightSource, addendSource }, {});
            pushResult(result);
            return true;
        }

        /// Lowers the comparison of @p row and the br_if or if right after it as one operation, where
        /// FusionTable fuses the two and the br_if moves no values.
        /// @return Whether it did; the br_if or if is then lowered too.
        [[nodiscard]] bool lowerFused(LoweringRow const& row, binary::Instruction const& instruction)
        {
            // A comparison is never the body's last instruction, its end (run() requires it), so the next
            // one exists.
            auto const& branch = _source.body[_position + 1];
            auto const* fusion = fusionOf(instruction.opcode, branch.opcode);
            if (fusion == nullptr || !mergesInstructions())
                return false;
            auto const unary = row.form == OperationForm::Unary;
            // The comparison's operands are i32 or i64, one slot each, and its result would take the first.
            auto const resultSlot = _top - (unary ? 1U : 2U);
            auto* target = static_cast<Control*>(nullptr);
            auto label = Label {};
            if (branch.opcode == Opcode::BrIf)
            {
                target = &controlAt(branch.a);
                label = labelOf(*target);
                if (label.slots > 0 && resultSlot - label.slots != label.destination)
                    return false;
            }
            auto right = unary ? Entry {} : pop();
            auto left = pop();
            auto const leftSource = readable(left);
            auto const folds = !unary && right.kind == EntryKind::Constant;
            auto const rightSource = unary || folds ? 0 : readable(right);
            materializeAll();
            auto const loop = label.poll == LoopPoll::Yes;
            auto const plain = loop ? fusion->fusedLoop : fusion->fused;
            auto const folded = loop ? fusion->immediateLoop : fusion->immediate;
            auto const operation = folds ? folded : plain;
            if (folds)
                emit(operation, { leftSource }, { right.constant, NoPending });
            else if (unary)
                emit(operation, { leftSource }, { NoPending });
            else
                emit(operation, { leftSource, rightSource }, { NoPending });
            ++_position;
            if (target != nullptr)
                bindTarget(*target, _code.size() - 1);
            else
                enterBlock(branch, ControlKind::If, static_cast<uint32_t>(_code.size() - 1));
            return true;
        }

        /// Lowers select and typed select: the result goes to the first value's home slot.
        void lowerSelect()
        {
            auto condition = pop();
            auto second = pop();
            auto first = pop();
            auto const firstSource = readable(first);
            auto const secondSource = readable(second);
            emit(operationFor(SelectOperations, first.type),
                 { first.slot, firstSource, secondSource, readable(condition) },
                 {});
            push(Entry { .type = first.type });
        }

        /// The address type of memory @p memory, as a value type: memory.size's and memory.grow's.
        [[nodiscard]] ValueType addressValueType(uint32_t memory) const
        {
            auto const type = _context.memoryTypes[memory].limits.addressType;
            return ValueType { .kind = type == binary::AddressType::I64 ? binary::ValueKind::I64
                                                                        : binary::ValueKind::I32 };
        }

        /// Whether the registers hold memory @p memory's bytes (State::memory0): memory 0, unshared.
        [[nodiscard]] bool registersHold(uint32_t memory) const
        {
            return memory == 0 && _context.memoryTypes[0].sharing != binary::Sharing::Shared;
        }

        /// Whether the registers hold memory @p memory's bytes (registersHold()) and its addresses are i32:
        /// the memory the memory-0 twins, the fused loads and the inline atomic accesses of an unshared
        /// memory reach.
        [[nodiscard]] bool registersHoldI32Memory(uint32_t memory) const
        {
            return registersHold(memory)
                   && _context.memoryTypes[memory].limits.addressType == binary::AddressType::I32;
        }

        /// The access operation of @p row on @p instruction's memory: its memory64 twin where that memory's
        /// addresses are 64-bit. What LoadIndexed runs for a memory other than memory 0.
        [[nodiscard]] OperationId accessOperation(LoweringRow const& row,
                                                  binary::Instruction const& instruction) const
        {
            return _context.memoryTypes[instruction.b].limits.addressType == binary::AddressType::I64
                       ? row.memory64
                       : row.operation;
        }

        /// Emits the load or store of @p row over @p slots, for @p instruction's memory, offset and lane: to
        /// an unshared memory 0, the row's own operation of the memory's address type, a lane access's lane
        /// after the offset; to any other unshared memory, @p indexed naming the memory, that operation and
        /// the lane; to a shared memory, memory 0 included, @p shared naming them alike (D5).
        void emitAccess(LoweringRow const& row,
                        binary::Instruction const& instruction,
                        OperationId indexed,
                        OperationId shared,
                        std::initializer_list<uint32_t> slots)
        {
            auto const memory = instruction.b;
            auto const access = accessOperation(row, instruction);
            auto const lane = binary::memoryAccessRowOf(row.opcode).shape == binary::VectorShape::Lane;
            if (!registersHold(memory))
                emit(_context.memoryTypes[memory].sharing == binary::Sharing::Shared ? shared : indexed,
                     slots,
                     { instruction.c,
                       indexedAccessWord(
                           IndexedAccess { .memory = memory, .access = access, .lane = instruction.lane }) });
            else if (lane)
                emit(access, slots, { instruction.c, instruction.lane });
            else
                emit(access, slots, { instruction.c });
        }

        /// Lowers a Load row: the address's slot to the value, in the address's home slot. A lane load's
        /// vector, above the address, is moved to its home slots first, where the access finds it.
        void lowerLoad(LoweringRow const& row, binary::Instruction const& instruction)
        {
            auto const& access = binary::memoryAccessRowOf(row.opcode);
            auto vector = Entry {};
            if (access.shape == binary::VectorShape::Lane)
                vector = pop();
            auto address = pop();
            auto const source = readable(address);
            if (access.shape == binary::VectorShape::Lane)
                Require(homed(vector) == address.slot + 1);
            // Its signature is its address type's (Special); the value's type is the access's.
            auto const result =
                resultOf(accessOperation(row, instruction), ValueType { .kind = access.value }, address.slot);
            emitAccess(
                row, instruction, OperationId::LoadIndexed, OperationId::LoadShared, { result.slot, source });
            pushResult(result);
        }

        /// Lowers a Store row: the value's slot to memory at the address's.
        void lowerStore(LoweringRow const& row, binary::Instruction const& instruction)
        {
            auto value = pop();
            auto address = pop();
            auto const addressSource = readable(address);
            auto const valueSource = readable(value);
            emitAccess(row,
                       instruction,
                       OperationId::StoreIndexed,
                       OperationId::StoreShared,
                       { addressSource, valueSource });
        }

        /// Lowers an atomic access, wait or notify: @p operation over the address and the @p operands
        /// operands above it, each moved to its home slot (homed()), the result in the address's where
        /// @p result names its type. Its immediates are the static offset, then @p named where it has one.
        void lowerAtomic(OperationId operation,
                         binary::Instruction const& instruction,
                         uint32_t operands,
                         std::optional<uint64_t> named,
                         std::optional<ValueType> result)
        {
            auto popped = std::array<Entry, 2> {};
            for (auto& operand: popped | std::views::take(operands) | std::views::reverse)
                operand = pop();
            auto const address = pop();
            auto const base = homed(address);
            for (auto const index: std::views::iota(0U, operands))
                Require(homed(popped.at(index)) == base + 1 + index);
            if (binary::pollsAtomic(instruction.opcode))
                emitAtomicPoll();
            // A wait's site reads no traced reference from a local (addSite()'s precondition): a collection
            // another fiber runs while it waits reads the operands below it.
            if (operation == OperationId::AtomicWait)
                materializeTracedForwarders();
            auto const offset = _code.size();
            if (named)
                emit(operation, { base }, { instruction.c, *named });
            else
                emit(operation, { base }, { instruction.c });
            // A wait is a site, its operands those below its own: it may suspend its fiber while another of
            // the store sweeps, as a call may (recordBounds()).
            if (operation == OperationId::AtomicWait)
                addSite(offset);
            if (result)
                push(Entry { .type = *result });
        }

        /// Where an atomic access of memory @p memory finds its bytes inline (InlineAtomicTable): in the
        /// registers for an unshared memory 0, through the store for a shared memory; nullopt where it has no
        /// inline operation, a memory of i64 addresses or an unshared memory other than memory 0.
        [[nodiscard]] std::optional<AtomicReach> inlineAtomicReachOf(uint32_t memory) const
        {
            if (registersHoldI32Memory(memory))
                return AtomicReach::UnsharedMemory0;
            auto const& type = _context.memoryTypes[memory];
            if (type.sharing == binary::Sharing::Shared
                && type.limits.addressType == binary::AddressType::I32)
                return AtomicReach::Shared;
            return std::nullopt;
        }

        /// Lowers an atomic access of @p row: its InlineAtomicTable operation where the memory has one
        /// (inlineAtomicReachOf()), naming a shared memory by its index; AtomicAccess, naming the memory and
        /// the row, for every other.
        void lowerAtomicAccess(binary::AtomicAccessRow const& row, binary::Instruction const& instruction)
        {
            auto const& operation = binary::atomicOperationRow(row.operation);
            auto const result = operation.valueResults != 0 ? std::optional { row.value } : std::nullopt;
            if (auto const reach = inlineAtomicReachOf(instruction.b))
            {
                // Every access has its row (LoweringTable.hpp's inlineAtomicRowsFitTheirOperations()).
                lowerAtomic(inlineAtomicRowOf(row.operation, row.widthBytes).operationFor(*reach),
                            instruction,
                            operation.valueOperands,
                            *reach == AtomicReach::Shared ? std::optional { uint64_t { instruction.b } }
                                                          : std::nullopt,
                            result);
                return;
            }
            lowerAtomic(
                OperationId::AtomicAccess,
                instruction,
                operation.valueOperands,
                indexPairWord(instruction.b, static_cast<uint32_t>(&row - binary::AtomicAccessTable.data())),
                result);
        }

        /// Lowers wait, notify or the fence (@p operation) by its binary::AtomicSynchronizationTable row.
        void lowerAtomicSynchronization(OperationId operation, binary::Instruction const& instruction)
        {
            auto const found = std::ranges::find(binary::AtomicSynchronizationTable,
                                                 instruction.opcode,
                                                 &binary::AtomicSynchronizationRow::opcode);
            Require(found != binary::AtomicSynchronizationTable.end());
            auto const& row = *found;
            if (!row.widthBytes)
            {
                emitAtomicPoll();
                emit(operation, {}, {});
            }
            else
                lowerAtomic(operation,
                            instruction,
                            row.operandCount,
                            indexPairWord(instruction.b, *row.widthBytes),
                            ValueType { .kind = *row.result });
        }

        /// Emits the Atomic poll (AtomicPoll) where the body is an observed one (D10); a production body has
        /// none.
        void emitAtomicPoll()
        {
            if (_form == BodyForm::Observed)
                emit(OperationId::AtomicPoll, {}, {});
        }

        /// Lowers memory.size of @p memory into a fresh slot.
        void lowerMemorySize(uint32_t memory)
        {
            auto const slot = _top;
            push(Entry { .type = addressValueType(memory) });
            emit(OperationId::MemorySize, { slot }, { memory });
        }

        /// Lowers memory.grow of @p memory: the delta's slot to the result, in the delta's home slot.
        void lowerMemoryGrow(uint32_t memory)
        {
            auto delta = pop();
            auto const source = readable(delta);
            emit(OperationId::MemoryGrow, { delta.slot, source }, { memory });
            push(Entry { .type = addressValueType(memory) });
        }

        /// The value type of an index, a size or a delta of @p table: its address type's.
        [[nodiscard]] ValueType tableAddressValueType(uint32_t table) const
        {
            return ValueType { .kind = _context.tables[table].limits.addressType == binary::AddressType::I64
                                           ? binary::ValueKind::I64
                                           : binary::ValueKind::I32 };
        }

        /// Lowers a bulk operation of three operands, its destination, its source or value and its count, to
        /// @p operation over their slots, naming the indices @p indices (indexPairWord()).
        void lowerBulk(OperationId operation, Word indices)
        {
            auto count = pop();
            auto source = pop();
            auto destination = pop();
            emit(operation, { readable(destination), readable(source), readable(count) }, { indices });
        }

        /// Lowers memory.fill or memory.copy, @p operation, of the memories @p first and @p second
        /// (memory.fill names one): to its memory-0 twin (MemoryZeroTwins) where every memory it names is
        /// memory 0 and that memory's addresses are i32, to @p operation and its indices otherwise.
        void lowerMemoryBulk(OperationId operation, uint32_t first, uint32_t second)
        {
            auto const twin = std::ranges::find(MemoryZeroTwins, operation, &MemoryZeroTwin::generic);
            Require(twin != MemoryZeroTwins.end());
            if (!registersHoldI32Memory(first) || !registersHoldI32Memory(second))
            {
                lowerBulk(operation, indexPairWord(first, second));
                return;
            }
            auto count = pop();
            auto source = pop();
            auto destination = pop();
            emit(twin->memory0, { readable(destination), readable(source), readable(count) }, {});
        }

        /// Lowers table.get of @p table: the element at the index, in the index's home slot.
        void lowerTableGet(uint32_t table)
        {
            auto index = pop();
            emit(OperationId::TableGet, { index.slot, readable(index) }, { table });
            push(Entry { .type = _context.tables[table].element });
        }

        /// Lowers table.set of @p table.
        void lowerTableSet(uint32_t table)
        {
            auto value = pop();
            auto index = pop();
            emit(OperationId::TableSet, { readable(index), readable(value) }, { table });
        }

        /// Lowers table.size of @p table into a fresh slot.
        void lowerTableSize(uint32_t table)
        {
            auto const slot = _top;
            push(Entry { .type = tableAddressValueType(table) });
            emit(OperationId::TableSize, { slot }, { table });
        }

        /// Lowers table.grow of @p table: the initial reference's and the delta's slots to the result, in the
        /// reference's home slot.
        void lowerTableGrow(uint32_t table)
        {
            auto delta = pop();
            auto init = pop();
            emit(OperationId::TableGrow, { init.slot, readable(init), readable(delta) }, { table });
            push(Entry { .type = tableAddressValueType(table) });
        }

        /// Lowers ref.null of @p type into fresh slots: an operation that makes the null of its hierarchy,
        /// its immediate the bottom, which names no type of the module or of a store (nullSlots()).
        void lowerRefNull(ValueType const& type)
        {
            auto const slot = _top;
            push(Entry { .type = type });
            emit(OperationId::RefNull,
                 { slot },
                 { heapWord(runtime::bottomOf(type.heap, runtime::SectionKinds { _context.module.types })) });
        }

        /// Lowers ref.func of @p function into fresh slots.
        void lowerRefFunc(uint32_t function)
        {
            auto const slot = _top;
            push(Entry { .type = ValueType { .kind = binary::ValueKind::Ref,
                                             .nullable = binary::Nullable::No,
                                             .heap = { .kind = binary::AbstractHeapType::Func } } });
            emit(OperationId::RefFunc, { slot }, { function });
        }

        /// Lowers ref.is_null: the reference's slots to an i32 in its home slot.
        void lowerRefIsNull()
        {
            auto reference = pop();
            emit(OperationId::RefIsNull, { reference.slot, readable(reference) }, {});
            push(Entry { .type = binary::I32 });
        }

        /// Lowers ref.as_non_null: the reference, checked, to its home slots, of its type made non-null.
        void lowerRefAsNonNull()
        {
            auto reference = pop();
            emit(OperationId::RefAsNonNull, { reference.slot, readable(reference) }, {});
            auto type = reference.type;
            type.nullable = binary::Nullable::No;
            push(Entry { .type = type });
        }

        /// Lowers global.get of @p global into a fresh slot, or into a local (resultOf()).
        void lowerGlobalGet(uint32_t global)
        {
            auto const type = _context.globalType(global);
            auto const operation = operationFor(GlobalGetOperations, type);
            auto const result = resultOf(operation, type, _top);
            emit(operation, { result.slot }, { global });
            pushResult(result);
        }

        /// Lowers global.set of @p global from the operand on top.
        void lowerGlobalSet(uint32_t global)
        {
            auto value = pop();
            emit(operationFor(GlobalSetOperations, value.type), { readable(value) }, { global });
        }

        /// Lowers call, call_indirect, call_ref and their return_call twins (CallTable): the arguments are
        /// materialized into consecutive slots on top, where the callee's frame begins and where its results
        /// come back to. A function of the module's own code is called by code index, any other through the
        /// store. Only the arguments are materialized: the callee's frame begins above every other entry,
        /// and no callee writes the caller's locals, so a forwarded local or a constant below stays valid. A
        /// call that keeps its frame is a site (addSite()), its operands those below its arguments: the
        /// arguments are the callee's locals, as in the reference interpreter.
        void lowerCall(binary::Instruction const& instruction)
        {
            auto callee = CalleeKind::Table;
            auto typeIndex = instruction.a;
            switch (instruction.opcode)
            {
                case Opcode::Call:
                case Opcode::ReturnCall:
                    callee =
                        _context.importsFunction(instruction.a) ? CalleeKind::Import : CalleeKind::Internal;
                    typeIndex = _context.functionType(instruction.a);
                    break;
                case Opcode::CallRef:
                case Opcode::ReturnCallRef: callee = CalleeKind::Reference; break;
                default: break;
            }
            auto const* row = callOf(instruction.opcode, callee);
            Require(row != nullptr);
            // The callee's table index or reference is above the arguments, read before the frame overlaps
            // it.
            auto operandSlot = uint32_t { 0 };
            if (callSlots(callee) == 2)
            {
                auto operand = pop();
                operandSlot = readable(operand);
            }
            auto const& type = _context.module.funcType(typeIndex);
            auto const& slots = _context.typeSlots[typeIndex];
            auto const argumentSlot = _top - static_cast<uint32_t>(slots.params);
            materializeValues(argumentSlot);
            if (row->mode == CallMode::Call)
                materializeTracedForwarders();
            auto const offset = _code.size();
            switch (callee)
            {
                case CalleeKind::Internal:
                    emit(row->operation,
                         { argumentSlot },
                         { instruction.a - static_cast<uint32_t>(_context.importedFunctions.size()) });
                    break;
                case CalleeKind::Import: emit(row->operation, { argumentSlot }, { instruction.a }); break;
                case CalleeKind::Table:
                    emit(row->operation, { argumentSlot, operandSlot }, { instruction.a, instruction.b });
                    break;
                case CalleeKind::Reference:
                    emit(row->operation, { argumentSlot, operandSlot }, { instruction.a });
                    break;
            }
            truncate(_height - static_cast<uint32_t>(type.params.size()), argumentSlot);
            if (row->mode == CallMode::Call)
            {
                addSite(offset);
                pushRun(
                    type.results, static_cast<uint32_t>(slots.results), OperandNodeKind::Results, typeIndex);
            }
        }

        // --- Exceptions ---

        /// Lowers throw of @p tag: its payload materialized into consecutive slots on top, the operation, and
        /// a site whose operands are those below the payload, which the store holds while the exception is
        /// allocated.
        void lowerThrow(uint32_t tag)
        {
            auto const typeIndex = _context.tagType(tag);
            auto const payloadSlot = _top - static_cast<uint32_t>(_context.typeSlots[typeIndex].params);
            materializeValues(payloadSlot);
            materializeTracedForwarders();
            auto const offset = _code.size();
            emit(OperationId::Throw, { payloadSlot }, { tag });
            truncate(_height - static_cast<uint32_t>(_context.module.funcType(typeIndex).params.size()),
                     payloadSlot);
            addSite(offset);
        }

        /// Lowers throw_ref: the operation reads the exnref where it is, and its site's operands are those
        /// below it.
        void lowerThrowRef()
        {
            auto reference = pop();
            auto const slot = readable(reference);
            materializeTracedForwarders();
            auto const offset = _code.size();
            emit(OperationId::ThrowRef, { slot }, {});
            addSite(offset);
        }

        /// Lowers try_table: a block, every entry below it materialized, whose handler record names its catch
        /// clauses and the try_table around it. A clause's label is counted from outside the try_table: its
        /// values go to that label's slots, and it continues at the label's loop start, at its end once that
        /// is lowered (a chain like the branches'), or returns for the function's label.
        void lowerTryTable(binary::Instruction const& instruction)
        {
            materializeAll();
            auto const clauses = binary::catchClausesOf(_source, instruction);
            auto const clausesBegin = static_cast<uint32_t>(_function.catches.size());
            for (auto const& clause: clauses)
            {
                auto& control = controlAt(clause.label);
                auto const label = labelOf(control);
                auto record = CatchRecord { .kind = clause.kind,
                                            .tag = clause.tag,
                                            .target = 0,
                                            .resultSlot = label.destination,
                                            .poll = label.poll,
                                            .continuation = CatchContinuation::Branch };
                switch (control.kind)
                {
                    case ControlKind::Function: record.continuation = CatchContinuation::Return; break;
                    case ControlKind::Loop: record.target = control.loopStart; break;
                    default:
                        record.target = control.pendingCatches;
                        control.pendingCatches = static_cast<uint32_t>(_function.catches.size());
                        break;
                }
                Require(_function.catches.size() < _function.catches.capacity());
                _function.catches.push_back(record);
            }
            enterBlock(instruction, ControlKind::TryTable, NoPending);
            _controls.back().outerHandler = _handler;
            Require(_function.handlers.size() < _function.handlers.capacity());
            _function.handlers.push_back(
                HandlerRecord { .labelDepth = labelDepth(),
                                .clausesBegin = clausesBegin,
                                .clausesCount = static_cast<uint32_t>(clauses.size()),
                                .parent = _handler });
            _handler = static_cast<uint32_t>(_function.handlers.size() - 1);
        }

        // --- GC instructions ---

        /// The struct type the module's type @p index is.
        [[nodiscard]] binary::StructType const& structTypeAt(uint32_t index) const
        {
            return std::get<binary::StructType>(_context.module.types.at(index).composite);
        }

        /// The storage type of the elements of the array type the module's type @p index is.
        [[nodiscard]] binary::StorageType const& elementStorageAt(uint32_t index) const
        {
            return std::get<binary::ArrayType>(_context.module.types.at(index).composite).element.storage;
        }

        /// The element word (elementWord()) of the array type the module's type @p index is.
        [[nodiscard]] Word elementWordAt(uint32_t index) const
        {
            return elementWord(garbagecollection::storageKindOf(elementStorageAt(index)));
        }

        /// The reference to a new object of the module's type @p index: what an allocation pushes.
        [[nodiscard]] static ValueType newObjectType(uint32_t index) noexcept
        {
            return binary::concreteRef(index, binary::Nullable::No);
        }

        /// Lowers a GC instruction (AggregateOperationTable) to @p row's operation. An allocation is a site:
        /// its operands, the forwarded locals of traced references below them made Slot entries first
        /// (materializeTracedForwarders()), are what a collection the allocation runs reads and rewrites.
        void lowerAggregate(AggregateOperationRow const& row, binary::Instruction const& instruction)
        {
            auto const operation = row.operation;
            auto const type = instruction.a;
            switch (instruction.opcode)
            {
                case Opcode::StructNew: {
                    auto slots = uint32_t { 0 };
                    for (auto const& field: structTypeAt(type).fields)
                        slots += widthOf(binary::unpackedType(field.storage));
                    lowerAllocationOver(operation,
                                        static_cast<uint32_t>(structTypeAt(type).fields.size()),
                                        slots,
                                        { type },
                                        type);
                    return;
                } // uncovered(case-return-brace)
                case Opcode::ArrayNew:
                    lowerAllocationOver(operation,
                                        2,
                                        widthOf(binary::unpackedType(elementStorageAt(type))) + 1,
                                        { type },
                                        type);
                    return;
                case Opcode::ArrayNewFixed:
                    lowerAllocationOver(operation,
                                        instruction.b,
                                        instruction.b * widthOf(binary::unpackedType(elementStorageAt(type))),
                                        { type, instruction.b },
                                        type);
                    return;
                case Opcode::StructNewDefault: lowerAllocationAfter(operation, 0, type, type); return;
                case Opcode::ArrayNewDefault: lowerAllocationAfter(operation, 1, type, type); return;
                case Opcode::ArrayNewData:
                case Opcode::ArrayNewElem:
                    lowerAllocationAfter(operation, 2, indexPairWord(type, instruction.b), type);
                    return;
                case Opcode::StructGet:
                case Opcode::StructGetS:
                case Opcode::StructGetU: {
                    auto reference = pop();
                    emit(operation,
                         { reference.slot, readable(reference) },
                         { _context.fieldWordOf(type, instruction.b) });
                    push(Entry {
                        .type = binary::unpackedType(structTypeAt(type).fields.at(instruction.b).storage) });
                    return;
                }
                case Opcode::StructSet: {
                    auto value = pop();
                    auto reference = pop();
                    emit(operation,
                         { readable(reference), readable(value) },
                         { _context.fieldWordOf(type, instruction.b) });
                    return;
                }
                case Opcode::ArrayGet:
                case Opcode::ArrayGetS:
                case Opcode::ArrayGetU: {
                    auto index = pop();
                    auto reference = pop();
                    emit(operation,
                         { reference.slot, readable(reference), readable(index) },
                         { elementWordAt(type) });
                    push(Entry { .type = binary::unpackedType(elementStorageAt(type)) });
                    return;
                }
                case Opcode::ArraySet: {
                    auto value = pop();
                    auto index = pop();
                    auto reference = pop();
                    emit(operation,
                         { readable(reference), readable(index), readable(value) },
                         { elementWordAt(type) });
                    return;
                }
                case Opcode::ArrayLen: {
                    auto reference = pop();
                    emit(operation, { reference.slot, readable(reference) }, {});
                    push(Entry { .type = binary::I32 });
                    return;
                }
                case Opcode::ArrayFill: {
                    auto count = pop();
                    auto value = pop();
                    auto offset = pop();
                    auto reference = pop();
                    emit(operation,
                         { readable(reference), readable(offset), readable(value), readable(count) },
                         { elementWordAt(type) });
                    return;
                }
                case Opcode::ArrayCopy: lowerArrayCopy(operation, type); return;
                case Opcode::ArrayInitData:
                case Opcode::ArrayInitElem: {
                    auto count = pop();
                    auto source = pop();
                    auto destination = pop();
                    auto reference = pop();
                    // array.init_data decodes its elements by their storage kind; array.init_elem's are
                    // references.
                    auto const kind = instruction.opcode == Opcode::ArrayInitData
                                          ? garbagecollection::storageKindOf(elementStorageAt(type))
                                          : garbagecollection::StorageKind::Ref;
                    emit(operation,
                         { readable(reference), readable(destination), readable(source), readable(count) },
                         { indexPairWord(instruction.b, std::to_underlying(kind)) });
                    return;
                }
                case Opcode::RefI31: {
                    auto value = pop();
                    emit(operation, { value.slot, readable(value) }, {});
                    push(Entry { .type = ValueType { .kind = binary::ValueKind::Ref,
                                                     .nullable = binary::Nullable::No,
                                                     .heap = { .kind = binary::AbstractHeapType::I31 } } });
                    return;
                }
                case Opcode::I31GetS:
                case Opcode::I31GetU: {
                    auto reference = pop();
                    emit(operation, { reference.slot, readable(reference) }, {});
                    push(Entry { .type = binary::I32 });
                    return;
                }
                case Opcode::RefEq: {
                    auto right = pop();
                    auto left = pop();
                    emit(operation, { left.slot, readable(left), readable(right) }, {});
                    push(Entry { .type = binary::I32 });
                    return;
                }
                case Opcode::RefTest:
                case Opcode::RefTestNull: {
                    auto reference = pop();
                    emit(operation, { reference.slot, readable(reference) }, { castWord(instruction.type) });
                    push(Entry { .type = binary::I32 });
                    return;
                }
                case Opcode::RefCast:
                case Opcode::RefCastNull: {
                    auto reference = pop();
                    emit(operation, { reference.slot, readable(reference) }, { castWord(instruction.type) });
                    push(Entry { .type = instruction.type });
                    return;
                }
                case Opcode::AnyConvertExtern:
                case Opcode::ExternConvertAny: {
                    auto reference = pop();
                    emit(operation, { reference.slot, readable(reference) }, {});
                    auto converted = reference.type;
                    converted.heap = { .kind = instruction.opcode == Opcode::AnyConvertExtern
                                                   ? binary::AbstractHeapType::Any
                                                   : binary::AbstractHeapType::Extern };
                    push(Entry { .type = converted });
                    return;
                }
                default: break; // uncovered(aggregate-without-case)
            }
            // Every row of AggregateOperationTable has a case above.
            core::unreachable(); // uncovered(aggregate-without-case)
        } // uncovered(aggregate-without-case)

        /// Lowers an allocation that keeps its @p operands operands, @p slots slots, on the stack across it:
        /// struct.new's fields, array.new's value and length, array.new_fixed's values. They are homed from
        /// their first's slot, which the operation names and writes the new object's reference to; the site
        /// holds them, so a collection the allocation runs rewrites a reference among them in place before
        /// the operation reads it (D18).
        void lowerAllocationOver(OperationId operation,
                                 uint32_t operands,
                                 uint32_t slots,
                                 std::initializer_list<uint64_t> immediates,
                                 uint32_t type)
        {
            auto const base = _top - slots;
            materializeValues(base);
            materializeTracedForwarders();
            auto const offset = _code.size();
            emit(operation, { base }, immediates);
            addSite(offset);
            truncate(_height - operands, base);
            push(Entry { .type = newObjectType(type) });
        }

        /// Lowers an allocation that reads its @p operands operands (at most two, numbers) before it
        /// allocates: struct.new_default, array.new_default, array.new_data, array.new_elem. They are popped,
        /// so the site holds only what is below them; the new object's reference goes to the first's home
        /// slot, or a fresh one where there is none.
        void lowerAllocationAfter(OperationId operation, uint32_t operands, uint64_t immediate, uint32_t type)
        {
            auto popped = std::array<Entry, 2> {};
            for (auto& operand: popped | std::views::take(operands) | std::views::reverse)
                operand = pop();
            auto const destination = operands > 0 ? popped[0].slot : _top;
            auto reads = std::array<uint32_t, 2> {};
            for (auto const index: std::views::iota(uint32_t { 0 }, operands))
                reads.at(index) = readable(popped.at(index));
            materializeTracedForwarders();
            auto const offset = _code.size();
            switch (operands)
            {
                case 0: emit(operation, { destination }, { immediate }); break;
                case 1: emit(operation, { destination, reads[0] }, { immediate }); break;
                default: emit(operation, { destination, reads[0], reads[1] }, { immediate }); break;
            }
            addSite(offset);
            push(Entry { .type = newObjectType(type) });
        }

        /// Lowers array.copy: its five operands homed from the destination's slot (ArrayCopyOperands), which
        /// its one slot operand names.
        void lowerArrayCopy(OperationId operation, uint32_t type)
        {
            auto popped = std::array<Entry, 5> {};
            for (auto& operand: popped | std::views::reverse)
                operand = pop();
            auto const base = homed(popped[0]);
            Require(homed(popped[1]) == base + ArrayCopyOperands::DestinationOffset);
            Require(homed(popped[2]) == base + ArrayCopyOperands::Source);
            Require(homed(popped[3]) == base + ArrayCopyOperands::SourceOffset);
            Require(homed(popped[4]) == base + ArrayCopyOperands::Count);
            emit(operation, { base }, { elementWordAt(type) });
        }

        /// The block, loop, if and try_table labels open: every control but the function's body.
        [[nodiscard]] uint32_t labelDepth() const noexcept
        {
            return static_cast<uint32_t>(_controls.size() - 1);
        }

        /// Materializes, ahead of a site's operation, every forwarded local of a traced reference
        /// (holdsTracedReferences()) among the entries the site will make nodes for (stackNode()): no operand
        /// node reads such a reference from a local, which may hold another by the time a collection reads
        /// the node (OperandNode), so a collection reads, and updates, the operand's own. The walk is
        /// stackNode()'s, which follows it, and a forwarded local of any other type costs nothing.
        void materializeTracedForwarders()
        {
            for (auto const index: std::views::iota(firstWithoutNode(), _stack.size()))
            {
                auto const& entry = _stack[index];
                if (entry.kind == EntryKind::Local
                    && holdsTracedReferences(entry.type, _context.module.types))
                    materializeChain(entry.local);
            }
        }

        /// Records the call or throw whose operation starts at @p codeOffset as a site: the operand stack
        /// now, below its arguments or payload, the innermost try_table around it and the labels open.
        /// Precondition: materializeTracedForwarders() ran ahead of the operation.
        void addSite(std::size_t codeOffset)
        {
            // Reserved at the bound (recordBounds()), as every record vector: outgrowing it breaks the bound.
            Require(_function.sites.size() < _function.sites.capacity());
            _function.sites.push_back(SiteRecord { .codeOffset = static_cast<uint32_t>(codeOffset),
                                                   .operands = stackNode(),
                                                   .innermostHandler = _handler,
                                                   .labelDepth = labelDepth() });
        }

        /// The node of the whole operand stack (OperandNode): each entry on top without a current node, a new
        /// one or a run shrunk since its node was made, gets one, from the lowest of them up. Entries with a
        /// current node form a prefix of the stack, as only the top entry changes, so the walk stops at the
        /// first, and each entry gets a node once, a run once more per site it shrank before.
        /// @return The top entry's node; NoNode for an empty stack.
        [[nodiscard]] uint32_t stackNode()
        {
            for (auto const index: std::views::iota(firstWithoutNode(), _stack.size()))
            {
                auto& entry = _stack[index];
                auto const parent = index == 0 ? NoNode : _stack[index - 1].node;
                entry.node = makeNode(entry, parent);
                entry.nodeCount = entry.kind == EntryKind::Run ? entry.runCount : 1;
                ++_work;
            }
            return _stack.empty() ? NoNode : _stack.back().node;
        }

        /// The lowest of the entries on top without a current node: a new one, or a run shrunk since its node
        /// was made. Entries with a current node form a prefix of the stack, as only the top entry changes.
        [[nodiscard]] std::size_t firstWithoutNode() const noexcept
        {
            auto const current = [](Entry const& entry) {
                return entry.node != NoNode
                       && (entry.kind != EntryKind::Run || entry.nodeCount == entry.runCount);
            };
            auto first = _stack.size();
            while (first > 0 && !current(_stack[first - 1]))
                --first;
            return first;
        }

        /// Appends the node of @p entry, over the stack node @p parent.
        /// @return Its index.
        [[nodiscard]] uint32_t makeNode(Entry const& entry, uint32_t parent)
        {
            auto node = OperandNode { .kind = OperandNodeKind::Slot,
                                      .parent = parent,
                                      .source = entry.slot,
                                      .typeOrSignature = std::to_underlying(entry.type.kind),
                                      .count = 1 };
            switch (entry.kind)
            {
                case EntryKind::Slot: break;
                case EntryKind::Local:
                    node.kind = OperandNodeKind::Local;
                    node.source = localSlot(entry.local);
                    break;
                case EntryKind::Constant: node.kind = OperandNodeKind::Constant; break;
                case EntryKind::Run:
                    node.kind = entry.runKind;
                    node.typeOrSignature = entry.runType;
                    node.count = entry.runCount;
                    break;
            }
            Require(_function.operands.size() < _function.operands.capacity());
            _function.operands.push_back(node);
            return static_cast<uint32_t>(_function.operands.size() - 1);
        }

        // --- Control flow ---

        /// The params and results of the block, loop or if @p instruction opens.
        [[nodiscard]] BlockSignature blockSignature(binary::Instruction const& instruction) const
        {
            switch (instruction.blockKind)
            {
                case binary::BlockType::Kind::Empty: return {};
                case binary::BlockType::Kind::Value:
                    return { .params = {},
                             .results = std::span { &instruction.type, 1 },
                             .paramSlots = 0,
                             .resultSlots = widthOf(instruction.type) };
                case binary::BlockType::Kind::TypeIndex: break;
            }
            auto const& type = _context.module.funcType(instruction.a);
            auto const& slots = _context.typeSlots[instruction.a];
            // Both are on the operand stack, within the frame's slots (frameSlotsOf()).
            return { .params = type.params,
                     .results = type.results,
                     .paramSlots = static_cast<uint32_t>(slots.params),
                     .resultSlots = static_cast<uint32_t>(slots.results),
                     .typeIndex = instruction.a };
        }

        /// Opens @p control: the validator's label high-water mark sized the stack, so it never reallocates.
        void enterControl(Control control)
        {
            Require(_controls.size() < _controls.capacity());
            _controls.push_back(control);
        }

        /// Opens the block, loop or if of @p instruction over the params on top, every entry of the stack
        /// materialized already. @p ifTarget is an if's target word, which its else or end resolves.
        void enterBlock(binary::Instruction const& instruction, ControlKind kind, uint32_t ifTarget)
        {
            auto const signature = blockSignature(instruction);
            enterControl(Control { .kind = kind,
                                   .instruction = &instruction,
                                   .signature = signature,
                                   .baseHeight = _height - static_cast<uint32_t>(signature.params.size()),
                                   .baseSlot = _top - signature.paramSlots,
                                   .loopStart = static_cast<uint32_t>(_code.size()),
                                   .ifTarget = ifTarget,
                                   .deadEnd = instruction.endIndex });
        }

        /// The control @p depth labels out from the innermost, the function's body last.
        [[nodiscard]] Control& controlAt(uint32_t depth)
        {
            Require(depth < _controls.size());
            ++_work;
            return _controls[_controls.size() - 1 - depth];
        }

        /// Lowers if: the operation continues at the else branch or the end when the condition is zero.
        void lowerIf(binary::Instruction const& instruction)
        {
            auto condition = pop();
            auto const source = readable(condition);
            materializeAll();
            emit(OperationId::If, { source }, { NoPending });
            enterBlock(instruction, ControlKind::If, static_cast<uint32_t>(_code.size() - 1));
        }

        /// Lowers else: the then branch jumps over it to the end, and the else branch starts from the if's
        /// params again, in their slots.
        void lowerElse()
        {
            auto& control = _controls.back();
            Require(control.kind == ControlKind::If);
            if (_reachability == Reachability::Reachable)
            {
                materializeAll();
                emit(OperationId::Jump, {}, { NoPending });
                bindTarget(control, _code.size() - 1);
            }
            resolve(control.ifTarget);
            truncate(control.baseHeight, control.baseSlot);
            pushRun(control.signature.params,
                    control.signature.paramSlots,
                    OperandNodeKind::Params,
                    control.signature.typeIndex);
            control.kind = ControlKind::Else;
            _reachability = Reachability::Reachable;
        }

        /// Leaves the stack as it is at the end of @p control after dead code: its results, in their slots.
        void replaceByResults(Control const& control)
        {
            truncate(control.baseHeight, control.baseSlot);
            pushRun(control.signature.results,
                    control.signature.resultSlots,
                    OperandNodeKind::Results,
                    control.signature.typeIndex);
        }

        /// Lowers end: the branches to a block resolve here, with its results in its slots. The function's
        /// end returns them.
        void lowerEnd()
        {
            auto& control = _controls.back();
            if (control.kind == ControlKind::Function)
            {
                if (_reachability == Reachability::Reachable)
                {
                    materializeAll();
                    // The validator left exactly the results on the stack.
                    Require(_top - control.signature.resultSlots == control.baseSlot);
                }
                if (_reachability == Reachability::Reachable || control.pending != NoPending)
                {
                    resolve(control.pending);
                    emit(OperationId::Return, { control.baseSlot }, {});
                }
                _controls.pop_back();
                return;
            }
            if (_reachability == Reachability::Reachable)
                materializeAll();
            else
                replaceByResults(control);
            if (control.kind == ControlKind::If)
                resolve(control.ifTarget);
            if (control.kind == ControlKind::TryTable)
                _handler = control.outerHandler;
            resolve(control.pending);
            resolveCatches(control.pendingCatches);
            _controls.pop_back();
            _reachability = Reachability::Reachable;
        }

        /// Lowers br to the label @p depth out: its values materialized and moved into the label's slots,
        /// once, then a jump; to the function's body, a return.
        void lowerBr(uint32_t depth)
        {
            auto& control = controlAt(depth);
            if (control.kind == ControlKind::Function)
            {
                lowerReturn();
                return;
            }
            auto const label = labelOf(control);
            auto const source = _top - label.slots;
            materializeValues(source);
            if (label.slots > 0 && source != label.destination)
                emit(OperationId::MoveRange, { label.destination, source }, { label.slots });
            emit(label.poll == LoopPoll::Yes ? OperationId::JumpLoop : OperationId::Jump, {}, { NoPending });
            bindTarget(control, _code.size() - 1);
        }

        /// Lowers br_if, br_on_null and br_on_non_null: one operation, which moves the label's values
        /// when it branches where they are not in the label's slots, and polls to a loop label
        /// (ConditionalBranchTable).
        void lowerConditionalBranch(binary::Instruction const& instruction)
        {
            auto const* row = conditionalBranchOf(instruction.opcode);
            Require(row != nullptr);
            auto& control = controlAt(instruction.a);
            auto const label = labelOf(control);
            auto condition = Entry {};
            auto conditionSlot = uint32_t { 0 };
            auto source = uint32_t { 0 };
            if (instruction.opcode == Opcode::BrOnNonNull)
            {
                // The reference is the label's last value, so it must be in its home slot to go along.
                materializeAll();
                condition = pop();
                conditionSlot = condition.slot;
                source = _top + widthOf(condition.type) - label.slots;
            }
            else
            {
                condition = pop();
                conditionSlot = readable(condition);
                source = _top - label.slots;
                materializeAll();
            }
            auto const moves = label.slots > 0 && source != label.destination;
            auto const loop = label.poll == LoopPoll::Yes;
            if (moves)
                emit(loop ? row->moveLoop : row->move,
                     { conditionSlot, label.destination, source },
                     { (Word { label.slots } << 32U) | NoPending });
            else
                emit(loop ? row->branchLoop : row->branch, { conditionSlot }, { NoPending });
            bindTarget(control, _code.size() - 1);
            if (instruction.opcode == Opcode::BrOnNull)
            {
                // Past a br_on_null the reference is not null.
                condition.type.nullable = binary::Nullable::No;
                push(condition);
            }
        }

        /// Lowers br_on_cast and br_on_cast_fail (CastBranchTable): one operation, which moves the label's
        /// values when it branches where they are not in the label's slots, and polls to a loop label. The
        /// reference is the label's last value, so it is in its home slot, from where the values end; falling
        /// through, it stays there, of the cast's other type: the source without the target's nullability
        /// past br_on_cast (castDifference()), the target past br_on_cast_fail.
        void lowerCastBranch(binary::Instruction const& instruction)
        {
            auto const* row = castBranchOf(instruction.opcode);
            Require(row != nullptr);
            auto& control = controlAt(instruction.a);
            auto const label = labelOf(control);
            materializeAll();
            auto const reference = pop();
            auto const source = _top + widthOf(reference.type) - label.slots;
            auto const moves = label.slots > 0 && source != label.destination;
            auto const loop = label.poll == LoopPoll::Yes;
            auto const cast = castWord(instruction.type);
            if (moves)
                emit(loop ? row->moveLoop : row->move,
                     { reference.slot, label.destination },
                     { cast, (Word { label.slots } << 32U) | NoPending });
            else
                emit(loop ? row->branchLoop : row->branch, { reference.slot }, { cast, NoPending });
            bindTarget(control, _code.size() - 1);
            auto fallthrough = instruction.type;
            if (instruction.opcode == Opcode::BrOnCast)
            {
                fallthrough = instruction.castSource();
                if (instruction.type.nullable == binary::Nullable::Yes)
                    fallthrough.nullable = binary::Nullable::No;
            }
            push(Entry { .type = fallthrough });
        }

        /// Lowers br_table: the values' run is shared, and each label's record names its target, the slots
        /// its values go to, and whether it polls.
        void lowerBrTable(binary::Instruction const& instruction)
        {
            auto index = pop();
            auto const indexSource = readable(index);
            auto const labels = binary::labelsOf(_source, instruction);
            // Every label carries values of the same widths: the default's.
            auto const slots = labelOf(controlAt(labels.back())).slots;
            auto const source = _top - slots;
            materializeValues(source);
            Require(_code.size() + operationRow(OperationId::BrTable).words
                        + (labels.size() * BranchTableEntryWords)
                    <= _code.capacity());
            emit(OperationId::BrTable, { indexSource, source }, { slots, labels.size() - 1 });
            for (auto const depth: labels)
            {
                auto& control = controlAt(depth);
                auto const label = labelOf(control);
                _code.push_back((Word { label.destination } << 32U) | NoPending);
                bindTarget(control, _code.size() - 1);
                _code.push_back(Word { std::to_underlying(label.poll) });
            }
        }

        /// Lowers return, and a br to the function's body: the results are materialized into their home
        /// slots, which are consecutive, and the first of them returned.
        void lowerReturn()
        {
            auto const first = _top - _function.resultSlots;
            materializeValues(first);
            emit(OperationId::Return, { first }, {});
        }

        /// Skips the dead code after a terminator: up to the innermost block's end, or an if's else.
        void skipDeadCode()
        {
            auto const& control = _controls.back();
            auto const hasElse = control.kind == ControlKind::If
                                 && control.instruction->elseIndex != control.instruction->endIndex;
            _position = hasElse ? control.instruction->elseIndex : control.deadEnd;
            _reachability = Reachability::Unreachable;
        }

        /// Points the target word at @p word to @p control's label: a loop's start, or the chain of
        /// branches its end resolves.
        void bindTarget(Control& control, std::size_t word)
        {
            ++_work;
            auto& target = _code[word];
            if (control.kind == ControlKind::Loop)
            {
                target = (target & ~BranchTargetMask) | control.loopStart;
                return;
            }
            target = (target & ~BranchTargetMask) | control.pending;
            control.pending = static_cast<uint32_t>(word);
        }

        /// Points every target word of the chain from @p head to the code's end, and empties the chain.
        void resolve(uint32_t& head)
        {
            auto const here = static_cast<uint32_t>(_code.size());
            while (head != NoPending)
            {
                auto& target = _code[head];
                head = static_cast<uint32_t>(target & BranchTargetMask);
                target = (target & ~BranchTargetMask) | here;
            }
        }

        /// Points every catch clause of the chain from @p head to the code's end, and empties the chain.
        void resolveCatches(uint32_t& head)
        {
            auto const here = static_cast<uint32_t>(_code.size());
            while (head != NoPending)
            {
                auto& record = _function.catches[head];
                head = record.target;
                record.target = here;
            }
        }

        // --- The abstract operand stack ---

        /// Where the result of @p operation goes: straight into local L where the next instruction is
        /// local.set L or local.tee L, the operation's row says its handler writes its one-slot result after
        /// reading every operand (ResultWrite::AfterOperands), and no entry forwards L's value (its old value
        /// is then read by no one after the operation); the local.set or local.tee is then lowered with it,
        /// and saves its move. Else, and always in a debug body, to @p home, the result's home slot.
        /// @param operation What computes the result: for a load to another memory, the access LoadIndexed
        ///        runs.
        /// @param type The result's type.
        /// @param home The home slot of the entry the result is pushed as.
        [[nodiscard]] Result resultOf(OperationId operation, ValueType type, uint32_t home)
        {
            auto const& next = _source.body[_position + 1];
            auto const set = next.opcode == Opcode::LocalSet || next.opcode == Opcode::LocalTee;
            if (!set || !mergesInstructions() || operationRow(operation).result != ResultWrite::AfterOperands
                || _chains.heads[next.a] != NoEntry)
                return Result { .type = type, .slot = home, .target = ResultTarget::Operand };
            ++_position;
            return Result { .type = type,
                            .slot = localSlot(next.a),
                            .target =
                                next.opcode == Opcode::LocalSet ? ResultTarget::Local : ResultTarget::Tee,
                            .local = next.a };
        }

        /// Pushes @p result: as a new entry in its home slot, or as one forwarding the local a local.tee
        /// wrote it to; one a local.set wrote is not on the stack.
        void pushResult(Result const& result)
        {
            switch (result.target)
            {
                case ResultTarget::Operand: push(Entry { .type = result.type }); break;
                case ResultTarget::Local: break;
                case ResultTarget::Tee: pushLocal(result.local); break;
            }
        }

        /// Pops the operand on top into @p local, after materializing every entry forwarding the local's
        /// old value, and only those.
        /// @return The popped entry, which local.tee pushes again: its value is the local's now.
        [[nodiscard]] Entry setLocal(uint32_t local)
        {
            auto value = pop();
            // The local's own value written back changes nothing: its forwarders stay forwarders.
            if (value.kind == EntryKind::Local && value.local == local)
                return value;
            materializeChain(local);
            auto const target = localSlot(local);
            switch (value.kind)
            {
                case EntryKind::Slot:
                case EntryKind::Run:
                    emit(operationFor(MoveOperations, value.type), { target, value.slot }, {});
                    break;
                case EntryKind::Local:
                    emit(operationFor(MoveOperations, value.type), { target, localSlot(value.local) }, {});
                    break;
                case EntryKind::Constant: emit(OperationId::Const64, { target }, { value.constant }); break;
            }
            return value;
        }

        /// Pushes an entry forwarding @p local.
        void pushLocal(uint32_t local)
        {
            push(Entry { .kind = EntryKind::Local, .type = runOf(local).type, .local = local });
        }

        /// Pushes @p entry at the top: its home slot is the top's, a forwarded local joins its chain, and
        /// an entry not in its slot joins the index list.
        void push(Entry entry)
        {
            // The validator's operand high-water mark sized the stack, so it never reallocates.
            Require(_stack.size() < _stack.capacity());
            auto const position = static_cast<uint32_t>(_stack.size());
            entry.slot = _top;
            entry.height = _height;
            _top += widthOf(entry.type);
            ++_height;
            _maxTop = std::max(_maxTop, _top);
            entry.olderForwarder = NoEntry;
            if (entry.kind == EntryKind::Local)
            {
                auto& newest = _chains.heads[entry.local];
                // Reserved at forwardingInstructions(), which loweringPeakBound() counts too.
                if (newest == NoEntry)
                    _started.push_back(entry.local);
                entry.olderForwarder = newest;
                newest = position;
            }
            if (entry.kind != EntryKind::Slot)
                _unmaterialized.push_back(position);
            _stack.push_back(entry);
            ++_work;
        }

        /// Pushes the values of @p types, in their slots, as one entry: what a block leaves on the stack
        /// after dead code, in O(1) whatever its arity.
        /// @param slots The slots of @p types.
        /// @param kind Whether @p types are a function type's results or its params, as a node names them.
        /// @param typeIndex The module's index of that function type, where @p types are more than one value.
        void pushRun(std::span<ValueType const> types,
                     uint32_t slots,
                     OperandNodeKind kind,
                     uint32_t typeIndex)
        {
            if (types.empty())
                return;
            if (types.size() == 1)
            {
                push(Entry { .type = types.front() });
                return;
            }
            Require(_stack.size() < _stack.capacity());
            _stack.push_back(Entry { .kind = EntryKind::Run,
                                     .slot = _top,
                                     .height = _height,
                                     .runTypes = types.data(),
                                     .runCount = static_cast<uint32_t>(types.size()),
                                     .runKind = kind,
                                     .runType = typeIndex });
            _top += slots;
            _height += static_cast<uint32_t>(types.size());
            _maxTop = std::max(_maxTop, _top);
            ++_work;
        }

        /// Pops the value on top: an entry, or the last value of a run, which the run then loses.
        [[nodiscard]] Entry pop()
        {
            Require(!_stack.empty());
            ++_work;
            auto& top = _stack.back();
            if (top.kind == EntryKind::Run)
            {
                auto const type = top.runTypes[top.runCount - 1];
                --top.runCount;
                _top -= widthOf(type);
                --_height;
                if (top.runCount == 0)
                    _stack.pop_back();
                return Entry { .type = type, .slot = _top, .height = _height };
            }
            auto const entry = top;
            removeTop();
            return entry;
        }

        /// Removes the entry on top: a forwarded local leaves its chain, of which it is the newest, and an
        /// entry not in its slot the index list, of which it is the last.
        void removeTop()
        {
            auto const entry = _stack.back();
            _stack.pop_back();
            auto const position = static_cast<uint32_t>(_stack.size());
            if (entry.kind == EntryKind::Local)
                leaveChain(entry, position);
            if (!_unmaterialized.empty() && _unmaterialized.back() == position)
                _unmaterialized.pop_back();
            _top = entry.slot;
            _height = entry.height;
        }

        /// Unlinks @p entry, at @p position, from its local's chain, whose newest forwarder it is.
        void leaveChain(Entry const& entry, uint32_t position)
        {
            auto& newest = _chains.heads[entry.local];
            Require(newest == position);
            newest = entry.olderForwarder;
        }

        /// Cuts the stack back to @p height values, the top at @p slot: what dead code leaves of it at a
        /// block's else or end. Each entry is removed once, and a run straddling the cut shrinks in O(1).
        void truncate(uint32_t height, uint32_t slot)
        {
            while (!_stack.empty() && _stack.back().height >= height)
            {
                removeTop();
                ++_work;
            }
            if (!_stack.empty() && _stack.back().kind == EntryKind::Run
                && _stack.back().height + _stack.back().runCount > height)
            {
                _stack.back().runCount = height - _stack.back().height;
                ++_work;
            }
            _height = height;
            _top = slot;
        }

        /// The slot an operation reads @p entry from: its own, its local's, or, for a constant, its home
        /// slot once the constant is materialized there.
        [[nodiscard]] uint32_t readable(Entry const& entry)
        {
            switch (entry.kind)
            {
                case EntryKind::Slot:
                case EntryKind::Run: break;
                case EntryKind::Local: return localSlot(entry.local);
                case EntryKind::Constant: materialize(entry); break;
            }
            return entry.slot;
        }

        /// Copies what @p entry holds into its home slot, unless it is there already.
        void materialize(Entry const& entry)
        {
            switch (entry.kind)
            {
                // Every caller passes a forwarded local or a constant: what is in its slot already, an
                // entry of no index list and no chain, never comes here.
                // uncovered-begin(materialize-in-slot)
                case EntryKind::Slot:
                case EntryKind::Run: return;
                // uncovered-end(materialize-in-slot)
                case EntryKind::Local:
                    emit(
                        operationFor(MoveOperations, entry.type), { entry.slot, localSlot(entry.local) }, {});
                    break;
                case EntryKind::Constant:
                    emit(OperationId::Const64, { entry.slot }, { entry.constant });
                    break;
            }
            ++_work;
        }

        /// Materializes the entry of the index list's last position, and drops it from the list.
        void materializeLast()
        {
            auto const position = _unmaterialized.back();
            _unmaterialized.pop_back();
            auto& entry = _stack[position];
            if (entry.kind == EntryKind::Slot)
                return; // Its local's chain materialized it already.
            materialize(entry);
            // Every entry above it is in its slot, so a forwarder is the newest of its chain.
            if (entry.kind == EntryKind::Local)
                leaveChain(entry, position);
            entry.kind = EntryKind::Slot;
            entry.olderForwarder = NoEntry;
        }

        /// Materializes every entry not in its slot: at a block boundary and a conditional branch, after
        /// which code on either path reads every entry from its slot.
        void materializeAll()
        {
            while (!_unmaterialized.empty())
                materializeLast();
        }

        /// Materializes the entries not in their slot from @p slot up: the values a terminator carries,
        /// whatever is below them being dead.
        void materializeValues(uint32_t slot)
        {
            while (!_unmaterialized.empty() && _stack[_unmaterialized.back()].slot >= slot)
                materializeLast();
        }

        /// Materializes every entry forwarding @p local, which then holds its value in its own slot.
        void materializeChain(uint32_t local)
        {
            auto position = std::exchange(_chains.heads[local], NoEntry);
            while (position != NoEntry)
            {
                auto& entry = _stack[position];
                materialize(entry);
                position = entry.olderForwarder;
                entry.kind = EntryKind::Slot;
                entry.olderForwarder = NoEntry;
            }
        }

        /// Appends @p operation with its slot operands and immediates, as OperationTable lays it out.
        void emit(OperationId operation,
                  std::initializer_list<uint32_t> slots,
                  std::initializer_list<uint64_t> immediates)
        {
            auto const& row = operationRow(operation);
            Require(slots.size() == row.slots && immediates.size() == row.immediates);
            // The capacity is the function's bound (codeBoundWords()); outgrowing it breaks the published
            // bound.
            Require(_code.size() + row.words <= _code.capacity());
            _code.push_back(Word { std::to_underlying(operation) });
            auto const operands = std::span { slots.begin(), slots.size() };
            for (auto const pair: std::views::iota(std::size_t { 0 }, (operands.size() + 1) / 2))
            {
                auto word = Word { operands[2 * pair] };
                if ((2 * pair) + 1 < operands.size())
                    word |= Word { operands[(2 * pair) + 1] } << 32U;
                _code.push_back(word);
            }
            _code.insert(_code.end(), immediates.begin(), immediates.end());
        }

        binary::Function const& _source;
        binary::FuncType const& _type;
        ModuleContext const& _context;
        LoweredFunction& _function;
        BodyForm _form;       ///< Which form of the function's body it lowers.
        FunctionStops _stops; ///< Where a debug body's stops are recorded.
        LoweringVector<Word>& _code;
        LoweringVector<LocalRun> _localRuns;
        LoweringVector<Entry> _stack;
        LoweringVector<uint32_t> _unmaterialized; ///< The positions of entries not in their slot, rising.
        ChainTable& _chains; ///< Each local's newest forwarder, by local index; NoEntry for none.
        /// The locals whose chain this function started (a head left NoEntry), at most one per local.get or
        /// local.tee, reserved for all of them: what run() resets.
        LoweringVector<uint32_t> _started;
        LoweringVector<Control> _controls; ///< The open blocks, the function's body first.
        uint32_t _handler = NoHandler;     ///< The innermost try_table open: its HandlerRecord.
        uint32_t _top = 0;                 ///< The home slot of the next entry pushed.
        uint32_t _maxTop = 0;              ///< The highest _top reached: the frame's slots.
        uint32_t _height = 0;              ///< The values on the stack.
        std::size_t _position = 0;         ///< The body index of the instruction being lowered.
        Reachability _reachability = Reachability::Reachable;
        uint64_t _work = 0;
    };

    /// The most slots a frame of @p function may take, in 64 bits: its params' and locals' slots, then two
    /// per operand of its deepest operand stack (validate::FrameShape::maxOperands) or its results' slots,
    /// whichever is more (the frame holds its results, whether or not its body pushes them).
    [[nodiscard]] uint64_t frameSlotsOf(validate::ValidatedModule const& validated, uint32_t codeIndex)
    {
        auto const& module = validated.module();
        auto const& function = module.code[codeIndex];
        auto const& type = module.funcType(function.typeIndex);
        auto resultSlots = uint64_t { 0 };
        for (auto const& result: type.results)
            resultSlots += widthOf(result);
        auto slots = std::max(uint64_t { 2 } * validated.frameShape(codeIndex).maxOperands, resultSlots);
        for (auto const& param: type.params)
            slots += widthOf(param);
        for (auto const& run: function.locals)
            slots += uint64_t { run.count } * widthOf(run.type);
        return slots;
    }

    /// The words of @p module's set of debug stops (LoweredModule::debugStops()): a bit per instruction.
    [[nodiscard]] uint64_t debugStopWords(binary::Module const& module) noexcept
    {
        constexpr auto BitsPerWord = uint64_t { std::numeric_limits<uint64_t>::digits };
        auto instructions = uint64_t { 0 };
        for (auto const& function: module.code)
            instructions += function.body.size();
        return (instructions + BitsPerWord - 1) / BitsPerWord;
    }

    /// The refusal of function @p codeIndex of @p validated for a shape no 32-bit operand names: a frame
    /// of more than MaxFrameSlots slots, or code that may pass a 32-bit branch target.
    /// @return The refusal, or nothing where the function's shape is lowerable.
    /// @param debugCode Whether it is lowered to debug code.
    [[nodiscard]] std::optional<LoweringError> unnameableShape(validate::ValidatedModule const& validated,
                                                               uint32_t codeIndex,
                                                               runtime::DebugCode debugCode)
    {
        if (auto const slots = frameSlotsOf(validated, codeIndex); slots > MaxFrameSlots)
            return LoweringError { .codeIndex = codeIndex,
                                   .requested = slots,
                                   .limit = MaxFrameSlots,
                                   .reason = LoweringFailure::FrameSlots };
        // The observed body's bound is never below the function's own; debug code has no such body.
        auto const form = debugCode == runtime::DebugCode::Emitted ? BodyForm::Debug : BodyForm::Observed;
        if (auto const words = codeBoundWords(validated.module().code[codeIndex], form); words > MaxCodeWords)
            // uncovered-begin(code-words-past-32-bits)
            return LoweringError { .codeIndex = codeIndex,
                                   .requested = words,
                                   .limit = MaxCodeWords,
                                   .reason = LoweringFailure::CodeWords };
        // uncovered-end(code-words-past-32-bits)
        return std::nullopt;
    }

    /// The LoweringFailure of each runtime::ArenaRefusalReason of the arena, indexed by the reason.
    inline constexpr auto RefusalFailures =
        std::to_array<LoweringFailure>({ LoweringFailure::Budget, LoweringFailure::HostMemory });

    /// Lowers every function of @p validated into @p functions, reserving each one's bound first; a
    /// function of a shape no 32-bit operand names (unnameableShape()) refuses the module before anything
    /// is allocated.
    /// @param debugCode Whether to lower each to a debug body, its only one.
    /// @param codeIndex Set to the function being lowered, which a refusal names; NoFunction before the
    /// first.
    [[nodiscard]] std::expected<LoweringStats, LoweringError> lowerFunctions(
        validate::ValidatedModule const& validated,
        runtime::DebugCode debugCode,
        runtime::ICountingArena& arena,
        LoweredBodies& bodies,
        uint32_t& codeIndex)
    {
        auto const& module = validated.module();
        // A frame or code that no 32-bit operand names is refused before anything is allocated.
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(module.code.size())))
        {
            if (auto const refusal = unnameableShape(validated, index, debugCode))
                return std::unexpected(*refusal);
        }
        auto const importedGlobals = importedGlobalTypes(module, &arena);
        auto const importedFunctions = importedTypeIndices(module, binary::ExternKind::Func, &arena);
        auto const importedTags = importedTypeIndices(module, binary::ExternKind::Tag, &arena);
        auto const typeSlots = typeSlotsOf(module, &arena);
        auto const memoryTypes = memoryTypesOf(module, &arena);
        auto const tables = tableTypesOf(module, &arena);
        auto const fields = fieldTableOf(module, &arena);
        auto const context = ModuleContext { .module = module,
                                             .importedGlobals = importedGlobals,
                                             .importedFunctions = importedFunctions,
                                             .typeSlots = typeSlots,
                                             .memoryTypes = memoryTypes,
                                             .tables = tables,
                                             .importedTags = importedTags,
                                             .firstField = fields.firstField,
                                             .fieldWords = fields.words };
        auto const debug = debugCode == runtime::DebugCode::Emitted;
        auto const ordinals =
            debug ? binary::firstInstructionOrdinals(module, LoweringAllocator<uint32_t> { &arena })
                  : LoweringVector<uint32_t>(&arena);
        auto mostLocals = uint64_t { 0 };
        for (auto const& function: module.code)
            mostLocals = std::max(mostLocals, localsOf(module.funcType(function.typeIndex), function));
        auto chains = ChainTable { .heads = LoweringVector<uint32_t>(&arena) };
        chains.heads.assign(static_cast<std::size_t>(mostLocals), NoEntry);
        auto stats = LoweringStats {};
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(module.code.size())))
        {
            codeIndex = index;
            auto const reservation = loweringReservation(module, index, debugCode);
            if (auto const reserved = arena.reserve(reservation); !reserved)
                return std::unexpected(
                    LoweringError { .codeIndex = index, .requested = reservation, .limit = arena.budget() });
            // What the reservation covers, allocated first so that it draws on it: the records of every
            // function with the first, then this function's local-initialization runs and code bound.
            if (bodies.functions.empty())
            {
                auto const observed = debug ? uint64_t { 0 } : observedBodyCount(module);
                if (debug)
                    bodies.debugStops.assign(static_cast<std::size_t>(debugStopWords(module)), 0);
                bodies.functions.reserve(module.code.size());
                bodies.observed.reserve(observed);
                bodies.productionSet.reserve(module.code.size());
                if (observed > 0)
                    bodies.observedSet.reserve(module.code.size());
            }
            auto const& source = module.code[index];
            auto const lowerBody = [&](LoweredFunction& function, BodyForm form) {
                function.localInit.reserve(source.locals.size());
                function.code.reserve(codeBoundWords(source, form));
                auto const records = recordBounds(source, form);
                function.sites.reserve(records.sites);
                function.handlers.reserve(records.handlers);
                function.catches.reserve(records.catches);
                function.operands.reserve(records.operands);
                auto const stops =
                    debug ? FunctionStops { .firstOrdinal = ordinals[index], .bits = bodies.debugStops }
                          : FunctionStops {};
                stats.work +=
                    FunctionLowering(context, validated, index, function, form, stops, chains, &arena).run();
            };
            stats.bodyUnits += bodyUnits(source);
            lowerBody(bodies.functions.emplace_back(&arena), ownBodyForm(debugCode));
            if (!debug && atomicPollSites(source) > 0)
            {
                stats.observedBodyUnits += bodyUnits(source);
                lowerBody(bodies.observed.emplace_back(&arena), BodyForm::Observed);
            }
        }
        indexBodies(bodies);
        return stats;
    }

    /// Writes every operation's header word for @p dispatch (headerWord()): lowering emits OperationIds,
    /// which TailCall code replaces by the addresses of their handlers. One pass over the code, linear.
    void threadCode(LoweredBodies& bodies, Dispatch dispatch, runtime::DebugCode debugCode)
    {
        auto const thread = [dispatch, debugCode](LoweredFunction& function) {
            auto const code = std::span { function.code };
            auto offset = std::size_t { 0 };
            while (offset < code.size())
            {
                auto const operation = static_cast<OperationId>(code[offset]);
                auto const extent = operationExtent(operation, code.subspan(offset));
                code[offset] = headerWord(dispatch, operation, debugCode);
                offset += extent;
            }
        };
        std::ranges::for_each(bodies.functions, thread);
        std::ranges::for_each(bodies.observed, thread);
    }
} // namespace

RecordBounds recordBounds(binary::Function const& function, BodyForm form) noexcept
{
    auto bounds = RecordBounds { .catches = function.catchClauses.size() };
    for (auto const& instruction: function.body)
    {
        switch (instruction.opcode)
        {
            case Opcode::Call:
            case Opcode::CallIndirect:
            case Opcode::CallRef:
            case Opcode::Throw:
            case Opcode::ThrowRef:
            case Opcode::MemoryAtomicWait32:
            case Opcode::MemoryAtomicWait64: ++bounds.sites; break;
            case Opcode::TryTable: ++bounds.handlers; break;
            default:
                // A GC allocation may collect, which reads the frame at the operation (D5).
                if (auto const* const aggregate = aggregateOperationOf(instruction.opcode);
                    aggregate != nullptr && aggregate->allocation == Allocation::Allocates)
                    ++bounds.sites;
                break;
        }
    }
    if (form == BodyForm::Debug)
    {
        bounds.sites += function.body.size();
        bounds.operands = function.body.size() + bounds.sites
                          + static_cast<uint64_t>(std::ranges::count_if(
                              function.body, [](binary::Instruction const& instruction) {
                                  return wideArithmeticRowOf(instruction.opcode) != nullptr;
                              }));
        return bounds;
    }
    // Nodes are made for the stacks of sites only.
    if (bounds.sites > 0)
        bounds.operands = function.body.size() + bounds.sites;
    return bounds;
}

uint64_t loweringReservation(binary::Module const& module, uint32_t codeIndex, runtime::DebugCode debugCode)
{
    Require(codeIndex < module.code.size());
    auto const& function = module.code[codeIndex];
    auto const debug = debugCode == runtime::DebugCode::Emitted;
    auto const form = ownBodyForm(debugCode);
    auto const records = recordBounds(function, form);
    // A body's records and local-initialization runs: its own, and an observed body's again (D10).
    auto const recordBytes =
        (function.locals.size() * sizeof(LocalInitRun)) + (records.sites * sizeof(SiteRecord))
        + (records.handlers * sizeof(HandlerRecord)) + (records.catches * sizeof(CatchRecord))
        + (records.operands * sizeof(OperandNode));
    auto bytes = (codeBoundWords(function, form) * sizeof(Word)) + recordBytes;
    if (!debug && atomicPollSites(function) > 0)
        bytes += (codeBoundWords(function, BodyForm::Observed) * sizeof(Word)) + recordBytes;
    if (codeIndex == 0)
    {
        // Every function's own body and its place in the production set; every observed body and, where
        // there is one, the observed set. Debug code has no observed body, but the set of its stops.
        auto const functions = module.code.size();
        auto const observed = debug ? uint64_t { 0 } : observedBodyCount(module);
        bytes += (functions * (sizeof(LoweredFunction) + sizeof(LoweredFunction const*)))
                 + (observed * sizeof(LoweredFunction));
        if (observed > 0)
            bytes += functions * sizeof(LoweredFunction const*);
        if (debug)
            bytes += debugStopWords(module) * sizeof(uint64_t);
    }
    return bytes;
}

uint64_t loweringPeakBound(validate::ValidatedModule const& module, runtime::DebugCode debugCode)
{
    auto const& source = module.module();
    // The module's tables (lowerFunctions()), each reserved to its size, and the one chain table.
    auto mostLocals = uint64_t { 0 };
    for (auto const& function: source.code)
        mostLocals = std::max(mostLocals, localsOf(source.funcType(function.typeIndex), function));
    auto bytes =
        tableBytes<decltype(ModuleContext::importedGlobals)>(source.importedCount(binary::ExternKind::Global))
        + tableBytes<decltype(ModuleContext::importedFunctions)>(
            source.importedCount(binary::ExternKind::Func))
        + tableBytes<decltype(ModuleContext::importedTags)>(source.importedCount(binary::ExternKind::Tag))
        + tableBytes<decltype(ModuleContext::typeSlots)>(source.types.size())
        + tableBytes<decltype(ModuleContext::memoryTypes)>(source.importedCount(binary::ExternKind::Memory)
                                                           + source.memories.size())
        + tableBytes<decltype(ModuleContext::tables)>(source.importedCount(binary::ExternKind::Table)
                                                      + source.tables.size())
        + tableBytes<decltype(ModuleContext::firstField)>(source.types.size())
        + tableBytes<decltype(ModuleContext::fieldWords)>(structFieldsOf(source))
        + tableBytes<decltype(ChainTable::heads)>(mostLocals);
    // Debug code's first instruction ordinals, one per function and their total.
    if (debugCode == runtime::DebugCode::Emitted)
        bytes += (source.code.size() + 1) * sizeof(uint32_t);
    // What every function keeps, at most its reservation, and while one is lowered, its temporaries, each
    // reserved to its bound, and the copies that fit its code and records to their size, at most its
    // reservation again.
    auto mostTransient = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(source.code.size())))
    {
        auto const& function = source.code[index];
        auto const& type = source.funcType(function.typeIndex);
        auto const& shape = module.frameShape(index);
        auto const reservation = loweringReservation(source, index, debugCode);
        auto const temporaries = (uint64_t { shape.maxOperands } * (sizeof(Entry) + sizeof(uint32_t)))
                                 + ((uint64_t { shape.maxLabels } + 1) * sizeof(Control))
                                 + ((type.params.size() + function.locals.size()) * sizeof(LocalRun))
                                 + (forwardingInstructions(function) * sizeof(uint32_t));
        bytes += reservation;
        mostTransient = std::max(mostTransient, reservation + temporaries);
    }
    return bytes + mostTransient;
}

std::expected<std::shared_ptr<LoweredModule const>, LoweringError> lower(
    validate::ValidatedModule const& module,
    LoweringConfig const& config,
    std::shared_ptr<runtime::ICountingArena> arena,
    std::pmr::memory_resource& recordMemory)
{
    Require(arena != nullptr);
    Require(isAvailable(config.dispatch));
    // The arena's owner while lowering, named before the functions it backs: whatever leaves this function,
    // a return or a throw, destroys the functions first, which give their memory back to a live arena.
    auto const owner = std::move(arena);
    auto const chargedBefore = owner->charged();
    auto const budget = owner->budget();
    auto codeIndex = NoFunction;
    auto stats = std::expected<LoweringStats, LoweringError> {};
    // Constructed within the try: a standard library may allocate bookkeeping in a container's constructor
    // (MSVC's debug containers allocate a proxy, from the process heap: LoweringAllocator), which may fail.
    auto bodies = std::optional<LoweredBodies> {};
    try
    {
        bodies.emplace(owner.get());
        stats = lowerFunctions(module, config.debugCode, *owner, *bodies, codeIndex);
    }
    catch (std::bad_alloc const&)
    {
        // The arena refused an allocation, for its budget or for the host's memory. What was allocated
        // unwinds with the throw; what is left of the reservation is returned here.
        owner->release(owner->reserved());
        auto const refusal = owner->lastRefusal();
        Require(refusal.has_value());
        return std::unexpected(
            LoweringError { .codeIndex = codeIndex,
                            .requested = refusal->requested,
                            .limit = budget,
                            .reason = RefusalFailures[std::to_underlying(refusal->reason)] });
    }
    if (!stats)
        return std::unexpected(stats.error());
    threadCode(*bodies, config.dispatch, config.debugCode);
    auto const loweredBytes = owner->charged() - chargedBefore;
    // The module's own record, and its control block, come from @p recordMemory: never from the arena or the
    // arena's upstream, which the record keeps alive and would release before its own storage is returned.
    // Only its contents come from the arena. A refusal there throws std::bad_alloc, which the embedding API
    // refuses as HostMemoryExhausted; the functions, still here then, return their memory to the arena,
    // which owner keeps alive until they have. The record is allocated as LoweredModule, not as the const
    // type it is returned as: Apple's libc++ constructs it with a placement new, which takes no pointer to
    // const.
    return std::allocate_shared<LoweredModule>(std::pmr::polymorphic_allocator<> { &recordMemory },
                                               std::shared_ptr<std::pmr::memory_resource> { owner },
                                               std::move(*bodies),
                                               config.dispatch,
                                               config.debugCode,
                                               config.mode,
                                               loweredBytes,
                                               *stats);
}

} // namespace isoline::interpreter
