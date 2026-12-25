// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/Selector.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/GcSelection.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/FrameAccounting.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/KnownBits.hpp>
#include <isoline/compiler/machine/FoldRules.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/x86_64/LoweringVector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/validate/Subtyping.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler::x86_64
{

using intermediate::BlockId;
using intermediate::Operation;
using intermediate::Type;
using intermediate::ValueId;
using machine::MachineOperand;
using machine::OperandRole;
using machine::PhysicalRegister;
using machine::RegisterClass;
using machine::VirtualRegister;

namespace
{
    /// How many units of work selection does between polls of its cancellation: each instruction it handles,
    /// and each of its operands and immediates (a switch's targets among them) one more.
    constexpr auto CancellationInterval = uint64_t { 65'536 };

    /// What a vector sequence's steps reach beyond the instruction's operands: the access Mem names, and the
    /// lane its lane() immediates are made of.
    struct SequenceContext
    {
        std::optional<MachineOperand> access {}; ///< The access's memory operand; none for no access.
        uint8_t lane = 0;                        ///< The instruction's lane.
        /// A fusion row's Op0–Op2, its pattern's operands (D23); none for the instruction's own.
        std::optional<std::array<ValueId, MaxBitwiseLeaves>> operands {};
        uint8_t fused = 0; ///< A fusion row's Fused immediate.
    };

    /// The V128 constant each register slot of a sequence holds, where one does (P5b D11).
    using SequenceConstants = std::array<std::optional<machine::VectorConstant>, SequenceRegisterSlots>;

    /// The memory form @p step is emitted in, in @p encoding, where the operand its memory form reads as
    /// memory (memoryStepFormOf()) holds one of @p constants: that constant then its rip-relative memory
    /// operand.
    [[nodiscard]] std::optional<MemoryForm> constantMemoryFormOf(SequenceStep const& step,
                                                                 VectorEncoding encoding,
                                                                 SequenceConstants const& constants) noexcept
    {
        auto const memory = memoryStepFormOf(step, encoding);
        if (!memory || !constants[std::to_underlying(step.operands[memory->position].slot)])
            return std::nullopt;
        return memory;
    }

    /// The pseudo-instruction a poll's emitter appends: Poll, PollCountdown, or PollStored for the stored
    /// form.
    [[nodiscard]] constexpr Pseudo pollPseudoOf(EmitterKind kind) noexcept
    {
        if (kind == EmitterKind::Poll)
            return Pseudo::Poll;
        return kind == EmitterKind::PollCountdown ? Pseudo::PollCountdown : Pseudo::PollStored;
    }

    /// An operand that an operation reads only as an access's address: a guard's address may fold into it,
    /// [base + index + displacement], without a register of its own (GuardedAddress).
    struct AddressOperand
    {
        Operation operation; ///< The operation.
        uint8_t operand;     ///< Which of its operands.
    };

    /// Every operand read only as an address. guardAddress's moves an index-clamped address on by its delta
    /// (intermediate::MemoryClamp::Index), emitting nothing; clampAddress's dominating guard gives it only
    /// its selected index (clampAddress32()).
    constexpr auto AddressOperandTable = std::to_array<AddressOperand>({
        { .operation = Operation::Load, .operand = 0 },
        { .operation = Operation::Store, .operand = 0 },
        { .operation = Operation::AtomicLoad, .operand = 0 },
        { .operation = Operation::AtomicStore, .operand = 0 },
        { .operation = Operation::AtomicReadModifyWrite, .operand = 0 },
        { .operation = Operation::AtomicCompareExchange, .operand = 0 },
        { .operation = Operation::LoadVector, .operand = 0 },
        { .operation = Operation::LoadLane, .operand = 0 },
        { .operation = Operation::StoreLane, .operand = 0 },
        { .operation = Operation::GuardAddress, .operand = 0 },
        { .operation = Operation::ClampAddress, .operand = intermediate::DominatingGuardOperand },
    });

    /// Whether @p operation reads its operand at @p position only as an address (AddressOperandTable).
    [[nodiscard]] constexpr bool readsAsAddress(Operation operation, std::size_t position) noexcept
    {
        return std::ranges::any_of(AddressOperandTable, [&](AddressOperand const& row) {
            return row.operation == operation && row.operand == position;
        });
    }

    /// The access widths a bound's bound-less registers are made for at its definition (one bit each, by
    /// log2 of the width): every width a memory access has, SIMD's included.
    constexpr auto BoundLessWidths = uint8_t { 5 };

    /// The bit of an access of @p size bytes in a bound's widths (FunctionSelection::_boundWidths); 0 for a
    /// width BoundLessWidths has none for.
    [[nodiscard]] constexpr uint8_t boundWidthBit(uint64_t size) noexcept
    {
        if (!std::has_single_bit(size) || std::countr_zero(size) >= BoundLessWidths)
            return 0;
        return static_cast<uint8_t>(1U << static_cast<unsigned>(std::countr_zero(size)));
    }

    /// The width of an integer type.
    [[nodiscard]] constexpr IntegerWidth integerWidthOf(Type type) noexcept
    {
        return type == Type::I32 ? IntegerWidth::Bits32 : IntegerWidth::Bits64;
    }

    /// The lea that adds two values of integer @p type: an I32's 32-bit form, which zero-extends its sum.
    [[nodiscard]] constexpr Mnemonic leaOf(Type type) noexcept
    {
        return type == Type::I32 ? Mnemonic::Lea32RM : Mnemonic::Lea64RM;
    }

    /// The width of a float type.
    [[nodiscard]] constexpr FloatWidth floatWidthOf(Type type) noexcept
    {
        return type == Type::F32 ? FloatWidth::Single : FloatWidth::Double;
    }

    /// The bytes a full-width access of @p type moves.
    [[nodiscard]] constexpr uint64_t bytesOf(Type type) noexcept
    {
        return type == Type::I32 || type == Type::F32 ? 4 : 8;
    }

    /// One load form: a load of @p size bytes extended by @p extension into a @p type.
    struct LoadForm
    {
        Type type;                         ///< The result's type.
        uint8_t size;                      ///< The bytes read.
        intermediate::Extension extension; ///< How a narrower read is extended.
        Mnemonic form;                     ///< The instruction.
    };

    /// Every load the IR has, by result type, width and extension.
    constexpr auto LoadFormTable = std::to_array<LoadForm>({
        { Type::I32, 1, intermediate::Extension::Zero, Mnemonic::Movzx32M8 },
        { Type::I32, 1, intermediate::Extension::Sign, Mnemonic::Movsx32M8 },
        { Type::I32, 2, intermediate::Extension::Zero, Mnemonic::Movzx32M16 },
        { Type::I32, 2, intermediate::Extension::Sign, Mnemonic::Movsx32M16 },
        { Type::I32, 4, intermediate::Extension::Zero, Mnemonic::Mov32RM },
        { Type::I32, 4, intermediate::Extension::Sign, Mnemonic::Mov32RM },
        { Type::I64, 1, intermediate::Extension::Zero, Mnemonic::Movzx32M8 },
        { Type::I64, 1, intermediate::Extension::Sign, Mnemonic::Movsx64M8 },
        { Type::I64, 2, intermediate::Extension::Zero, Mnemonic::Movzx32M16 },
        { Type::I64, 2, intermediate::Extension::Sign, Mnemonic::Movsx64M16 },
        { Type::I64, 4, intermediate::Extension::Zero, Mnemonic::Mov32RM },
        { Type::I64, 4, intermediate::Extension::Sign, Mnemonic::Movsxd64M32 },
        { Type::I64, 8, intermediate::Extension::Zero, Mnemonic::Mov64RM },
        { Type::I64, 8, intermediate::Extension::Sign, Mnemonic::Mov64RM },
        { Type::F32, 4, intermediate::Extension::Zero, Mnemonic::MovssRM },
        { Type::F64, 8, intermediate::Extension::Zero, Mnemonic::MovsdRM },
    });

    /// One store form: a store of @p size bytes of a @p type.
    /// What a store's immediate form holds of a constant value.
    enum class StoredImmediate : uint8_t
    {
        None,     ///< It has none: the value goes through a register.
        LowBits,  ///< The value's low bytes, as many as it writes (mov m8, imm8; mov m32, imm32).
        Signed32, ///< A sign-extended 32-bit immediate (mov m64, imm32): only a value that fits one.
    };

    struct StoreForm
    {
        Type type;              ///< The value's type.
        uint8_t size;           ///< The bytes written.
        Mnemonic form;          ///< The instruction.
        Mnemonic immediateForm; ///< The instruction for a constant value, under @c immediate.
        StoredImmediate immediate = StoredImmediate::None; ///< What immediateForm holds.
    };

    /// Every store the IR has, by value type and width. A 2-byte store has no immediate form (the encoder
    /// has no 16-bit immediate field), nor has a float or a vector (v128.store, movdqu: any address).
    constexpr auto StoreFormTable = std::to_array<StoreForm>({
        { Type::I32, 1, Mnemonic::Mov8MR, Mnemonic::Mov8MI, StoredImmediate::LowBits },
        { Type::I32, 2, Mnemonic::Mov16MR, Mnemonic::Mov16MR },
        { Type::I32, 4, Mnemonic::Mov32MR, Mnemonic::Mov32MI, StoredImmediate::LowBits },
        { Type::I64, 1, Mnemonic::Mov8MR, Mnemonic::Mov8MI, StoredImmediate::LowBits },
        { Type::I64, 2, Mnemonic::Mov16MR, Mnemonic::Mov16MR },
        { Type::I64, 4, Mnemonic::Mov32MR, Mnemonic::Mov32MI, StoredImmediate::LowBits },
        { Type::I64, 8, Mnemonic::Mov64MR, Mnemonic::Mov64MI32, StoredImmediate::Signed32 },
        { Type::F32, 4, Mnemonic::MovssMR, Mnemonic::MovssMR },
        { Type::F64, 8, Mnemonic::MovsdMR, Mnemonic::MovsdMR },
        { Type::V128, 16, Mnemonic::MovdquMR, Mnemonic::MovdquMR },
    });

    /// The StoreFormTable row of a store of @p type and @p size.
    [[nodiscard]] constexpr StoreForm const& storeFormOf(Type type, uint8_t size) noexcept
    {
        auto const form = std::ranges::find_if(StoreFormTable, [&](StoreForm const& candidate) {
            return candidate.type == type && candidate.size == size;
        });
        ISOLINE_INVARIANT(form != StoreFormTable.end()); // every store the IR has is a row
        return *form;
    }

    /// An operation a store of its result folds into an instruction in memory with the load of its first
    /// operand (StoredReadModifyWrite): the read-modify-write whose in-memory forms it takes.
    struct StoredOperation
    {
        Operation operation;                     ///< The add, sub, and, or or xor.
        binary::AtomicOperation readModifyWrite; ///< Its AtomicReadModifyWriteTable row.
    };

    /// Every operation a StoredReadModifyWrite folds.
    inline constexpr auto StoredOperationTable = std::to_array<StoredOperation>({
        { Operation::I32Add, binary::AtomicOperation::Add },
        { Operation::I64Add, binary::AtomicOperation::Add },
        { Operation::I32Sub, binary::AtomicOperation::Sub },
        { Operation::I64Sub, binary::AtomicOperation::Sub },
        { Operation::I32And, binary::AtomicOperation::And },
        { Operation::I64And, binary::AtomicOperation::And },
        { Operation::I32Or, binary::AtomicOperation::Or },
        { Operation::I64Or, binary::AtomicOperation::Or },
        { Operation::I32Xor, binary::AtomicOperation::Xor },
        { Operation::I64Xor, binary::AtomicOperation::Xor },
    });

    /// The immediate @p form's immediate form stores of the constant @p value; none when it holds none.
    [[nodiscard]] constexpr std::optional<int64_t> storedImmediateOf(StoreForm const& form,
                                                                     uint64_t value) noexcept
    {
        switch (form.immediate)
        {
            case StoredImmediate::None: return std::nullopt;
            case StoredImmediate::LowBits:
                return form.size == 1
                           ? static_cast<int64_t>(value & 0xffU)
                           : static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(value)));
            case StoredImmediate::Signed32: {
                auto const signedValue = static_cast<int64_t>(value);
                if (signedValue < std::numeric_limits<int32_t>::min()
                    || signedValue > std::numeric_limits<int32_t>::max())
                    return std::nullopt;
                return signedValue;
            }
        }
        return std::nullopt; // uncovered(stored-immediate-without-case)
    }

    /// Whether @p operation's baseline row in @p table emits a comparison whose result is one condition,
    /// which CompareIntoBranch, CompareIntoSelect and CompareIntoTrap fold: an integer compare or zero test,
    /// a float ordering (not eq or ne, whose results combine two flags), or ref.is_null's test of the kind
    /// byte.
    [[nodiscard]] constexpr bool isFoldableComparison(std::span<SelectionRow const> table,
                                                      Operation operation) noexcept
    {
        auto const& range = RowsByOperation[static_cast<std::size_t>(operation)];
        auto const kind = table[range.end - 1].emitter.kind;
        return kind == EmitterKind::Compare || kind == EmitterKind::TestZero
               || kind == EmitterKind::FloatCompare || kind == EmitterKind::RefIsNull;
    }

    /// Whether @p operation's baseline row in @p table is a zero test (i32.eqz, i64.eqz).
    [[nodiscard]] constexpr bool isZeroTest(std::span<SelectionRow const> table, Operation operation) noexcept
    {
        auto const& range = RowsByOperation[static_cast<std::size_t>(operation)];
        return table[range.end - 1].emitter.kind == EmitterKind::TestZero;
    }

    /// Per row of machine::FoldRuleTable, a barrier column of @p instructions entries, each -1 (none yet).
    /// @param instructions The function's instructions.
    /// @param memory What the columns allocate from.
    [[nodiscard]] std::array<std::pmr::vector<int64_t>, machine::FoldRuleTable.size()> barrierColumnsOf(
        uint32_t instructions, std::pmr::memory_resource& memory)
    {
        return [&]<std::size_t... Rows>(std::index_sequence<Rows...>) {
            return std::array { ((void) Rows, std::pmr::vector<int64_t>(instructions, -1, &memory))... };
        }(std::make_index_sequence<machine::FoldRuleTable.size()> {});
    }

    /// What selection decided an instruction is.
    enum class Coverage : uint8_t
    {
        Emitted, ///< Selected by its own row.
        Folded,  ///< Folded into a later instruction's row: emitted by it.
    };

    /// Whether an IR value is a root of a safepoint (P5b Decision D16), whose register must have one
    /// definition.
    enum class RootValue : uint8_t
    {
        No,  ///< It is no root.
        Yes, ///< Some safepoint's roots name it.
    };

    /// Which way a value moves between its register and a host-scratch cell (P5b Decision D15).
    enum class CellTransfer : uint8_t
    {
        Load,  ///< A landing pad's caught value, from its cell.
        Store, ///< A throw's payload value, into its cell.
    };

    /// One function's selection.
    class FunctionSelection
    {
      public:
        FunctionSelection(intermediate::Function const& function,
                          machine::SelectionContext const& context,
                          machine::CpuFeatures features,
                          CallConventions conventions,
                          std::span<SelectionRow const> table,
                          SelectionStatistics& statistics):
            _function { function },
            _context { context },
            _features { features },
            // A module that reloads its context calls under the context-reload row (P5b Decision D7).
            _conventions { CallConventions { .internal = internalConventionRow(context.contextReload),
                                             .host = conventions.host,
                                             .floats = conventions.floats } },
            _table { table },
            _statistics { statistics },
            _memory { context.memory },
            // A function with try_tables keeps the context slot its landing pads reload r14 from, whatever
            // its module's ContextReload says (MachineFunction::contextSlotBytes()).
            _machine { context.memory,
                       context.contextReload,
                       function.handlers().empty() ? machine::contextSlotOf(context.contextReload)
                                                   : machine::ContextSlot::Kept,
                       context.config.spectre == SpectreGuard::Disabled ? SpeculationBarrier::None
                                                                        : context.config.speculationBarrier,
                       context.config.rowContextEntry,
                       safepointRootsFor(context.config.features,
                                         context.lowered.value_or(compiledFeatures()),
                                         context.config.rootPolicy) },
            _writer { _machine, machine::BlockId { 0 } },
            _growth { &context.interruption },
            _definition(function.valueCount(), intermediate::Unnumbered, &_memory),
            _uses(function.valueCount(), 0, &_memory),
            _addressUses(function.valueCount(), 0, &_memory),
            _guardedSlot(function.valueCount(), intermediate::Unnumbered, &_memory),
            _guarded { &_memory },
            _boundWidths(function.valueCount(), 0, &_memory),
            _boundLessSlot(function.valueCount(), intermediate::Unnumbered, &_memory),
            _boundsLess { &_memory },
            _foldedUses(function.valueCount(), 0, &_memory),
            _registers(function.valueCount(), intermediate::Unnumbered, &_memory),
            _roots(function.valueCount(), RootValue::No, &_memory),
            _rows(function.instructionCount(), intermediate::Unnumbered, &_memory),
            _coverage(function.instructionCount(), Coverage::Emitted, &_memory),
            _position(function.instructionCount(), 0, &_memory),
            _blockOf(function.instructionCount(), 0, &_memory),
            _barrierBefore { barrierColumnsOf(function.instructionCount(), _memory) },
            _blocks(function.blockCount(), intermediate::Unnumbered, &_memory),
            _predecessors(function.blockCount(), 0, &_memory),
            _leaderStamp(function.blockCount(), intermediate::Unnumbered, &_memory),
            _leader(function.blockCount(), 0, &_memory),
            _resultTypes { &_memory },
            _parameterTypes { &_memory },
            _frameAccounting { intermediate::frameAccountingOf(function) }
        {
        }

        std::expected<machine::MachineFunction, CompileError> run()
        {
            // A value no row of this target lowers is refused before anything reads its type.
            if (auto lowered =
                    checkValuesLowered(_function,
                                       _context.lowered.value_or(moduleFeatures(machine::Architecture::X64)),
                                       _context.codeIndex);
                !lowered)
                return std::unexpected { lowered.error() };
            readSignature();
            return countUses()
                .and_then([this] { return decide(); })
                .and_then([this] { return emit(); })
                .transform([this] { return std::move(_machine); });
        }

      private:
        // --- Analysis
        // ---------------------------------------------------------------------------------------

        void readSignature()
        {
            auto const& module = _context.module.module();
            Require(_context.codeIndex < module.functions.size());
            auto const& type = module.funcType(module.functions[_context.codeIndex]);
            for (auto const& parameter: type.params)
                _parameterTypes.push_back(typeOf(parameter));
            for (auto const& result: type.results)
                _resultTypes.push_back(typeOf(result));
        }

        /// Every phase's poll, one count across them: every CancellationInterval units of work, the
        /// instruction at @p index and its operands and immediates the work it counts.
        [[nodiscard]] std::expected<void, CompileError> poll(uint32_t index)
        {
            auto const& instruction = _function.instruction(index);
            _handled += 1 + uint64_t { instruction.operands.count } + instruction.immediates.count;
            if (_handled < _nextPoll)
                return {};
            _nextPoll = _handled + CancellationInterval;
            if (_context.interruption.control() == intermediate::WalkControl::Stop)
                return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
            return {};
        }

        /// Every value's definition and use count, every instruction's block and position, the latest
        /// instruction before each that a load may not pass, and every block's incoming edges.
        [[nodiscard]] std::expected<void, CompileError> countUses()
        {
            // The entry block is also entered from the machine function's own entry, which passes the
            // arguments.
            if (_function.blockCount() != 0)
                _predecessors[0] = 1;
            for (auto const block: std::views::iota(uint32_t { 0 }, _function.blockCount()))
            {
                // Per FaultMode, the latest instruction so far a load of it may not pass
                // (machine::FoldRuleTable).
                auto barrier = std::array<int64_t, machine::FoldRuleTable.size()> {};
                barrier.fill(-1);
                for (auto const [position, index]:
                     core::views::enumerate(_function.block(BlockId { block }).instructions))
                {
                    if (auto polled = poll(index); !polled)
                        return polled;
                    auto const& instruction = _function.instruction(index);
                    _position[index] = static_cast<uint32_t>(position);
                    _blockOf[index] = block;
                    if (auto const safepoint = _function.safepointOf(instruction))
                        for (auto const root: _function.operands(safepoint->roots))
                            _roots[std::to_underlying(root)] = RootValue::Yes;
                    for (auto const& rule: machine::FoldRuleTable)
                    {
                        auto const mode = std::to_underlying(rule.faultMode);
                        _barrierBefore[mode][index] = barrier[mode];
                        if (!machine::canFoldLoadAcross(intermediate::effectOf(instruction.operation),
                                                        rule.faultMode))
                            barrier[mode] = static_cast<int64_t>(position);
                    }
                    for (auto const [operand, value]:
                         core::views::enumerate(_function.operands(instruction.operands)))
                    {
                        ++_uses[std::to_underlying(value)];
                        if (readsAsAddress(instruction.operation, static_cast<std::size_t>(operand)))
                            ++_addressUses[std::to_underlying(value)];
                    }
                    for (auto const result: _function.operands(instruction.results))
                        _definition[std::to_underlying(result)] = index;
                    if (instruction.operation == Operation::CheckMemory
                        || instruction.operation == Operation::CheckMemoryContained)
                        noteBoundWidth(index);
                    if (intermediate::isTerminator(instruction.operation))
                    {
                        auto const targets = _function.targets(instruction);
                        auto const leaders = edgeLeadersOf(index, targets);
                        for (auto const [slot, target]: core::views::enumerate(targets))
                            if (leaders[static_cast<std::size_t>(slot)] == static_cast<std::size_t>(slot))
                                ++_predecessors[std::to_underlying(target.block)];
                    }
                }
            }
            return {};
        }

        [[nodiscard]] std::optional<uint32_t> definitionOf(ValueId value) const noexcept
        {
            auto const index = _definition[std::to_underlying(value)];
            if (index == intermediate::Unnumbered)
                return std::nullopt;
            return index;
        }

        /// The constant @p value is, if an integer constant defines it.
        [[nodiscard]] std::optional<uint64_t> constantOf(ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition)
                return std::nullopt;
            auto const& instruction = _function.instruction(*definition);
            if (instruction.operation != Operation::I32Const && instruction.operation != Operation::I64Const)
                return std::nullopt;
            return _function.immediates(instruction.immediates)[0];
        }

        /// The float constant @p value is, its bits, if an f32.const or f64.const defines it.
        [[nodiscard]] std::optional<uint64_t> floatConstantOf(ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition)
                return std::nullopt;
            auto const& instruction = _function.instruction(*definition);
            if (instruction.operation != Operation::F32Const && instruction.operation != Operation::F64Const)
                return std::nullopt;
            return _function.immediates(instruction.immediates)[0];
        }

        /// Whether the float constant of bits @p bits, of type @p type, is a NaN.
        [[nodiscard]] static bool isNaNBits(intermediate::Type type, uint64_t bits) noexcept
        {
            return floatWidthOf(type) == FloatWidth::Single
                       ? std::isnan(std::bit_cast<float>(static_cast<uint32_t>(bits)))
                       : std::isnan(std::bit_cast<double>(bits));
        }

        /// The V128 constant @p value is, if a v128.const defines it.
        [[nodiscard]] std::optional<machine::VectorConstant> vectorConstantOf(ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition || _function.instruction(*definition).operation != Operation::V128Const)
                return std::nullopt;
            auto const immediates = _function.immediates(_function.instruction(*definition).immediates);
            return machine::VectorConstant { .low = immediates[0], .high = immediates[1] };
        }

        /// The most @p value can be, by the operations that define it (intermediate::knownBitsOf()): a bound
        /// their computation keeps whatever their other operands, speculated or not, since every rule reads
        /// only constants besides the operations themselves.
        [[nodiscard]] uint64_t upperBoundOf(ValueId value) const noexcept
        {
            return intermediate::knownBitsOf(_function, _definition, value).maximum;
        }

        /// Whether @p value is a constant that is nonzero in its type's width.
        [[nodiscard]] bool isNonZeroConstant(ValueId value) const noexcept
        {
            auto const constant = constantOf(value);
            if (!constant)
                return false;
            return _function.typeOf(value) == Type::I32 ? static_cast<uint32_t>(*constant) != 0
                                                        : *constant != 0;
        }

        /// Whether @p value is a constant that fits a sign-extended 32-bit immediate of an operation on @p
        /// type.
        [[nodiscard]] bool fitsImmediate(ValueId value, Type type) const noexcept
        {
            auto const constant = constantOf(value);
            if (!constant)
                return false;
            if (type == Type::I32)
                return true;
            auto const signedValue = static_cast<int64_t>(*constant);
            return signedValue >= std::numeric_limits<int32_t>::min()
                   && signedValue <= std::numeric_limits<int32_t>::max();
        }

        /// Whether @p value is a constant that fits a sign-extended 8-bit immediate of a 64-bit form.
        [[nodiscard]] bool fitsByteImmediate(ValueId value) const noexcept
        {
            auto const constant = constantOf(value);
            return constant.has_value() && fitsByte(static_cast<int64_t>(*constant));
        }

        /// The load defining @p value, when it may fold into @p user: of one use, earlier in the block, a
        /// full-width read of @p type, and with nothing between them that a load may not pass.
        [[nodiscard]] std::optional<uint32_t> foldableLoad(uint32_t user,
                                                           ValueId value,
                                                           Type type) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition || _uses[std::to_underlying(value)] != 1)
                return std::nullopt;
            auto const& load = _function.instruction(*definition);
            if (load.operation != Operation::Load || _blockOf[*definition] != _blockOf[user]
                || _position[*definition] >= _position[user])
                return std::nullopt;
            auto const immediates = _function.immediates(load.immediates);
            if (immediates[1] != bytesOf(type) || static_cast<Type>(immediates[3]) != type
                || !movesTo(*definition, user))
                return std::nullopt;
            return definition;
        }

        /// Whether the load at @p load may move down to @p user, later in its block: the load itself is the
        /// latest instruction it may not pass, or one between them is. By the rule of its FaultMode
        /// (machine::FoldRuleTable), a load that may fault passes Pure instructions only, and no load passes
        /// a write.
        [[nodiscard]] bool movesTo(uint32_t load, uint32_t user) const noexcept
        {
            auto const mode = faultModeOfAddress(_function.operands(_function.instruction(load).operands)[0]);
            return !std::cmp_greater(_barrierBefore[std::to_underlying(mode)][user], _position[load]);
        }

        /// A store's read-modify-write in memory (StoredReadModifyWrite): the operation and the load it
        /// folds.
        struct StoredReadModifyWrite
        {
            uint32_t operation;                      ///< The add, sub, and, or or xor the store writes.
            uint32_t load;                           ///< The load of its first operand.
            binary::AtomicOperation readModifyWrite; ///< Its AtomicReadModifyWriteTable row.
            ValueId operand;                         ///< Its second operand.
        };

        /// The read-modify-write the store at @p store folds into one instruction in memory: its value an
        /// operation of StoredOperationTable of one use, whose first operand is a load of one use of the
        /// store's address, memory and width, all in the block, the load before the operation, and free to
        /// move down to the store (movesTo()).
        [[nodiscard]] std::optional<StoredReadModifyWrite> storedReadModifyWriteOf(
            uint32_t store) const noexcept
        {
            auto const storeOperands = operandsOf(store);
            auto const storeImmediates = immediatesOf(store);
            auto const operation = definitionOf(storeOperands[1]);
            if (!operation || _uses[std::to_underlying(storeOperands[1])] != 1
                || _blockOf[*operation] != _blockOf[store])
                return std::nullopt;
            auto const stored = std::ranges::find(StoredOperationTable,
                                                  _function.instruction(*operation).operation,
                                                  &StoredOperation::operation);
            if (stored == StoredOperationTable.end())
                return std::nullopt;
            auto const operands = operandsOf(*operation);
            auto const load = definitionOf(operands[0]);
            if (!load || _uses[std::to_underlying(operands[0])] != 1 || _blockOf[*load] != _blockOf[store]
                || _function.instruction(*load).operation != Operation::Load
                || _position[*load] >= _position[*operation])
                return std::nullopt;
            auto const loadImmediates = immediatesOf(*load);
            if (operandsOf(*load)[0] != storeOperands[0] || loadImmediates[0] != storeImmediates[0]
                || loadImmediates[1] != storeImmediates[1] || !movesTo(*load, store))
                return std::nullopt;
            return StoredReadModifyWrite { .operation = *operation,
                                           .load = *load,
                                           .readModifyWrite = stored->readModifyWrite,
                                           .operand = operands[1] };
        }

        /// Whether an access through @p address may fault: its guard's GuardTable FaultMode, CannotFault for
        /// what no guard defines.
        [[nodiscard]] FaultMode faultModeOfAddress(ValueId address) const noexcept
        {
            auto const definition = definitionOf(address);
            if (!definition)
                return FaultMode::CannotFault; // uncovered(address-without-definition)
            auto const row = intermediate::guardRowOf(_function.instruction(*definition).operation);
            return row ? row->faultMode : FaultMode::CannotFault;
        }

        /// The comparison defining @p value, when it may fold into @p user: an integer comparison of one use,
        /// earlier in the block. A comparison is Pure: it moves to its user.
        [[nodiscard]] std::optional<uint32_t> foldableCompare(uint32_t user, ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition || _uses[std::to_underlying(value)] != 1)
                return std::nullopt;
            auto const& compare = _function.instruction(*definition);
            if (!isFoldableComparison(_table, compare.operation) || _blockOf[*definition] != _blockOf[user])
                return std::nullopt;
            return definition;
        }

        /// An and a comparison's user reads as `test x, imm` (testedAndOf()).
        struct TestedAnd
        {
            uint32_t conjunction; ///< The and.
            ValueId mask;         ///< Its constant operand, read as the test's immediate.
        };

        /// The and defining @p value, when its user @p user may read it as `test x, imm` instead: an i32.and
        /// or i64.and of one use, earlier in the block, whose second operand is a constant that fits its
        /// immediate. An and is Pure: it moves to its user.
        [[nodiscard]] std::optional<TestedAnd> testedAndOf(uint32_t user, ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition || _uses[std::to_underlying(value)] != 1
                || _blockOf[*definition] != _blockOf[user])
                return std::nullopt;
            auto const& conjunction = _function.instruction(*definition);
            if (conjunction.operation != Operation::I32And && conjunction.operation != Operation::I64And)
                return std::nullopt;
            auto const operands = operandsOf(*definition);
            if (operands.size() != 2 || !fitsImmediate(operands[1], conjunction.type))
                return std::nullopt;
            return TestedAnd { .conjunction = *definition, .mask = operands[1] };
        }

        /// The loadDispatchType an equality comparison at @p compare reads, when the cmp of its user at @p
        /// user may read the TypeId in memory instead: an operand of i32.eq or i32.ne (whose operands may
        /// swap) that a loadDispatchType of one use defines, earlier in the block, with nothing between it
        /// and @p user but what writes nothing (readsOnlyBetween()). The row it reads is one the store
        /// formed, so the read cannot fault, and moving it past the TypeId's read of the instance context
        /// changes neither read.
        [[nodiscard]] std::optional<uint32_t> dispatchTypeReadOf(uint32_t user,
                                                                 uint32_t compare) const noexcept
        {
            auto const operation = _function.instruction(compare).operation;
            if (operation != Operation::I32Eq && operation != Operation::I32Ne)
                return std::nullopt;
            for (auto const operand: operandsOf(compare))
            {
                auto const definition = definitionOf(operand);
                if (definition && _uses[std::to_underlying(operand)] == 1
                    && _function.instruction(*definition).operation == Operation::LoadDispatchType
                    && _blockOf[*definition] == _blockOf[user] && _position[*definition] < _position[user]
                    && readsOnlyBetween(*definition, user))
                    return definition;
            }
            return std::nullopt;
        }

        /// Whether every instruction strictly between @p first and @p last, of one block, is Pure, MayTrap or
        /// ReadsContext: none writes memory or the context, calls, polls or branches.
        [[nodiscard]] bool readsOnlyBetween(uint32_t first, uint32_t last) const noexcept
        {
            auto const block = std::span { _function.block(BlockId { _blockOf[last] }).instructions };
            auto const between = block.subspan(_position[first] + 1, _position[last] - _position[first] - 1);
            return std::ranges::all_of(between, [this](uint32_t index) {
                auto const effect = intermediate::effectOf(_function.instruction(index).operation);
                return effect == intermediate::Effect::Pure || effect == intermediate::Effect::MayTrap
                       || effect == intermediate::Effect::ReadsContext;
            });
        }

        /// A shl an add folds as its lea's scaled index (ScaledIndexAdd).
        struct ScaledIndex
        {
            std::size_t position; ///< The add's operand the shl defines.
            uint32_t shift;       ///< The shl.
            ValueId index;        ///< What the shl shifts: the lea's index.
            ValueId count;        ///< Its constant count.
            uint8_t scale;        ///< 2, 4 or 8: two to the count, modulo the width.
        };

        /// The shl the add at @p user folds as a scaled index: an operand, the second tried first, that a shl
        /// of the add's type by a constant of 1, 2 or 3 (modulo the width) defines, with that one use,
        /// earlier in the block. A shl is Pure: it moves to its user.
        [[nodiscard]] std::optional<ScaledIndex> scaledIndexOf(uint32_t user) const noexcept
        {
            auto const& add = _function.instruction(user);
            auto const operands = _function.operands(add.operands);
            if (operands.size() != 2)
                return std::nullopt; // uncovered(binary-operation-of-two-operands)
            auto const shl = add.type == Type::I32 ? Operation::I32Shl : Operation::I64Shl;
            auto const widthMask = add.type == Type::I32 ? uint64_t { 31 } : uint64_t { 63 };
            for (auto const position: { std::size_t { 1 }, std::size_t { 0 } })
            {
                auto const definition = definitionOf(operands[position]);
                if (!definition || _uses[std::to_underlying(operands[position])] != 1
                    || _blockOf[*definition] != _blockOf[user])
                    continue;
                auto const& shift = _function.instruction(*definition);
                if (shift.operation != shl)
                    continue;
                auto const shifted = _function.operands(shift.operands);
                auto const count = constantOf(shifted[1]);
                if (!count)
                    continue;
                auto const masked = *count & widthMask;
                if (masked < 1 || masked > 3)
                    continue;
                return ScaledIndex { .position = position,
                                     .shift = *definition,
                                     .index = shifted[0],
                                     .count = shifted[1],
                                     .scale = static_cast<uint8_t>(1U << masked) };
            }
            return std::nullopt;
        }

        /// A not an and folds as andn's complemented operand (AndOfNot).
        /// An add of a constant whose first operand an add of the same type defines (AddOfAddConst).
        struct AddOfAdd
        {
            uint32_t inner; ///< The add it folds.
            ValueId base;   ///< The inner add's first operand: the lea's base.
            ValueId index;  ///< Its second: the lea's index, unscaled.
        };

        /// The add the add of a constant at @p user folds into one lea: its first operand, defined by an add
        /// of the same type with that one use, earlier in the block, the constant fitting a displacement. An
        /// add is Pure: it moves to its user. ((a + b) + c, micro-memory's index update, was two dependent
        /// lea on its loop's chain, where Cranelift makes one.)
        [[nodiscard]] std::optional<AddOfAdd> addOfAddOf(uint32_t user) const noexcept
        {
            auto const& add = _function.instruction(user);
            auto const operands = _function.operands(add.operands);
            if (operands.size() != 2 || !fitsImmediate(operands[1], add.type))
                return std::nullopt;
            auto const definition = definitionOf(operands[0]);
            if (!definition || _uses[std::to_underlying(operands[0])] != 1
                || _blockOf[*definition] != _blockOf[user])
                return std::nullopt;
            auto const& inner = _function.instruction(*definition);
            if (inner.operation != add.operation)
                return std::nullopt;
            auto const added = _function.operands(inner.operands);
            if (added.size() != 2)
                return std::nullopt; // uncovered(binary-operation-of-two-operands)
            return AddOfAdd { .inner = *definition, .base = added[0], .index = added[1] };
        }

        struct FoldedNot
        {
            std::size_t position; ///< The and's operand the not defines.
            uint32_t complement;  ///< The not: a xor with all ones.
            ValueId operand;      ///< What it complements.
            ValueId ones;         ///< Its constant of all ones.
        };

        /// The not the and at @p user folds as andn's complemented operand: an operand, the first tried
        /// first, that a xor of the and's type with a constant of all ones (in the width) defines, with that
        /// one use, earlier in the block. A xor is Pure: it moves to its user.
        [[nodiscard]] std::optional<FoldedNot> foldedNotOf(uint32_t user) const noexcept
        {
            auto const& conjunction = _function.instruction(user);
            auto const operands = _function.operands(conjunction.operands);
            if (operands.size() != 2)
                return std::nullopt; // uncovered(binary-operation-of-two-operands)
            auto const xorOperation = conjunction.type == Type::I32 ? Operation::I32Xor : Operation::I64Xor;
            auto const ones = conjunction.type == Type::I32
                                  ? uint64_t { std::numeric_limits<uint32_t>::max() }
                                  : std::numeric_limits<uint64_t>::max();
            for (auto const position: { std::size_t { 0 }, std::size_t { 1 } })
            {
                auto const definition = definitionOf(operands[position]);
                if (!definition || _uses[std::to_underlying(operands[position])] != 1
                    || _blockOf[*definition] != _blockOf[user])
                    continue;
                auto const& negation = _function.instruction(*definition);
                if (negation.operation != xorOperation)
                    continue;
                auto const complemented = _function.operands(negation.operands);
                for (auto const side: { std::size_t { 1 }, std::size_t { 0 } })
                    if (auto const constant = constantOf(complemented[side]);
                        constant && (*constant & ones) == ones)
                        return FoldedNot { .position = position,
                                           .complement = *definition,
                                           .operand = complemented[1 - side],
                                           .ones = complemented[side] };
            }
            return std::nullopt;
        }

        /// What a fusion pattern (isFusionPattern()) makes of its root (P5b Decision D23): the operands its
        /// row's sequence reads as Op0–Op2, the immediate it reads as Fused, and the instructions and
        /// constants it folds.
        struct Fusion
        {
            std::array<ValueId, MaxBitwiseLeaves> operands {}; ///< Op0, Op1 and Op2.
            uint8_t immediate = 0;                             ///< Fused.
            /// The interior instructions it emits: a tree's interior nodes, a rotate's shifts, the dot.
            std::array<std::optional<uint32_t>, MaxBitwiseNodes - 1> folded {};
            std::array<std::optional<ValueId>, 2> counts {}; ///< A rotate's shift counts, read as immediates.
        };

        /// The instruction defining @p value that a fusion at @p user may fold: one whose value has that one
        /// use, earlier in @p user's block. Each operation a fusion folds is Pure: it moves to its user.
        [[nodiscard]] std::optional<uint32_t> foldableDefinitionOf(ValueId value,
                                                                   uint32_t user) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition || _uses[std::to_underlying(value)] != 1
                || _blockOf[*definition] != _blockOf[user])
                return std::nullopt;
            return definition;
        }

        /// The operation of @p node, a node of a bitwise tree (bitwiseTreeOf()).
        [[nodiscard]] BitwiseOperation bitwiseNodeOperationOf(uint32_t node) const noexcept
        {
            auto const operation = bitwiseOperationOf(_function.instruction(node).operation);
            ISOLINE_INVARIANT(operation.has_value()); // only bitwise nodes join the tree
            return *operation;
        }

        /// The operands of @p node, a node of a bitwise tree (bitwiseTreeOf()), its arity reads.
        [[nodiscard]] auto bitwiseNodeOperandsOf(uint32_t node) const noexcept
        {
            auto const arity =
                BitwiseOperationTable[static_cast<std::size_t>(bitwiseNodeOperationOf(node))].arity;
            return _function.operands(_function.instruction(node).operands).first(arity);
        }

        /// The distinct leaves of the bitwise tree of @p nodes (bitwiseTreeOf()), in first-use order of the
        /// nodes in evaluation order (the last found first: breadth-first order reversed); an operand
        /// another of @p nodes defines is no leaf. A node joins a tree of at most MaxBitwiseLeaves leaves
        /// and takes one of them for at most two of its own: one leaf more at most.
        /// @return The leaves and their count.
        [[nodiscard]] std::pair<std::array<ValueId, MaxBitwiseLeaves + 1>, std::size_t> bitwiseLeavesOf(
            std::span<uint32_t const> nodes) const noexcept
        {
            auto leaves = std::array<ValueId, MaxBitwiseLeaves + 1> {};
            auto leafCount = std::size_t { 0 };
            for (auto const node: nodes | std::views::reverse)
                for (auto const value: bitwiseNodeOperandsOf(node))
                {
                    auto const definition = definitionOf(value);
                    if ((definition && std::ranges::contains(nodes, *definition))
                        || std::ranges::contains(std::span { leaves.data(), leafCount }, value))
                        continue;
                    ISOLINE_INVARIANT(leafCount < leaves.size());
                    leaves[leafCount++] = value;
                }
            return { leaves, leafCount };
        }

        /// The bitwise tree rooted at @p root (Pattern::BitwiseTree3): grown breadth first from the root,
        /// iteratively and to at most MaxBitwiseNodes nodes, each operand a foldable bitwise node
        /// (foldableDefinitionOf()) taken where the tree's distinct leaves stay at most three; leaves
        /// numbered in first-use order of the nodes in evaluation order. None without an interior node.
        [[nodiscard]] std::optional<Fusion> bitwiseTreeOf(uint32_t root) const noexcept
        {
            auto nodes = std::array<uint32_t, MaxBitwiseNodes> { root };
            auto count = std::size_t { 1 };
            auto const members = [&] {
                return std::span { nodes.data(), count };
            };
            // The node of the tree defining @p value, by its position in nodes.
            auto const memberDefining = [&](ValueId value) -> std::optional<std::size_t> {
                auto const definition = definitionOf(value);
                if (!definition)
                    return std::nullopt;
                auto const found = std::ranges::find(members(), *definition);
                if (found == members().end())
                    return std::nullopt;
                return static_cast<std::size_t>(std::distance(members().begin(), found));
            };
            for (auto const position: std::views::iota(std::size_t { 0 }, MaxBitwiseNodes))
            {
                if (position >= count)
                    break;
                for (auto const value: bitwiseNodeOperandsOf(nodes[position]))
                {
                    if (count == MaxBitwiseNodes)
                        break;
                    auto const definition = foldableDefinitionOf(value, root);
                    if (!definition || !bitwiseOperationOf(_function.instruction(*definition).operation))
                        continue;
                    nodes[count++] = *definition;
                    if (bitwiseLeavesOf(members()).second > MaxBitwiseLeaves)
                        --count;
                }
            }
            if (count < 2)
                return std::nullopt;
            auto const [leaves, leafCount] = bitwiseLeavesOf(members());
            auto fusion = Fusion {};
            for (auto const index: std::views::iota(std::size_t { 0 }, MaxBitwiseLeaves))
                fusion.operands[index] = leaves[index < leafCount ? index : 0];
            auto tree = BitwiseTree { .count = static_cast<uint8_t>(count) };
            for (auto const [order, node]: core::views::enumerate(members() | std::views::reverse))
            {
                auto& treeNode = tree.nodes[static_cast<std::size_t>(order)];
                treeNode.operation = bitwiseNodeOperationOf(node);
                for (auto const [side, value]: core::views::enumerate(bitwiseNodeOperandsOf(node)))
                {
                    auto& input = treeNode.inputs[static_cast<std::size_t>(side)];
                    if (auto const member = memberDefining(value))
                    {
                        input = BitwiseInput { .kind = BitwiseInputKind::Node,
                                               .index = static_cast<uint8_t>(count - 1 - *member) };
                        continue;
                    }
                    auto const known = std::span { leaves.data(), leafCount };
                    input = BitwiseInput {
                        .kind = BitwiseInputKind::Leaf,
                        .index = static_cast<uint8_t>(std::ranges::find(known, value) - known.begin()),
                    };
                }
            }
            fusion.immediate = ternaryLogicImmediate(tree);
            for (auto const [slot, node]: core::views::enumerate(members().subspan(1)))
                fusion.folded[static_cast<std::size_t>(slot)] = node;
            return fusion;
        }

        /// The rotate of @p pattern's VectorRotateTable row the or at @p root is: or(shl(x, c), shr_u(x, d)),
        /// in either order, each shift foldable (foldableDefinitionOf()) and of one x, its counts constants
        /// that, each modulo the width, sum to it. Op0 is x, Fused c modulo the width.
        [[nodiscard]] std::optional<Fusion> rotateOf(Pattern pattern, uint32_t root) const noexcept
        {
            auto const found = std::ranges::find(VectorRotateTable, pattern, &VectorRotateRow::pattern);
            ISOLINE_INVARIANT(found != VectorRotateTable.end()); // a rotate pattern has its row
            auto const& row = *found;
            auto const operands = _function.operands(_function.instruction(root).operands);
            if (operands.size() != 2)
                return std::nullopt; // uncovered(binary-operation-of-two-operands)
            auto const mask = uint64_t { row.width } - 1U;
            for (auto const position: { std::size_t { 0 }, std::size_t { 1 } })
            {
                auto const left = foldableDefinitionOf(operands[position], root);
                auto const right = foldableDefinitionOf(operands[1 - position], root);
                if (!left || !right || _function.instruction(*left).operation != row.shiftLeft
                    || _function.instruction(*right).operation != row.shiftRight)
                    continue;
                auto const shifted = _function.operands(_function.instruction(*left).operands);
                auto const other = _function.operands(_function.instruction(*right).operands);
                auto const leftCount = constantOf(shifted[1]);
                auto const rightCount = constantOf(other[1]);
                if (shifted[0] != other[0] || !leftCount || !rightCount
                    || (*leftCount & mask) + (*rightCount & mask) != row.width)
                    continue;
                return Fusion { .operands = { shifted[0], shifted[0], shifted[0] },
                                .immediate = static_cast<uint8_t>(*leftCount & mask),
                                .folded = { left, right },
                                .counts = { shifted[1], other[1] } };
            }
            return std::nullopt;
        }

        /// The dot-accumulate the add at @p root is (Pattern::DotAccumulate): an operand, the first tried
        /// first, that a foldable i32x4.dot_i16x8_s (foldableDefinitionOf()) defines. Op0 and Op1 are the
        /// dot's operands, Op2 the add's other.
        [[nodiscard]] std::optional<Fusion> dotAccumulateOf(uint32_t root) const noexcept
        {
            auto const operands = _function.operands(_function.instruction(root).operands);
            if (operands.size() != 2)
                return std::nullopt; // uncovered(binary-operation-of-two-operands)
            for (auto const position: { std::size_t { 0 }, std::size_t { 1 } })
            {
                auto const dot = foldableDefinitionOf(operands[position], root);
                if (!dot || _function.instruction(*dot).operation != Operation::I32x4DotI16x8S)
                    continue;
                auto const factors = _function.operands(_function.instruction(*dot).operands);
                return Fusion { .operands = { factors[0], factors[1], operands[1 - position] },
                                .folded = { dot } };
            }
            return std::nullopt;
        }

        /// What the fusion pattern @p pattern makes of the instruction at @p index; none where it does not
        /// match, or @p pattern is no fusion's.
        [[nodiscard]] std::optional<Fusion> fusionOf(Pattern pattern, uint32_t index) const noexcept
        {
            switch (pattern)
            {
                case Pattern::BitwiseTree3: return bitwiseTreeOf(index);
                case Pattern::RotateWordsByConstant:
                case Pattern::RotateQuadwordsByConstant: return rotateOf(pattern, index);
                case Pattern::DotAccumulate: return dotAccumulateOf(index);
                default: return std::nullopt; // uncovered(fusion-of-another-pattern)
            }
        }

        /// The instruction a pattern folds into @p index, and the constant it reads as an immediate.
        struct Match
        {
            std::optional<uint32_t> folded {};     ///< A load or comparison emitted by this row.
            std::optional<uint32_t> foldedLoad {}; ///< StoredReadModifyWrite's: the load its operation reads.
            std::optional<ValueId> immediate {};   ///< A constant read as an immediate.
            /// NarrowMemoryCopy's: the zero-extensions it reads the I32s of, those of one use.
            std::array<std::optional<uint32_t>, 3> widenings {};
            /// NarrowMemoryCopy's: its memories, read as immediates.
            std::array<std::optional<ValueId>, 2> memories {};
            /// A fusion's (Fusion): the interior instructions it emits, and the constants it reads as
            /// immediates.
            std::array<std::optional<uint32_t>, MaxBitwiseNodes - 1> fused {};
            std::array<std::optional<ValueId>, 2> fusedCounts {}; ///< @copydoc fused
        };

        /// What a CompareIntoBranch, CompareIntoSelect or CompareIntoTrap pattern folds into the instruction
        /// at
        /// @p index of @p operands: its condition's comparison (foldableCompare()), or the and with a
        /// constant a test reads (testedAndOf()), its constant read as an immediate where it fits; for a
        /// trap, the dispatch row's TypeId its cmp reads in memory (dispatchTypeReadOf()). None where the
        /// condition folds nothing.
        [[nodiscard]] std::optional<Match> compareMatch(Pattern pattern,
                                                        uint32_t index,
                                                        std::span<ValueId const> operands) const noexcept
        {
            // A branch's and a trap's condition is their first operand, a select's its third.
            auto const condition = pattern == Pattern::CompareIntoSelect ? operands[2] : operands[0];
            auto const compare = foldableCompare(index, condition);
            if (!compare)
            {
                // A condition an and with a constant defines is its test against the constant
                // (foldedComparisonOf()).
                if (auto const tested = testedAndOf(index, condition))
                    return Match { .folded = tested->conjunction, .immediate = tested->mask };
                return std::nullopt;
            }
            auto match = Match { .folded = compare };
            auto const& compared = _function.instruction(*compare);
            auto const compareOperands = _function.operands(compared.operands);
            if (isZeroTest(_table, compared.operation))
            {
                // A zero test of an and with a constant is the test against the constant.
                if (auto const tested = testedAndOf(*compare, compareOperands[0]))
                {
                    match.fused[0] = tested->conjunction;
                    match.immediate = tested->mask;
                }
                return match;
            }
            if (compareOperands.size() == 2
                && fitsImmediate(compareOperands[1], _function.typeOf(compareOperands[0])))
                match.immediate = compareOperands[1];
            // A trap's comparison of a dispatch row's TypeId reads it in memory (call_indirect's type check).
            if (pattern == Pattern::CompareIntoTrap && !match.immediate)
                if (auto const read = dispatchTypeReadOf(index, *compare))
                    match.fused[0] = read;
            return match;
        }

        /// What a Narrow…Copy or Narrow…Fill pattern folds into the call of stub @p stub with @p operands:
        /// its first @p memories operands constants (the memories), every other narrow (narrowOf()), the
        /// widenings of one use folded; none for another stub's call or a wider operand.
        [[nodiscard]] std::optional<Match> narrowBulkMatch(intermediate::Instruction const& instruction,
                                                           std::span<ValueId const> operands,
                                                           RuntimeStub stub,
                                                           std::size_t memories) const
        {
            if (static_cast<RuntimeStub>(_function.immediates(instruction.immediates)[0]) != stub
                || !std::ranges::all_of(operands.first(memories),
                                        [this](ValueId value) { return constantOf(value).has_value(); })
                || !std::ranges::all_of(operands.subspan(memories),
                                        [this](ValueId value) { return narrowOf(value).has_value(); }))
                return std::nullopt;
            auto match = Match {};
            for (auto const [position, memory]: core::views::enumerate(operands.first(memories)))
                match.memories[static_cast<std::size_t>(position)] = memory;
            for (auto const [position, value]: core::views::enumerate(operands.subspan(memories)))
                if (auto const widening = wideningOf(value);
                    widening && _uses[std::to_underlying(value)] == 1)
                    match.widenings[static_cast<std::size_t>(position)] = widening;
            return match;
        }

        /// Whether @p pattern matches the instruction at @p index, and what it folds.
        [[nodiscard]] std::optional<Match> matches(Pattern pattern, uint32_t index) const
        {
            auto const& instruction = _function.instruction(index);
            auto const operands = _function.operands(instruction.operands);
            switch (pattern)
            {
                case Pattern::Any: return Match {};
                case Pattern::RhsConst32:
                case Pattern::AddressAddConst:
                    if (operands.size() >= 2 && fitsImmediate(operands[1], _function.typeOf(operands[0])))
                        return Match { .immediate = operands[1] };
                    return std::nullopt;
                case Pattern::StoredConst: {
                    if (operands.size() < 2)
                        return std::nullopt; // uncovered(binary-operation-of-two-operands)
                    auto const constant = constantOf(operands[1]);
                    if (!constant)
                        return std::nullopt;
                    auto const& form =
                        storeFormOf(_function.typeOf(operands[1]),
                                    static_cast<uint8_t>(_function.immediates(instruction.immediates)[1]));
                    if (!storedImmediateOf(form, *constant))
                        return std::nullopt;
                    return Match { .immediate = operands[1] };
                }
                case Pattern::RhsNonZeroConst:
                    if (operands.size() >= 2 && isNonZeroConstant(operands[1]))
                        return Match { .immediate = operands[1] };
                    return std::nullopt;
                case Pattern::HighRhsConst8:
                    if (operands.size() == 4 && fitsByteImmediate(operands[3]))
                        return Match { .immediate = operands[3] };
                    return std::nullopt;
                case Pattern::AddOfAddConst:
                    if (auto const folded = addOfAddOf(index))
                        return Match { .folded = folded->inner, .immediate = operands[1] };
                    return std::nullopt;
                case Pattern::ScaledIndexAdd:
                    if (auto const scaled = scaledIndexOf(index))
                        return Match { .folded = scaled->shift, .immediate = scaled->count };
                    return std::nullopt;
                case Pattern::AndOfNot:
                    if (auto const folded = foldedNotOf(index))
                        return Match { .folded = folded->complement, .immediate = folded->ones };
                    return std::nullopt;
                case Pattern::BitwiseTree3:
                case Pattern::RotateWordsByConstant:
                case Pattern::RotateQuadwordsByConstant:
                case Pattern::DotAccumulate:
                    if (auto const fusion = fusionOf(pattern, index))
                        return Match { .fused = fusion->folded, .fusedCounts = fusion->counts };
                    return std::nullopt;
                case Pattern::RhsSingleUseLoad:
                    if (auto const load = foldableLoad(index, operands[1], instruction.type))
                        return Match { .folded = load };
                    return std::nullopt;
                case Pattern::RhsFloatConst:
                    if (floatConstantOf(operands[1]))
                        return Match { .immediate = operands[1] };
                    return std::nullopt;
                case Pattern::LhsFloatConst:
                    if (auto const constant = floatConstantOf(operands[0]);
                        constant && !isNaNBits(instruction.type, *constant))
                        return Match { .immediate = operands[0] };
                    return std::nullopt;
                case Pattern::CompareIntoBranch:
                case Pattern::CompareIntoSelect:
                case Pattern::CompareIntoTrap: return compareMatch(pattern, index, operands);
                case Pattern::NarrowMemoryCopy:
                    return narrowBulkMatch(instruction, operands, RuntimeStub::MemoryCopy, 2);
                case Pattern::NarrowSharedMemoryCopy:
                    return narrowBulkMatch(instruction, operands, RuntimeStub::SharedMemoryCopy, 2);
                case Pattern::NarrowMemoryFill:
                    return narrowBulkMatch(instruction, operands, RuntimeStub::MemoryFill, 1);
                case Pattern::NarrowSharedMemoryFill:
                    return narrowBulkMatch(instruction, operands, RuntimeStub::SharedMemoryFill, 1);
                case Pattern::UnusedResultConst: {
                    auto const immediates = _function.immediates(instruction.immediates);
                    auto const operation = static_cast<binary::AtomicOperation>(immediates[2]);
                    auto const result = _function.operands(instruction.results)[0];
                    auto const constant = constantOf(operands[1]);
                    if (_uses[std::to_underlying(result)] != 0 || !constant
                        || inMemoryFormOf(
                               operation, Locking::Locked, InMemoryOperand::Immediate, immediates[1])
                               == Mnemonic::Ud2
                        || !inMemoryImmediateOf(*constant, immediates[1]))
                        return std::nullopt;
                    return Match { .immediate = operands[1] };
                }
                case Pattern::UnusedResult: {
                    auto const immediates = _function.immediates(instruction.immediates);
                    auto const operation = static_cast<binary::AtomicOperation>(immediates[2]);
                    auto const result = _function.operands(instruction.results)[0];
                    if (_uses[std::to_underlying(result)] != 0
                        || inMemoryFormOf(
                               operation, Locking::Locked, InMemoryOperand::Register, immediates[1])
                               == Mnemonic::Ud2)
                        return std::nullopt;
                    return Match {};
                }
                case Pattern::StoredReadModifyWriteConst:
                case Pattern::StoredReadModifyWrite: return storedReadModifyWriteMatch(index, pattern);
                case Pattern::CheckedOnlyFrame:
                    if (_frameAccounting != intermediate::FrameAccounting::CheckedOnly)
                        return std::nullopt;
                    return Match {};
                case Pattern::FunctionEntry:
                    if (isAtFunctionEntry(index))
                        return Match {};
                    return std::nullopt;
            }
            return std::nullopt; // uncovered(pattern-without-case)
        }

        /// What StoredReadModifyWrite or StoredReadModifyWriteConst (@p pattern) folds into the store at @p
        /// index: the operation and its load, and the constant read as an imm8 for the latter.
        [[nodiscard]] std::optional<Match> storedReadModifyWriteMatch(uint32_t index, Pattern pattern) const
        {
            auto const stored = storedReadModifyWriteOf(index);
            if (!stored)
                return std::nullopt;
            auto const size = immediatesOf(index)[1];
            auto match = Match { .folded = stored->operation, .foldedLoad = stored->load };
            auto const operand = pattern == Pattern::StoredReadModifyWrite ? InMemoryOperand::Register
                                                                           : InMemoryOperand::Immediate;
            if (inMemoryFormOf(stored->readModifyWrite, Locking::Plain, operand, size) == Mnemonic::Ud2)
                return std::nullopt; // uncovered(stored-operation-without-form)
            if (operand == InMemoryOperand::Register)
                return match;
            auto const constant = constantOf(stored->operand);
            if (!constant || !inMemoryImmediateOf(*constant, size))
                return std::nullopt;
            match.immediate = stored->operand;
            return match;
        }

        /// Whether the instruction at @p index is the function's entry poll or frame charge where the
        /// prologue runs them: the FunctionEntry poll first in the entry block, the charge first or right
        /// after that poll.
        [[nodiscard]] bool isAtFunctionEntry(uint32_t index) const noexcept
        {
            auto const isEntryPoll = [this](uint32_t candidate) {
                auto const& instruction = _function.instruction(candidate);
                return instruction.operation == Operation::PollStored
                       && static_cast<runtime::PollSite>(_function.immediates(instruction.immediates)[0])
                              == runtime::PollSite::FunctionEntry;
            };
            if (_blockOf[index] != 0)
                return false;
            auto const& instructions = _function.block(BlockId { 0 }).instructions;
            auto const position = _position[index];
            if (_function.instruction(index).operation == Operation::PollStored)
                return position == 0 && isEntryPoll(index);
            return position == 0 || (position == 1 && isEntryPoll(instructions[0]));
        }

        /// Whether the target has every feature @p row requires: its Requires set is a subset of the
        /// target's.
        [[nodiscard]] bool hasRequirement(SelectionRow const& row) const noexcept
        {
            return _features.containsAll(row.requirement);
        }

        /// Notes what @p match folds: its instructions emitted by its row, its constants read as immediates.
        void fold(Match const& match)
        {
            auto const foldInstruction = [this](std::optional<uint32_t> instruction) {
                if (instruction)
                    _coverage[*instruction] = Coverage::Folded;
            };
            auto const foldConstant = [this](std::optional<ValueId> value) {
                if (value)
                    ++_foldedUses[std::to_underlying(*value)];
            };
            foldInstruction(match.folded);
            foldInstruction(match.foldedLoad);
            foldConstant(match.immediate);
            std::ranges::for_each(match.widenings, foldInstruction);
            std::ranges::for_each(match.memories, foldConstant);
            std::ranges::for_each(match.fused, foldInstruction);
            std::ranges::for_each(match.fusedCounts, foldConstant);
        }

        /// Notes each v128.const operand of the instruction at @p index that @p row's sequence reads only as
        /// a memory operand (isOnlyMemoryRead()), from the module's pool (P5b D11), so that no register is
        /// loaded with it for this use: a VectorSequence row's, not a fusion's, whose operands are its
        /// pattern's.
        void foldVectorConstants(SelectionRow const& row, uint32_t index)
        {
            if (row.emitter.kind != EmitterKind::VectorSequence || isFusionPattern(row.pattern))
                return;
            auto const& sequence = vectorSequenceRow(static_cast<VectorSequence>(row.emitter.parameter));
            auto const steps = std::span { sequence.steps.data(), sequence.count };
            auto const operands = operandsOf(index);
            for (auto const [position, value]: core::views::enumerate(
                     operands.first(std::min(operands.size(), SequenceOperandSlots.size()))))
                if (vectorConstantOf(value)
                    && isOnlyMemoryRead(steps,
                                        SequenceOperandSlots[static_cast<std::size_t>(position)],
                                        row.emitter.encoding))
                    ++_foldedUses[std::to_underlying(value)];
        }

        /// Whether the edge of terminator @p index to @p target, one of its @p targetCount targets, passes
        /// @p value, an integer constant, by materializing it on the edge (edgeArgumentsOf()): in the split
        /// block of a critical edge (edgesOf()), off the path of the terminator's other edges; or before the
        /// terminator of a block with one edge, where the constant is defined in another block, from which it
        /// would otherwise take a register up to the jump. One defined in the jump's block stays where it is.
        /// An edge of a block whose call has exception edges never does, its normal edge's split depending
        /// on the landing pads too.
        [[nodiscard]] bool materializesOnEdge(uint32_t index,
                                              std::size_t targetCount,
                                              BlockId target,
                                              ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!constantOf(value) || !definition
                || _function.edgeCall(BlockId { _blockOf[index] }).has_value())
                return false;
            if (targetCount > 1)
                return _predecessors[std::to_underlying(target)] > 1;
            return _blockOf[*definition] != _blockOf[index];
        }

        /// Notes the integer constants the terminator at @p index materializes on its edges
        /// (materializesOnEdge()) as read there rather than from the constant's register, so that one only
        /// edges pass on is not emitted where it is defined. shootout-base64's decoder set its exit value in
        /// its loop's latch on every iteration, for the exit edge alone to read (#42).
        void foldEdgeConstants(uint32_t index)
        {
            auto const& instruction = _function.instruction(index);
            if (!intermediate::isTerminator(instruction.operation))
                return;
            auto const targets = _function.targets(instruction);
            for (auto const& target: targets)
                for (auto const value: _function.operands(target.arguments))
                    if (materializesOnEdge(index, targets.size(), target.block, value))
                        ++_foldedUses[std::to_underlying(value)];
        }

        /// Bottom-up, per block: each instruction's row, and what it folds.
        [[nodiscard]] std::expected<void, CompileError> decide()
        {
            for (auto const block: std::views::iota(uint32_t { 0 }, _function.blockCount()))
            {
                auto const instructions = std::span { _function.block(BlockId { block }).instructions };
                for (auto const index: std::views::reverse(instructions))
                {
                    if (auto polled = poll(index); !polled)
                        return polled;
                    if (_coverage[index] == Coverage::Folded)
                        continue;
                    auto const operation = _function.instruction(index).operation;
                    auto const& range = RowsByOperation[static_cast<std::size_t>(operation)];
                    for (auto const rowIndex: std::views::iota(range.begin, range.end))
                    {
                        auto const& row = _table[rowIndex];
                        if (!hasRequirement(row))
                            continue;
                        auto const match = matches(row.pattern, index);
                        if (!match)
                            continue;
                        _rows[index] = rowIndex;
                        fold(*match);
                        foldVectorConstants(row, index);
                        foldEdgeConstants(index);
                        break;
                    }
                    Require(_rows[index] != intermediate::Unnumbered); // every operation has a baseline row
                }
            }
            return {};
        }

        // --- Values
        // -------------------------------------------------------------------------------------------

        [[nodiscard]] VirtualRegister registerOf(ValueId value)
        {
            auto& reg = _registers[std::to_underlying(value)];
            if (reg == intermediate::Unnumbered)
                reg = std::to_underlying(_writer.create(_function.typeOf(value)));
            return VirtualRegister { reg };
        }

        /// Defines the result of the guard at @p index as @p address: folded into its accesses, and in a
        /// register of its own only where a use reads it as more than an address (AddressOperandTable).
        void defineAddress(uint32_t index, GuardedAddress const& address)
        {
            auto const value =
                std::to_underlying(_function.operands(_function.instruction(index).results)[0]);
            if (!address.index)
            {
                define(index, pointerOf(_writer, address));
                return;
            }
            _guardedSlot[value] = static_cast<uint32_t>(_guarded.size());
            _guarded.push_back(address);
            if (_addressUses[value] != _uses[value])
                define(index, pointerOf(_writer, address)); // uncovered(indexed-address-read-otherwise)
        }

        /// Notes the width of the index-clamped checkMemory at @p index on its bound, whose definition then
        /// makes its bound - size once (BoundLess).
        void noteBoundWidth(uint32_t index)
        {
            auto const operands = operandsOf(index);
            auto const immediates = immediatesOf(index);
            if (intermediate::memoryClampOf(immediates[1], immediates[2], memoryMinimumOf(immediates[0]))
                == intermediate::MemoryClamp::Index)
                _boundWidths[std::to_underlying(operands[2])] |= boundWidthBit(immediates[2]);
        }

        /// Makes bound - size in a register of its own for every width _boundWidths notes on @p value, the
        /// bound @p reg holds, just defined: once per definition rather than once per block that checks it.
        void makeBoundsLess(ValueId value, VirtualRegister reg)
        {
            auto const widths = _boundWidths[std::to_underlying(value)];
            if (widths == 0)
                return;
            auto made = std::array<uint32_t, BoundLessWidths> {};
            made.fill(intermediate::Unnumbered);
            for (auto const width: std::views::iota(uint8_t { 0 }, BoundLessWidths))
            {
                if ((widths & (1U << width)) == 0)
                    continue;
                auto const limit = _writer.general();
                _writer.emit(Mnemonic::Lea64RM,
                             { _writer.def(limit), _writer.at(reg, -(int64_t { 1 } << width)) });
                made[width] = std::to_underlying(limit);
            }
            _boundLessSlot[std::to_underlying(value)] = static_cast<uint32_t>(_boundsLess.size());
            _boundsLess.push_back(made);
        }

        /// The bound - @p size register @p bound's definition made (makeBoundsLess()), if it made one.
        [[nodiscard]] std::optional<VirtualRegister> boundLessOf(ValueId bound, uint64_t size) const noexcept
        {
            auto const slot = _boundLessSlot[std::to_underlying(bound)];
            auto const bit = boundWidthBit(size);
            if (slot == intermediate::Unnumbered || bit == 0)
                return std::nullopt;
            auto const reg = _boundsLess[slot][static_cast<std::size_t>(std::countr_zero(bit))];
            if (reg == intermediate::Unnumbered)
                return std::nullopt;
            return VirtualRegister { reg };
        }

        /// @p memory's declared minimum in bytes, if the context names it.
        [[nodiscard]] std::optional<uint64_t> memoryMinimumOf(uint64_t memory) const noexcept
        {
            auto const minimums = _context.memoryMinimumBytes;
            if (memory >= minimums.size())
                return std::nullopt;
            return minimums[static_cast<std::size_t>(memory)];
        }

        /// The folded address @p value is, if an index-clamped guard defined it (defineAddress()).
        [[nodiscard]] std::optional<GuardedAddress> guardedAddressOf(ValueId value) const noexcept
        {
            auto const slot = _guardedSlot[std::to_underlying(value)];
            if (slot == intermediate::Unnumbered)
                return std::nullopt;
            return _guarded[slot];
        }

        /// The memory operand an access through pointer @p value reads.
        [[nodiscard]] MachineOperand addressOf(ValueId value)
        {
            if (auto const address = guardedAddressOf(value))
                return addressOperand(_writer, *address);
            return _writer.at(registerOf(value));
        }

        /// Gives @p value the register @p reg, which holds it.
        void bind(ValueId value, VirtualRegister reg)
        {
            auto& existing = _registers[std::to_underlying(value)];
            // Blocks are emitted in reverse postorder, reachable ones only, so a definition, which dominates
            // its uses, is emitted before every one of them reads it.
            Require(existing == intermediate::Unnumbered);
            // A root's register has one definition, whose store writes its root cell (P5b Decision D16,
            // machine::verifyRootCells()): a copy where its sequence wrote it more than once (a two-address
            // form's, a Ref read from a cell).
            if (_roots[std::to_underlying(value)] == RootValue::Yes)
            {
                auto const copy = _writer.general();
                _writer.emit(Mnemonic::Mov64RR, { _writer.def(copy), _writer.use(reg) });
                reg = copy;
            }
            existing = std::to_underlying(reg);
            makeBoundsLess(value, reg);
        }

        [[nodiscard]] machine::BlockId blockOf(BlockId block) noexcept
        {
            auto& mapped = _blocks[std::to_underlying(block)];
            if (mapped == intermediate::Unnumbered)
                mapped = std::to_underlying(_machine.createBlock(_function.block(block).hotness));
            return machine::BlockId { mapped };
        }

        // --- Emission
        // -----------------------------------------------------------------------------------------

        [[nodiscard]] std::expected<void, CompileError> emit()
        {
            // The entry block receives the arguments where the internal convention puts them.
            auto const entry = _machine.createBlock(intermediate::Hotness::Normal);
            _writer.moveTo(entry);
            emitEntry();
            // ret imm16 pops at most 65'535 bytes of stack arguments: a signature past them (some 8'000
            // parameters, beyond the default DecodeLimits) is refused, never popped short.
            if (_incomingBytes > X64PoppedBytesLimit)
                return std::unexpected { CompileError { .code = CompileErrorCode::FrameTooLarge,
                                                        .function = _context.codeIndex,
                                                        .requested = _incomingBytes,
                                                        .limit = X64PoppedBytesLimit } };
            auto const graph = intermediate::controlFlowGraphOf(_function, _memory);
            auto const order = machine::reversePostorderOf(graph, _memory);
            // The objects a block's immediate dominator checked, as its walk left them, are checked on every
            // path into the block (P20b): a block starts from them, so that a loop free of collection sites
            // reuses the checks of the arrays before it under the heapBase it keeps (ShareHeapBases). Blocks
            // are walked in reverse postorder, so a dominator's walk has ended before its blocks' begin.
            auto const dominators = intermediate::DominatorTree { graph, _memory };
            auto exits = std::pmr::vector<std::pmr::vector<CheckedAccess>>(
                _function.blockCount(), std::pmr::vector<CheckedAccess> { &_memory }, &_memory);
            for (auto const block: order)
            {
                auto const id = BlockId { block };
                _writer.moveTo(blockOf(id));
                _writer.trapsStore(std::nullopt); // what a trapCountdown names ends with its block
                _checkedAccesses.clear();
                if (auto const dominator = dominators.immediateDominator(id))
                    _checkedAccesses = exits[std::to_underlying(*dominator)];
                auto parameters = std::pmr::vector<VirtualRegister> { &_memory };
                for (auto const parameter: _function.operands(_function.block(id).parameters))
                    parameters.push_back(registerOf(parameter));
                if (block != 0)
                    _machine.setParameters(blockOf(id), parameters);
                for (auto const index: _function.block(id).instructions)
                {
                    if (auto polled = poll(index); !polled)
                        return polled;
                    if (_coverage[index] == Coverage::Folded || isFoldedConstant(index))
                        continue;
                    if (_machine.growAhead(_writer.block(), _growth) == intermediate::WalkControl::Stop)
                        return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
                    auto const& row = _table[_rows[index]];
                    ++_statistics.hits[static_cast<std::size_t>(row.row)];
                    if (row.emitter.kind == EmitterKind::Unlowered)
                        return std::unexpected { CompileError {
                            .code = CompileErrorCode::UnsupportedFeature,
                            .feature = static_cast<Feature>(row.emitter.parameter),
                            .function = _context.codeIndex } };
                    // A call or throw that is a safepoint (P5b Decisions D15, D16): its site recorded for the
                    // stack maps, with its roots; one with exception edges clobbers every register, so that
                    // every value its landing pads read waits in a slot (machine::EdgeKind::Exceptional).
                    auto const safepoint = _function.safepointOf(_function.instruction(index));
                    _writer.callsClobber(safepoint && safepoint->edgeCount != 0
                                             ? machine::ClobberScope::Everything
                                             : machine::ClobberScope::Unpreserved);
                    auto const before = _machine.instructionCount();
                    emitRow(row, index);
                    noteZeroExtended(index, before);
                    _writer.callsClobber(machine::ClobberScope::Unpreserved);
                    if (safepoint)
                        recordSafepoint(index, *safepoint, before);
                }
                exits[block] = _checkedAccesses;
            }
            return {};
        }

        /// Records the safepoint @p safepoint of instruction @p index, just selected, whose machine
        /// instructions start at @p first: the one call of compiled code among them (CallDirect,
        /// CallDispatched) is a call's site, the stub call (CallStub) a throw's or a wait's; its roots are
        /// its exnrefs' registers, which the allocator keeps in root cells.
        void recordSafepoint(uint32_t index, intermediate::Safepoint const& safepoint, uint32_t first)
        {
            auto const operation = _function.instruction(index).operation;
            auto const throws = isThrow(operation);
            // An allocation's site is its AllocateObject stub's call (P20b).
            auto const stubbed = throws || operation == Operation::CallStub
                                 || operation == Operation::AllocateStruct
                                 || operation == Operation::AllocateArray;
            auto calls = std::views::iota(first, _machine.instructionCount())
                         | std::views::filter([this, stubbed](uint32_t instruction) {
                               auto const pseudo = pseudoOf(_machine.instruction(instruction).opcode);
                               return stubbed
                                          ? pseudo == Pseudo::CallStub
                                          : pseudo == Pseudo::CallDirect || pseudo == Pseudo::CallDispatched;
                           });
            auto const call = std::ranges::begin(calls);
            Require(call != std::ranges::end(calls));
            auto roots = std::pmr::vector<VirtualRegister> { &_memory };
            for (auto const root: _function.operands(safepoint.roots))
                roots.push_back(registerOf(root));
            _machine.addSafepoint(
                machine::MachineSafepoint { .instruction = *call,
                                            .kind = throws ? SiteKind::Throw : SiteKind::Call,
                                            .opaqueCount = safepoint.site.opaqueCount,
                                            .labelDepth = safepoint.site.labelDepth,
                                            .handler = safepoint.site.handler },
                roots);
        }

        /// Where the module's calls are sites, records the host path of the tail call through a dispatch row
        /// just selected as one: its out-of-line call of CallHost is Discarded, a native frame only, whose
        /// Wasm frame the tail call already left (P5b Decision D7).
        void recordDiscardedSite()
        {
            if (_context.siteTables != machine::SiteTables::Present)
                return;
            auto const tail = _machine.instructionCount() - 1;
            Require(pseudoOf(_machine.instruction(tail).opcode) == Pseudo::TailCallDispatched);
            _machine.addSafepoint(
                machine::MachineSafepoint { .instruction = tail, .kind = SiteKind::Discarded }, {});
        }

        /// Whether @p operation is a throw: its safepoint is its stub call's.
        [[nodiscard]] static constexpr bool isThrow(Operation operation) noexcept
        {
            return operation == Operation::Throw || operation == Operation::ThrowReference;
        }

        /// The operands of the instruction at @p index before its safepoint's (P5b Decision D16): a call's
        /// arguments, a throw's payload; all of them for an instruction that is no safepoint.
        [[nodiscard]] std::span<ValueId const> ownOperandsOf(uint32_t index) const
        {
            auto const& instruction = _function.instruction(index);
            auto const operands = operandsOf(index);
            auto const safepoint = _function.safepointOf(instruction);
            if (!safepoint)
                return operands;
            return operands.first(safepoint->roots.begin - instruction.operands.begin);
        }

        /// The exception edges of the safepoint at @p index, each to its landing pad with the values it
        /// passes, as setEdges() takes them (machine::EdgeKind::Exceptional); @p arguments keeps the values
        /// alive until then.
        void appendExceptionEdges(uint32_t index,
                                  std::pmr::vector<machine::EdgeTo>& edges,
                                  std::pmr::vector<std::pmr::vector<VirtualRegister>>& arguments)
        {
            for (auto const& target: _function.targets(_function.instruction(index)))
            {
                auto& passed = arguments.emplace_back();
                for (auto const value: _function.operands(target.arguments))
                    passed.push_back(registerOf(value));
                // A landing pad is its edge's alone (D15): the verifier lets no other edge enter one.
                auto const predecessors = _predecessors[std::to_underlying(target.block)];
                Require(predecessors <= 1);
                edges.push_back(machine::EdgeTo { .target = blockOf(target.block),
                                                  .arguments = passed,
                                                  .kind = machine::EdgeKind::Exceptional });
            }
        }

        /// The entry block: each argument copied out of its register, or loaded from its stack slot, then a
        /// jump into the function's first block with them.
        void emitEntry()
        {
            // The prologue's Entry pseudo-instruction, filled in by the entry poll's and charge's rows.
            auto const entry = std::array { immediate(0), immediate(0), immediate(0) };
            _entryInstruction = _writer.append(Pseudo::Entry, entry);
            auto const assignment =
                machine::assignCall(_conventions.internal, _parameterTypes, _resultTypes, _memory);
            auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
            // A V128 is copied out of its register whole (movaps) or loaded as its 16 bytes.
            auto const copyIn = [&](machine::ValueLocation const& location, Type type) {
                auto const reg = _writer.create(type);
                auto const registerClass = machine::registerClassOf(type);
                if (auto const* physicalRegister = std::get_if<PhysicalRegister>(&location))
                    _writer.emit(
                        registerClass == RegisterClass::Float ? Mnemonic::MovapsRR : Mnemonic::Mov64RR,
                        { _writer.def(reg),
                          machine::RegisterOperand { .name = machine::RegisterName::of(*physicalRegister),
                                                     .role = OperandRole::Use } });
                else
                    _writer.emit(
                        slotMoveOf(slotClassOf(type == Type::V128 ? machine::ValueWidth::Vector
                                                                  : machine::ValueWidth::Word,
                                               registerClass))
                            .loadIncoming,
                        { _writer.def(reg), immediate(std::get<machine::StackOffset>(location).bytes) });
                return reg;
            };
            // What ret pops of the caller's stack arguments (callee-pop, P5b Decision D7), and what a tail
            // call passes on.
            _incomingBytes = poppedBytesOf(_conventions.internal, _parameterTypes, _resultTypes, _memory);
            if (hidden != 0)
                _resultArea = copyIn(*assignment.resultPointer, Type::Pointer);
            auto arguments = std::pmr::vector<VirtualRegister> { &_memory };
            for (auto const [index, type]: core::views::enumerate(_parameterTypes))
                arguments.push_back(
                    copyIn(assignment.arguments.locations[hidden + static_cast<std::size_t>(index)], type));
            auto const first = blockOf(BlockId { 0 });
            // The function's first block's parameters are its arguments.
            auto const parameters = _function.operands(_function.block(BlockId { 0 }).parameters);
            Require(parameters.size() == arguments.size());
            for (auto const [index, parameter]: core::views::enumerate(parameters))
                bind(parameter, arguments[static_cast<std::size_t>(index)]);
            _machine.setEdges(_writer.block(), std::array { machine::EdgeTo { .target = first } });
            _writer.emit(Mnemonic::Jmp, { machine::LabelOperand { .block = first } });
        }

        /// Whether the instruction at @p index is a constant every use of which reads it as an immediate, or
        /// a v128.const or a float constant every use of which reads it from its pool (foldVectorConstants(),
        /// Pattern::RhsFloatConst).
        [[nodiscard]] bool isFoldedConstant(uint32_t index) const noexcept
        {
            auto const& instruction = _function.instruction(index);
            auto const isConstant = instruction.operation == Operation::I32Const
                                    || instruction.operation == Operation::I64Const
                                    || instruction.operation == Operation::F32Const
                                    || instruction.operation == Operation::F64Const
                                    || instruction.operation == Operation::V128Const;
            if (!isConstant)
                return false;
            auto const value = std::to_underlying(_function.operands(instruction.results)[0]);
            return _foldedUses[value] == _uses[value];
        }

        [[nodiscard]] std::span<ValueId const> operandsOf(uint32_t index) const noexcept
        {
            return _function.operands(_function.instruction(index).operands);
        }

        [[nodiscard]] std::span<uint64_t const> immediatesOf(uint32_t index) const noexcept
        {
            return _function.immediates(_function.instruction(index).immediates);
        }

        void define(uint32_t index, VirtualRegister reg)
        {
            bind(_function.operands(_function.instruction(index).results)[0], reg);
        }

        /// The folded load's address register, read by a memory operand.
        [[nodiscard]] MachineOperand foldedLoadAt(uint32_t index, std::size_t position)
        {
            auto const load = definitionOf(operandsOf(index)[position]);
            Require(load.has_value());
            return accessAt(operandsOf(*load)[0], immediatesOf(*load)[0]);
        }

        /// The memory operand of an access of @p memory through @p address (addressOf()): it may fault
        /// exactly where the address's guard relies on the guard pages, and the encoder records a fault site
        /// there, with the step countdown named to the block's trap sites (Writer::trapsStore()) as the
        /// register the handler reads it from, or the execution state where none is named. A load folded into
        /// its user is placed with that user, but nothing that names or changes the countdown lies between
        /// them: a faulting load folds across Pure instructions only (machine::FoldRuleTable).
        [[nodiscard]] MachineOperand accessAt(ValueId address, uint64_t memory)
        {
            auto operand = std::get<machine::MemoryOperand>(addressOf(address));
            operand.faultMode = faultModeOfAddress(address);
            operand.memory = static_cast<uint32_t>(memory);
            if (operand.faultMode == FaultMode::MayFault)
                operand.countdown = _writer.trapCountdownName();
            return operand;
        }

        /// The immediate of a constant operand, as the 32-bit field of an operation on @p type takes it.
        [[nodiscard]] int64_t immediateOperand(ValueId value, Type type) const noexcept
        {
            auto const constant = constantOf(value);
            ISOLINE_INVARIANT(constant.has_value());
            if (type == Type::I32)
                return static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(*constant)));
            return static_cast<int64_t>(*constant);
        }

        [[nodiscard]] static constexpr bool fitsByte(int64_t value) noexcept
        {
            return value >= std::numeric_limits<int8_t>::min() && value <= std::numeric_limits<int8_t>::max();
        }

        /// A General copy of @p value at @p width, for a two-address form.
        /// A two-address operation's copy of its first operand, which the operation then rewrites whole: a
        /// 32-bit form writes all 64 bits (zero-extended), so the copy moves the whole register (mov r64),
        /// and one the allocator puts onto its source is left out (encodeFunction()).
        [[nodiscard]] VirtualRegister twoAddressCopyOf(ValueId value)
        {
            auto const copy = _writer.general();
            _writer.emit(Mnemonic::Mov64RR, { _writer.def(copy), _writer.use(registerOf(value)) });
            return copy;
        }

        /// A copy of @p value of @p type in a register of its own: an I32's low 32 bits zero-extended (mov
        /// r32), for a reader of the whole register.
        [[nodiscard]] VirtualRegister copyOf(ValueId value, Type type)
        {
            auto const copy = _writer.general();
            _writer.emit(type == Type::I32 ? Mnemonic::Mov32RR : Mnemonic::Mov64RR,
                         { _writer.def(copy), _writer.use(registerOf(value)) });
            return copy;
        }

        /// select(a, b, c) of two V128s, at the Select or CompareSelect row @p kind: no cmov moves 16 bytes,
        /// so the condition's mask (setcc, then neg: every bit of it) in every lane takes a's bits where it
        /// is set and b's where not (pand, pandn, por).
        [[nodiscard]] VirtualRegister vectorSelect(EmitterKind kind, std::span<ValueId const> operands)
        {
            auto condition = ConditionCode::NotEqual;
            if (kind == EmitterKind::CompareSelect)
            {
                auto const compare = definitionOf(operands[2]);
                Require(compare.has_value());
                condition = compareFolded(*compare);
            }
            else
            {
                auto const reg = registerOf(operands[2]);
                _writer.emit(Mnemonic::Test32RR, { _writer.use(reg), _writer.use(reg) });
            }
            auto const flag = flagOf(condition);
            _writer.emit(Mnemonic::Neg32R, { _writer.useDef(flag) });
            auto const word = _writer.wide();
            _writer.emit(Mnemonic::MovdXR, { _writer.def(word), _writer.use(flag) });
            auto const mask = _writer.wide();
            _writer.emit(Mnemonic::PshufdRRI, { _writer.def(mask), _writer.use(word), immediate(0) });
            // Each a three-address step: a copy and the legacy two-address form, or its VEX form (D10).
            auto const encoding = vectorEncodingFor(_features);
            auto const step = [&](Mnemonic legacy, VirtualRegister left, VirtualRegister right) {
                auto const result = _writer.wide();
                if (encoding != VectorEncoding::Legacy)
                {
                    auto const vex = vexFormOf(legacy);
                    Require(vex.has_value()); // VexFormTable has every form below
                    _writer.emit(*vex, { _writer.def(result), _writer.use(left), _writer.use(right) });
                    return result;
                }
                _writer.emit(Mnemonic::MovapsRR, { _writer.def(result), _writer.use(left) });
                _writer.emit(legacy, { _writer.useDef(result), _writer.use(right) });
                return result;
            };
            auto const chosen = step(Mnemonic::PandRR, mask, registerOf(operands[0]));
            auto const kept = step(Mnemonic::PandnRR, mask, registerOf(operands[1]));
            return step(Mnemonic::PorRR, chosen, kept);
        }

        /// The float constant of bits @p bits and type @p type in a register of its own: zero by a register's
        /// xor with itself, any other loaded from the function's pool.
        [[nodiscard]] VirtualRegister floatConstant(intermediate::Type type, uint64_t bits)
        {
            auto const result = _writer.vector();
            if (bits == 0)
                _writer.emit(Pseudo::LoadVectorConstant, { _writer.def(result), immediate(0), immediate(0) });
            else
                _writer.emit(floatWidthOf(type) == FloatWidth::Single ? Mnemonic::MovssRM : Mnemonic::MovsdRM,
                             { _writer.def(result), _machine.addConstant(bits) });
            return result;
        }

        /// The scalar float operation @p form, a legacy two-address one, of @p left and @p right, a register
        /// or a memory operand, into a register of its own: under AVX by its VEX form of three operands,
        /// which leaves @p left as it is (D10); else of a copy of @p left.
        [[nodiscard]] VirtualRegister floatArithmetic(Mnemonic form,
                                                      ValueId left,
                                                      MachineOperand const& right)
        {
            if (vectorEncodingFor(_features) == VectorEncoding::Legacy)
            {
                auto const result = floatCopyOf(left);
                _writer.emit(form, { _writer.useDef(result), right });
                return result;
            }
            auto const vex = vexFormOf(form);
            Require(vex.has_value()); // VexFormTable has every scalar float operation's
            auto const result = _writer.vector();
            _writer.emit(*vex, { _writer.def(result), _writer.use(registerOf(left)), right });
            return result;
        }

        [[nodiscard]] VirtualRegister floatCopyOf(ValueId value)
        {
            auto const copy = _writer.vector();
            _writer.emit(Mnemonic::MovapsRR, { _writer.def(copy), _writer.use(registerOf(value)) });
            return copy;
        }

        /// setcc of @p condition into a fresh register, zero-extended.
        [[nodiscard]] VirtualRegister flagOf(ConditionCode condition)
        {
            auto const flag = _writer.general();
            _writer.emit(Mnemonic::Setcc8R, { conditionOperand(condition), _writer.def(flag) });
            auto const value = _writer.general();
            _writer.emit(Mnemonic::Movzx32R8, { _writer.def(value), _writer.use(flag) });
            return value;
        }

        /// The comparison at @p compare emitted as its cmp or test: its condition.
        /// A comparison folded into its user: the form, the condition its result is, and its two operands.
        struct FoldedComparison
        {
            Mnemonic form {};           ///< cmp, test, ucomiss or ucomisd.
            ConditionCode condition {}; ///< True exactly when the comparison is.
            MachineOperand left {};     ///< A register.
            MachineOperand right {};    ///< A register, or an immediate.
            RegisterClass operands {};  ///< The class of its registers.
        };

        /// The comparison at @p compare, as its user emits it (isFoldableComparison()): a zero test of its
        /// register, a test of a Ref's kind byte, a float ordering in its row's operand order, or an integer
        /// compare with an immediate where the right one fits.
        [[nodiscard]] FoldedComparison foldedComparisonOf(uint32_t compare)
        {
            auto const& instruction = _function.instruction(compare);
            auto const operands = operandsOf(compare);
            // An and with a constant (testedAndOf()) folded into its user: its test against the constant,
            // true where any bit tested is set; or, under a zero test, where none is.
            auto const testedOf = [&](uint32_t conjunction, ConditionCode condition) {
                auto const masked = operandsOf(conjunction);
                auto const type = _function.instruction(conjunction).type;
                return FoldedComparison { .form = type == Type::I32 ? Mnemonic::Test32RI : Mnemonic::Test64RI,
                                          .condition = condition,
                                          .left = _writer.use(registerOf(masked[0])),
                                          .right = immediate(immediateOperand(masked[1], type)),
                                          .operands = RegisterClass::General };
            };
            if (instruction.operation == Operation::I32And || instruction.operation == Operation::I64And)
                return testedOf(compare, ConditionCode::NotEqual);
            if (auto const conjunction = definitionOf(operands[0]);
                conjunction && _coverage[*conjunction] == Coverage::Folded
                && (_function.instruction(*conjunction).operation == Operation::I32And
                    || _function.instruction(*conjunction).operation == Operation::I64And))
                return testedOf(*conjunction, ConditionCode::Equal);
            auto const& range = RowsByOperation[static_cast<std::size_t>(instruction.operation)];
            auto const& baseline = _table[range.end - 1].emitter;
            auto const type = _function.typeOf(operands[0]);
            auto const operandOf = [&](ValueId value) {
                return _writer.use(registerOf(value));
            };
            auto folded = FoldedComparison { .form = baseline.form,
                                             .condition = baseline.condition,
                                             .left = operandOf(operands[0]),
                                             .right = {},
                                             .operands = machine::registerClassOf(type) };
            // Read for every kind, though only a float compare's parameter is an order: a case without a
            // block of its own leaves no closing brace after its return, which coverage counts as a line
            // never run.
            auto const swapped = static_cast<OperandOrder>(baseline.parameter) == OperandOrder::Swapped;
            switch (baseline.kind)
            {
                case EmitterKind::TestZero: folded.right = folded.left; return folded;
                case EmitterKind::RefIsNull:
                    // A null Ref's kind byte is 0 (RefIsNull's row): test of the low byte, true on Equal.
                    folded.form = Mnemonic::Test8RR;
                    folded.condition = ConditionCode::Equal;
                    folded.right = folded.left;
                    return folded;
                case EmitterKind::FloatCompare:
                    folded.left = operandOf(operands[swapped ? 1 : 0]);
                    folded.right = operandOf(operands[swapped ? 0 : 1]);
                    return folded;
                default: break;
            }
            Require(baseline.kind == EmitterKind::Compare);
            // A dispatch row's TypeId its trap reads in memory (dispatchTypeReadOf()): the other operand
            // against it, an equality's operands swapped where it is the first.
            for (auto const [position, operand]: core::views::enumerate(operands))
            {
                auto const read = definitionOf(operand);
                if (!read || _coverage[*read] != Coverage::Folded
                    || _function.instruction(*read).operation != Operation::LoadDispatchType)
                    continue;
                folded.form = Mnemonic::Cmp32RM;
                folded.left = operandOf(operands[1 - position]);
                folded.right =
                    _writer.at(registerOf(operandsOf(*read)[0]),
                               static_cast<int64_t>(layoutOf(FunctionDispatchField::TypeId).offset));
                return folded;
            }
            if (!fitsImmediate(operands[1], type))
            {
                folded.right = operandOf(operands[1]);
                return folded;
            }
            auto const& immediateRow = _table[range.begin].emitter;
            Require(immediateRow.kind == EmitterKind::CompareImmediate);
            auto const value = immediateOperand(operands[1], type);
            folded.form = fitsByte(value) ? immediateRow.alternate : immediateRow.form;
            folded.right = immediate(value);
            return folded;
        }

        /// Emits the comparison at @p compare for its user, a select's cmov.
        /// @return The condition its result is.
        [[nodiscard]] ConditionCode compareFolded(uint32_t compare)
        {
            auto const folded = foldedComparisonOf(compare);
            _writer.emit(folded.form, { folded.left, folded.right });
            return folded.condition;
        }

        /// The register views of table @p table of the instance: table 0's straight from the context
        /// (InstanceContextField::Table0), any other's through the context's tables.
        [[nodiscard]] VirtualRegister tableViewOf(uint64_t table)
        {
            if (table == 0)
            {
                auto const view = _writer.general();
                _writer.emit(
                    Mnemonic::Mov64RM,
                    { _writer.def(view), at(Gpr::R14, layoutOf(InstanceContextField::Table0).offset) });
                return view;
            }
            auto const tables = _writer.general();
            _writer.emit(
                Mnemonic::Mov64RM,
                { _writer.def(tables), at(Gpr::R14, layoutOf(InstanceContextField::Tables).offset) });
            auto const view = _writer.general();
            _writer.emit(
                Mnemonic::Mov64RM,
                { _writer.def(view), _writer.at(tables, static_cast<int64_t>(table * sizeof(void*))) });
            return view;
        }

        /// The I32 @p value is, or an I64 zero-extends (translation widens every stub operand to a word), or
        /// an I64 constant below 2^32 (the widening folded): what holds it below 2^32; none for a value that
        /// may reach past.
        [[nodiscard]] std::optional<ValueId> narrowOf(ValueId value) const noexcept
        {
            if (_function.typeOf(value) == Type::I32)
                return value;
            if (auto const bits = constantOf(value); bits && *bits <= std::numeric_limits<uint32_t>::max())
                return value;
            return wideningOf(value).transform([this](uint32_t widening) {
                return _function.operands(_function.instruction(widening).operands)[0];
            });
        }

        /// The I64ExtendI32U instruction that defines @p value; none for any other definition.
        [[nodiscard]] std::optional<uint32_t> wideningOf(ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition || _function.instruction(*definition).operation != Operation::I64ExtendI32U)
                return std::nullopt;
            return definition;
        }

        /// The offset span of a copy from memory @p source to memory @p destination (copyOffsetSpanOf()), of
        /// the smaller of their declared minimums; 0 where either minimum is unknown, read as a minimum of 0,
        /// whose span is 0.
        [[nodiscard]] int64_t copySpanOf(uint64_t destination, uint64_t source) const noexcept
        {
            return static_cast<int64_t>(copyOffsetSpanOf(
                std::min(memoryMinimumOf(destination).value_or(0), memoryMinimumOf(source).value_or(0))));
        }

        /// memory.copy of operands below 2^32, as @p pseudo (Pseudo::CopyMemory, or Pseudo::SharedCopyMemory,
        /// whose rep movsb defines rdi and rsi besides): the destination, source and count zero-extended into
        /// the registers its constraints fix, its fast path's call and its out-of-line stub call a call site
        /// of the host convention.
        void copyMemory(std::span<ValueId const> operands, Pseudo pseudo)
        {
            auto copy = std::vector<MachineOperand> {
                immediate(static_cast<int64_t>(*constantOf(operands[0]))),
                immediate(static_cast<int64_t>(*constantOf(operands[1]))),
                _context.config.spectre == SpectreGuard::Enabled ? MachineOperand { _writer.clampZero() }
                                                                 : immediate(0),
                immediate(copySpanOf(*constantOf(operands[0]), *constantOf(operands[1]))),
                _writer.use(copyOf(*narrowOf(operands[2]), Type::I32)),
                _writer.use(copyOf(*narrowOf(operands[3]), Type::I32)),
                _writer.use(copyOf(*narrowOf(operands[4]), Type::I32)),
                MachineOperand { machine::ClobberOperand { .convention = _conventions.host.convention } },
            };
            if (pseudo == Pseudo::SharedCopyMemory)
            {
                // rep movsb's destination and source, which its constraints fix to rdi and rsi.
                copy.emplace_back(_writer.def(_writer.general()));
                copy.emplace_back(_writer.def(_writer.general()));
            }
            auto const call = _writer.append(pseudo, copy);
            _machine.addCallSite(call, stubOutgoingBytes(_conventions.host, 1, _memory));
        }

        /// memory.fill of operands below 2^32, as @p pseudo (Pseudo::FillMemory, or
        /// Pseudo::SharedFillMemory): the destination, value and count zero-extended into the registers its
        /// constraints fix, its fast path's call and its out-of-line stub call a call site of the host
        /// convention.
        void fillMemory(std::span<ValueId const> operands, Pseudo pseudo)
        {
            auto const memory = *constantOf(operands[0]);
            auto const fill = std::vector<MachineOperand> {
                immediate(static_cast<int64_t>(memory)),
                _context.config.spectre == SpectreGuard::Enabled ? MachineOperand { _writer.clampZero() }
                                                                 : immediate(0),
                immediate(copySpanOf(memory, memory)),
                _writer.use(copyOf(*narrowOf(operands[1]), Type::I32)),
                _writer.use(copyOf(*narrowOf(operands[2]), Type::I32)),
                _writer.use(copyOf(*narrowOf(operands[3]), Type::I32)),
                MachineOperand { machine::ClobberOperand { .convention = _conventions.host.convention } },
            };
            auto const call = _writer.append(pseudo, fill);
            _machine.addCallSite(call, stubOutgoingBytes(_conventions.host, 1, _memory));
        }

        /// The MemoryView of memory @p memory of the instance.
        [[nodiscard]] VirtualRegister memoryViewOf(uint64_t memory)
        {
            auto const memories = _writer.general();
            _writer.emit(
                Mnemonic::Mov64RM,
                { _writer.def(memories), at(Gpr::R14, layoutOf(InstanceContextField::Memories).offset) });
            auto const view = _writer.general();
            _writer.emit(
                Mnemonic::Mov64RM,
                { _writer.def(view), _writer.at(memories, static_cast<int64_t>(memory * sizeof(void*))) });
            return view;
        }

        /// The store's dispatch rows, through the execution state: fixed for the store's life.
        [[nodiscard]] VirtualRegister dispatchRows()
        {
            auto const rows = _writer.general();
            _writer.emit(
                Mnemonic::Mov64RM,
                { _writer.def(rows), at(Gpr::R15, layoutOf(ExecutionStateField::DispatchRows).offset) });
            return rows;
        }

        /// The field @p field of a record @p record points at, at 64 or 32 bits.
        [[nodiscard]] VirtualRegister fieldOf(VirtualRegister record, std::size_t offset, IntegerWidth width)
        {
            auto const value = _writer.general();
            _writer.emit(width == IntegerWidth::Bits32 ? Mnemonic::Mov32RM : Mnemonic::Mov64RM,
                         { _writer.def(value), _writer.at(record, static_cast<int64_t>(offset)) });
            return value;
        }

        /// The cell of global @p global.
        [[nodiscard]] VirtualRegister globalCellOf(uint64_t global)
        {
            auto const cells = _writer.general();
            _writer.emit(
                Mnemonic::Mov64RM,
                { _writer.def(cells), at(Gpr::R14, layoutOf(InstanceContextField::Globals).offset) });
            return fieldOf(cells, global * sizeof(void*), IntegerWidth::Bits64);
        }

        /// The arguments of a call, from @p first on.
        [[nodiscard]] std::pmr::vector<CallValue> callArguments(uint32_t index, std::size_t first)
        {
            auto values = std::pmr::vector<CallValue> { &_memory };
            for (auto const value: ownOperandsOf(index).subspan(first))
                values.push_back(CallValue { .reg = registerOf(value), .type = _function.typeOf(value) });
            return values;
        }

        [[nodiscard]] std::pmr::vector<Type> resultTypesOf(uint32_t index) const
        {
            auto types = std::pmr::vector<Type> { &_memory };
            for (auto const value: _function.operands(_function.instruction(index).results))
                types.push_back(_function.typeOf(value));
            return types;
        }

        void defineAll(uint32_t index, std::span<VirtualRegister const> registers)
        {
            for (auto const [position, value]:
                 core::views::enumerate(_function.operands(_function.instruction(index).results)))
                bind(value, registers[static_cast<std::size_t>(position)]);
        }

        /// For each target of the terminator at @p index, the position of the target whose edge it takes: its
        /// own, or for a switch the first target to the same block with the same arguments. A jump table
        /// names a target once per entry, and 65'520 entries to two blocks are two edges, not 65'520: one
        /// split block each where the edge is critical, one set of edge moves.
        /// @param index The terminator.
        /// @param targets Its targets (intermediate::Function::targets()).
        /// @return Each target's leader, in target order.
        [[nodiscard]] std::pmr::vector<std::size_t> edgeLeadersOf(
            uint32_t index, std::span<intermediate::BranchTarget const> targets)
        {
            auto leaders = std::pmr::vector<std::size_t> { &_memory };
            leaders.reserve(targets.size());
            auto const grouped = _function.instruction(index).operation == intermediate::Operation::Switch;
            for (auto const [position, target]: core::views::enumerate(targets))
            {
                auto const block = std::to_underlying(target.block);
                auto const at = static_cast<std::size_t>(position);
                if (grouped && _leaderStamp[block] == index
                    && std::ranges::equal(_function.operands(targets[_leader[block]].arguments),
                                          _function.operands(target.arguments)))
                {
                    leaders.push_back(_leader[block]);
                    continue;
                }
                if (_leaderStamp[block] != index)
                {
                    _leaderStamp[block] = index;
                    _leader[block] = at;
                }
                leaders.push_back(at);
            }
            return leaders;
        }

        /// The registers the edge of terminator @p index to @p target passes, one of its @p targetCount
        /// targets: each value's, but a constant's the edge materializes (materializesOnEdge()), by @p edge,
        /// the writer of the block it is materialized in, once for each value however often it passes it.
        [[nodiscard]] std::pmr::vector<VirtualRegister> edgeArgumentsOf(
            uint32_t index,
            std::size_t targetCount,
            intermediate::BranchTarget const& target,
            Writer const& edge)
        {
            auto const values = _function.operands(target.arguments);
            auto passed = std::pmr::vector<VirtualRegister> { &_memory };
            passed.reserve(values.size());
            for (auto const [position, value]: core::views::enumerate(values))
            {
                auto const constant = materializesOnEdge(index, targetCount, target.block, value)
                                          ? constantOf(value)
                                          : std::nullopt;
                if (!constant)
                {
                    passed.push_back(registerOf(value));
                    continue;
                }
                auto const earlier = values.first(static_cast<std::size_t>(position));
                if (auto const same = std::ranges::find(earlier, value); same != earlier.end())
                {
                    passed.push_back(passed[static_cast<std::size_t>(same - earlier.begin())]);
                    continue;
                }
                passed.push_back(
                    materializeInteger(edge, integerWidthOf(_function.typeOf(value)), *constant));
            }
            return passed;
        }

        /// The edges of a terminator and its targets' labels: each target with its arguments, through a split
        /// block when the edge is critical (two successors here, two predecessors there). A switch's targets
        /// to one block with the same arguments share an edge (edgeLeadersOf()).
        [[nodiscard]] std::pmr::vector<machine::BlockId> edgesOf(uint32_t index)
        {
            auto const targets = _function.targets(_function.instruction(index));
            auto const leaders = edgeLeadersOf(index, targets);
            // A block whose call has exception edges has its landing pads for successors too (P5b Decision
            // D15): its jump's edge is then critical where its target has other predecessors.
            auto const edgeCall = _function.edgeCall(BlockId { _blockOf[index] });
            auto const critical = targets.size() > 1 || edgeCall.has_value();
            auto edges = std::pmr::vector<machine::EdgeTo> { &_memory };
            auto labels = std::pmr::vector<machine::BlockId> { &_memory };
            labels.reserve(targets.size());
            // Each edge's arguments, alive until setEdges() has taken them: one per leader, and one per
            // exception edge.
            auto arguments = std::pmr::vector<std::pmr::vector<VirtualRegister>> { &_memory };
            arguments.reserve(static_cast<std::size_t>(std::ranges::count_if(
                                  std::views::iota(std::size_t { 0 }, leaders.size()),
                                  [&](std::size_t position) { return leaders[position] == position; }))
                              + (edgeCall ? _function.targets(_function.instruction(*edgeCall)).size() : 0));
            auto const here = _writer.block();
            for (auto const [position, target]: core::views::enumerate(targets))
            {
                auto const leader = leaders[static_cast<std::size_t>(position)];
                if (leader != static_cast<std::size_t>(position))
                {
                    labels.push_back(labels[leader]);
                    continue;
                }
                auto const destination = blockOf(target.block);
                auto& passed = arguments.emplace_back();
                if (critical && _predecessors[std::to_underlying(target.block)] > 1)
                {
                    auto const split = _machine.createBlock(intermediate::Hotness::Normal);
                    passed = edgeArgumentsOf(index, targets.size(), target, Writer { _machine, split });
                    _machine.setEdges(
                        split, std::array { machine::EdgeTo { .target = destination, .arguments = passed } });
                    std::ignore = _machine.append(
                        split,
                        opcodeOf(Mnemonic::Jmp),
                        std::array { MachineOperand { machine::LabelOperand { .block = destination } } });
                    edges.push_back(machine::EdgeTo { .target = split });
                    labels.push_back(split);
                }
                else
                {
                    passed = edgeArgumentsOf(index, targets.size(), target, _writer);
                    edges.push_back(machine::EdgeTo { .target = destination, .arguments = passed });
                    labels.push_back(destination);
                }
            }
            if (edgeCall)
                appendExceptionEdges(*edgeCall, edges, arguments);
            _machine.setEdges(here, edges);
            return labels;
        }

        /// Whether instruction @p index ends what a trapCountdown named to the trap sites after it: a poll
        /// changes the countdown, and a call, or a store or reload of it, leaves the state holding the live
        /// one.
        [[nodiscard]] bool endsTrapCountdown(uint32_t index) const noexcept
        {
            auto const& instruction = _function.instruction(index);
            auto const isCountdown = [&] {
                return _function.immediates(instruction.immediates)[0]
                       == std::to_underlying(intermediate::ContextValue::StepCountdown);
            };
            switch (intermediate::countdownRuleOf(instruction.operation))
            {
                case intermediate::CountdownRule::Changes:
                case intermediate::CountdownRule::FollowsStored:
                case intermediate::CountdownRule::Call: return true;
                case intermediate::CountdownRule::Stores:
                case intermediate::CountdownRule::Reloads: return isCountdown();
                case intermediate::CountdownRule::Neutral:
                case intermediate::CountdownRule::TrapSite:
                case intermediate::CountdownRule::TrapsStore:
                case intermediate::CountdownRule::ReadsStored: return false;
            }
            return false; // uncovered(countdown-rule-without-case)
        }

        /// The value @p value of @p type moved between its register and the host-scratch cell at
        /// [@p cells + @p offset]: as the stubs encode values (runtime::encodeValue()), its bits
        /// zero-extended in word 0 and 0 in word 1; a Ref in both words (refWordFromCell(), refWordToCell()).
        void transferCell(
            VirtualRegister value, Type type, VirtualRegister cells, int64_t offset, CellTransfer transfer)
        {
            if (type == Type::Ref)
            {
                auto const first = _writer.general();
                auto const second = _writer.general();
                auto const reg = [&](RefRegister which, OperandRole role) {
                    auto name = which == RefRegister::First ? first : second;
                    if (which == RefRegister::Word)
                        name = value;
                    return MachineOperand { machine::RegisterOperand { .name = _machine.name(name),
                                                                       .role = role } };
                };
                auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> list) {
                    _writer.emit(mnemonic, list);
                };
                if (transfer == CellTransfer::Load)
                    refWordFromCell(emit, reg, _writer.at(cells, offset), _writer.at(cells, offset + 8));
                else
                    refWordToCell(emit, reg, _writer.at(cells, offset), _writer.at(cells, offset + 8));
                return;
            }
            if (transfer == CellTransfer::Load)
            {
                _writer.emit(valueFormOf(type).load, { _writer.def(value), _writer.at(cells, offset) });
                return;
            }
            _writer.emit(Mnemonic::Mov64MI32, { _writer.at(cells, offset), immediate(0) });
            _writer.emit(Mnemonic::Mov64MI32, { _writer.at(cells, offset + 8), immediate(0) });
            _writer.emit(valueFormOf(type).store, { _writer.at(cells, offset), _writer.use(value) });
        }

        /// ExecutionState::hostScratch's address, in a register of its own.
        [[nodiscard]] VirtualRegister hostScratchCells()
        {
            auto const cells = _writer.general();
            _writer.emit(
                Mnemonic::Mov64RM,
                { _writer.def(cells), at(Gpr::R15, layoutOf(ExecutionStateField::HostScratch).offset) });
            return cells;
        }

        /// caughtValue (P5b Decision D15): a landing pad's caught value, from the host-scratch cell its
        /// immediate names, where the unwinder wrote it.
        void emitCaughtValue(uint32_t index)
        {
            auto const immediates = immediatesOf(index);
            auto const type = static_cast<Type>(immediates[1]);
            auto const value = _writer.create(type);
            transferCell(value,
                         type,
                         hostScratchCells(),
                         static_cast<int64_t>(immediates[0] * sizeof(runtime::RawValue)),
                         CellTransfer::Load);
            define(index, value);
        }

        /// throw or throw_ref (P5b Decision D15), a terminator: a throw's payload to the host scratch, one
        /// value a cell, where the Throw stub reads it; then the stub (Throw of the tag, or ThrowReference of
        /// the exnref), its call the safepoint, and Pseudo::ThrowExit on its status. Its exception edges, to
        /// landing pads of this frame, are its block's only edges.
        void emitThrow(EmitterKind kind, uint32_t index)
        {
            auto const operands = ownOperandsOf(index);
            if (kind == EmitterKind::Throw)
            {
                if (!operands.empty())
                {
                    auto const cells = hostScratchCells();
                    for (auto const [cell, value]: core::views::enumerate(operands))
                        transferCell(registerOf(value),
                                     _function.typeOf(value),
                                     cells,
                                     static_cast<int64_t>(cell)
                                         * static_cast<int64_t>(sizeof(runtime::RawValue)),
                                     CellTransfer::Store);
                }
                auto const tag = materializeInteger(_writer, IntegerWidth::Bits64, immediatesOf(index)[0]);
                throwStub(_writer, _conventions, RuntimeStub::Throw, std::array { tag });
            }
            else
                throwStub(_writer,
                          _conventions,
                          RuntimeStub::ThrowReference,
                          std::array { registerOf(operands[0]) });
            auto edges = std::pmr::vector<machine::EdgeTo> { &_memory };
            auto passed = std::pmr::vector<std::pmr::vector<VirtualRegister>> { &_memory };
            passed.reserve(_function.targets(_function.instruction(index)).size());
            appendExceptionEdges(index, edges, passed);
            _machine.setEdges(_writer.block(), edges);
        }

        void emitRow(SelectionRow const& row, uint32_t index);

        /// The instruction operands a row's steps name: Operand0 to Operand3.
        static constexpr auto StepOperandSlots = std::size_t { 4 };

        /// The largest displacement x86-64 encodes, the bound of the displacement facts.
        static constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };

        /// The operations whose immediates are a memory check's: [memory, offset, span].
        static constexpr auto MemoryCheckOperations = std::to_array<Operation>({
            Operation::CheckMemory,
            Operation::CheckMemoryContained,
            Operation::CheckMemoryIndex,
        });

        /// What holds of the instruction at @p index, its operands in @p registers, as its row's steps test
        /// it: read once, before the first step, so that a step's write does not change what a later one
        /// tests.
        [[nodiscard]] machine::Facts factsOf(uint32_t index, std::span<VirtualRegister const> registers) const
        {
            using machine::Fact;
            auto const& instruction = _function.instruction(index);
            auto facts = machine::Facts {};
            // A guard that needs no select (checkMemoryContained's) emits none, as on arm64; x86-64's stores
            // never tear, so translation emits none for it today.
            auto const guard = intermediate::guardRowOf(instruction.operation);
            if (_context.config.spectre == SpectreGuard::Enabled
                && !(guard && intermediate::needsNoSelect(*guard)))
                facts = facts.with(Fact::SpectreGuard);
            auto const operands = operandsOf(index);
            if (!registers.empty()
                && machine::registerClassOf(_function.typeOf(operands[0])) == RegisterClass::General
                && _writer.highHalfOf(registers[0]) == HighHalf::Zero)
                facts = facts.with(Fact::HighHalfZero);
            if (!std::ranges::contains(MemoryCheckOperations, instruction.operation))
                return facts;
            auto const immediates = immediatesOf(index);
            auto const offset = immediates[1];
            auto const span = immediates[2];
            if (offset == 0)
                facts = facts.with(Fact::OffsetIsZero);
            if (offset <= Int32Maximum)
                facts = facts.with(Fact::OffsetFitsDisplacement);
            if (offset + span <= Int32Maximum)
                facts = facts.with(Fact::EndFitsDisplacement);
            if (intermediate::memoryClampOf(offset, span, memoryMinimumOf(immediates[0]))
                == intermediate::MemoryClamp::Index)
                facts = facts.with(Fact::IndexClamp);
            return facts;
        }

        /// The operand a selection row of @p pattern reads as an immediate, not a register, if it reads one.
        [[nodiscard]] static constexpr std::optional<std::size_t> constantOperandOf(Pattern pattern) noexcept
        {
            switch (pattern)
            {
                case Pattern::RhsConst32:
                case Pattern::RhsNonZeroConst:
                case Pattern::AddressAddConst:
                case Pattern::AddOfAddConst: return 1;
                default: return std::nullopt;
            }
        }

        /// Emits the selection row @p row, whose emitter is steps(), for the instruction at @p index.
        void emitStepRow(SelectionRow const& row, uint32_t index)
        {
            auto const operands = operandsOf(index);
            auto const constant = constantOperandOf(row.pattern).transform([&](std::size_t position) {
                return immediateOperand(operands[position], _function.typeOf(operands[0]));
            });
            emitStepRow(static_cast<StepRowId>(row.emitter.parameter), index, row.emitter, constant);
        }

        /// Emits StepRows.def's @p row for the instruction at @p index, its selection row's forms and
        /// condition those of @p emitter and its constant operand @p constant, and defines its result: the
        /// register the steps bound to it, or the guarded address a Bind step made it.
        void emitStepRow(StepRowId row,
                         uint32_t index,
                         Emission const& emitter = {},
                         std::optional<int64_t> constant = std::nullopt)
        {
            auto const operands = operandsOf(index);
            Require(operands.size() <= StepOperandSlots);
            // A register of each operand the steps read, in operand order; none of an operand read as an
            // immediate, which is then not materialized.
            auto const read = StepRowTable[std::to_underlying(row)].operandsRead;
            auto registers = std::array<VirtualRegister, StepOperandSlots> {};
            for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()))
                if ((read & (1U << position)) != 0)
                    registers[position] = registerOf(operands[position]);
            auto const used = std::span<VirtualRegister const>(registers).first(operands.size());
            auto const immediates = immediatesOf(index);
            // A memory check's bound - span, where the bound's definition made it (BoundLess).
            auto const isMemoryCheck =
                std::ranges::contains(MemoryCheckOperations, _function.instruction(index).operation);
            auto facts = factsOf(index, used);
            if (constant && fitsByte(*constant))
                facts = facts.with(machine::Fact::ImmediateEncodes);
            auto const isI32 = !operands.empty() && _function.typeOf(operands[0]) == Type::I32;
            auto const inputs =
                StepInputs { .facts = facts,
                             .operands = used,
                             .immediates = immediates,
                             .sharedLimit =
                                 isMemoryCheck ? boundLessOf(operands[2], immediates[2]) : std::nullopt,
                             .form = emitter.form,
                             .alternate = emitter.alternate,
                             .condition = emitter.condition,
                             .constant = constant,
                             .width = isI32 ? IntegerWidth::Bits32 : IntegerWidth::Bits64 };
            auto const bindings = x86_64::emitSteps(_writer, stepsOf(row), inputs);
            if (bindings.address)
                defineAddress(index, *bindings.address);
            else
                define(index, *bindings.registers[std::to_underlying(machine::Slot::Result)]);
        }

        /// Records, for every I32 result of the instruction at @p index, whether the row just emitted (the
        /// instructions from the @p before-th on) wrote its register only with 32-bit forms, which zero the
        /// high half (Writer::zeroThroughout()): what a guard of it as an index then needs not copy again, in
        /// any block (#42). A result the row binds to another value's register, or writes by a
        /// pseudo-instruction or a 64-bit form, stays unknown.
        void noteZeroExtended(uint32_t index, uint32_t before)
        {
            for (auto const result: _function.operands(_function.instruction(index).results))
            {
                if (_function.typeOf(result) != Type::I32
                    || _registers[std::to_underlying(result)] == intermediate::Unnumbered)
                    continue;
                auto const reg = registerOf(result);
                if (writesOnly32(_machine.name(reg), before))
                    _writer.zeroThroughout(reg);
            }
        }

        /// Whether an instruction appended since the @p before-th writes @p reg, and every one that does
        /// writes it through a 32-bit slot of its encoding row.
        [[nodiscard]] bool writesOnly32(machine::RegisterName reg, uint32_t before) const noexcept
        {
            auto writes = 0U;
            for (auto const position: std::views::iota(before, _machine.instructionCount()))
                for (auto const [slot, operand]: core::views::enumerate(_machine.operands(position)))
                {
                    auto const* const written = std::get_if<machine::RegisterOperand>(&operand);
                    if (written == nullptr || written->name != reg
                        || written->role == machine::OperandRole::Use)
                        continue;
                    auto const mnemonic = mnemonicOf(_machine.instruction(position).opcode);
                    if (!mnemonic)
                        return false;
                    auto const slots = encodingRow(*mnemonic).slots;
                    if (static_cast<std::size_t>(slot) >= slots.size()
                        || slots[static_cast<std::size_t>(slot)].kind != OperandKind::General32)
                        return false;
                    ++writes;
                }
            return writes != 0;
        }
        void emitArithmetic(SelectionRow const& row, uint32_t index);
        void emitMemory(SelectionRow const& row, uint32_t index);
        void emitState(SelectionRow const& row, uint32_t index);
        void emitControl(SelectionRow const& row, uint32_t index);
        void emitAggregate(SelectionRow const& row, uint32_t index);
        void emitStubbedAggregate(RuntimeStub stub, uint64_t opcode, uint64_t a, uint64_t b, uint32_t index);
        [[nodiscard]] HeapRegisters const& heapOf(ValueId base);
        /// The offset of the struct @p object, checked against the bound of the heap @p base loaded for @p
        /// reach bytes (D12): once per object and heapBase in a block, a later access checking only a further
        /// reach.
        [[nodiscard]] VirtualRegister checkedFieldObject(ValueId base, ValueId object, uint64_t reach);
        /// The object @p object as this block checked it under the heapBase @p base, for @p reach bytes at
        /// least: found, its reach extended where needed, or checked here (D12).
        [[nodiscard]] CheckedObject& checkedObject(ValueId base, ValueId object, uint64_t reach);
        /// The array @p array checked under the heapBase @p base, its length loaded: once per array and
        /// heapBase in a block (checkedObject()).
        [[nodiscard]] CheckedObject& checkedArray(ValueId base, ValueId array);
        /// The offset of the array @p array whose element an access reaches through a checkArrayIndex under
        /// the heapBase @p base: the one this block checked it with, else computed afresh from @p reference.
        [[nodiscard]] VirtualRegister elementObjectOffset(ValueId base,
                                                          ValueId array,
                                                          VirtualRegister reference);
        void emitSequence(Sequence sequence, uint32_t index);
        void emitVectorSequence(VectorSequence sequence,
                                VectorEncoding encoding,
                                uint32_t index,
                                SequenceContext const& context = {})
        {
            emitVectorSequence(vectorSequenceRow(sequence), encoding, index, context);
        }

        void emitVectorSequence(VectorSequenceRow const& row,
                                VectorEncoding encoding,
                                uint32_t index,
                                SequenceContext const& context);
        void emitConstantStep(machine::VectorConstant constant, VirtualRegister destination);

        /// What a sequence's instruction step is emitted with: the sequence's encoding, the instruction's
        /// operands, its context, and the constant each register slot holds.
        struct SequenceStepContext
        {
            VectorEncoding encoding;            ///< The sequence's encoding.
            std::span<ValueId const> operands;  ///< The instruction's operands.
            SequenceContext const& context;     ///< Its access, lane and fusion.
            SequenceConstants const& constants; ///< Each register slot's constant, where one is.
        };

        /// The instruction step @p step of a vector sequence (emitVectorSequence()): its form of its
        /// operands, a two-address one after a copy of its first source, its memory form where it reads a
        /// constant there (constantMemoryFormOf()), each register read by @p registerFor and each written by
        /// @p defined.
        template <typename RegisterFor, typename Defined>
        void emitSequenceStep(SequenceStep const& step,
                              SequenceStepContext const& sequence,
                              RegisterFor const& registerFor,
                              Defined const& defined)
        {
            auto const encoding = sequence.encoding;
            auto const& context = sequence.context;
            auto const operands = sequence.operands;
            auto const& constants = sequence.constants;
            auto options = EvexOptions { .mask = step.mask };
            auto const operandOf = [&](SequenceOperand const& operand) -> MachineOperand {
                if (SequenceDefinitions::isRegister(operand.slot))
                    return _writer.use(registerFor(operand.slot));
                return sequenceOperandOf(operand, context, operands, options);
            };
            auto const memory = constantMemoryFormOf(step, encoding, constants);
            // Step operand @p index: its constant's entry in the module's pool where the memory form reads
            // it.
            auto const sourceAt = [&](std::size_t index) -> MachineOperand {
                if (memory && memory->position == index)
                    return _machine.addVectorConstant(
                        *constants[std::to_underlying(step.operands[index].slot)]);
                return operandOf(step.operands[index]);
            };
            auto const registerForm = stepFormOf(step, encoding);
            Require(
                registerForm.has_value()); // isWellFormed(): every step's form has its VEX form, or is one
            auto const form = memory ? memory->form : *registerForm;
            auto const& encoded = encodingRow(*registerForm);
            auto stepOperands = std::array<MachineOperand, MaximumSequenceOperands> {};
            auto count = std::size_t { 0 };
            auto const sources = std::views::iota(std::size_t { 1 }, std::size_t { step.count });
            if (step.operands[0].slot == SequenceSlot::Mask1 || isStoreStep(step))
            {
                // k1 written (vcmpps k1): an Immediate, as every opmask operand is; or the access a store
                // writes, a memory operand the form reads.
                stepOperands[count++] = operandOf(step.operands[0]);
                for (auto const index: sources)
                    stepOperands[count++] = sourceAt(index);
            }
            else if (isTwoAddress(encoded))
            {
                // The destination is the first source, read and written: a copy of it first.
                auto const kind = encoded.slots.front().kind;
                auto const destination = defined(step.operands[0].slot, kind);
                auto const copy = [&] {
                    if (isGeneralKind(kind))
                        return Mnemonic::Mov64RR;
                    return encoding == VectorEncoding::Legacy ? Mnemonic::MovapsRR : Mnemonic::VmovapsRR;
                }();
                _writer.emit(copy, { _writer.def(destination), operandOf(step.operands[1]) });
                stepOperands[count++] = _writer.useDef(destination);
                for (auto const index: sources | std::views::drop(1))
                    stepOperands[count++] = sourceAt(index);
            }
            else
            {
                stepOperands[count++] =
                    _writer.def(defined(step.operands[0].slot, encoded.slots.front().kind));
                for (auto const index: sources)
                    stepOperands[count++] = sourceAt(index);
            }
            auto const written = std::span<MachineOperand const> { stepOperands.data(), count };
            if (options == EvexOptions {})
                _writer.emit(form, written);
            else
                _writer.emit(form, written, options);
        }

        /// The immediate the Count operand @p operand makes of the constant count @p count
        /// (countImmediateOf()).
        [[nodiscard]] MachineOperand countOperandOf(SequenceOperand const& operand,
                                                    ValueId count) const noexcept
        {
            auto const constant = constantOf(count);
            ISOLINE_PRECONDITION(constant.has_value()); // a sequence of a count is a RhsConst32 row's
            return immediate(static_cast<int64_t>(countImmediateOf(operand.value, *constant)));
        }

        /// The operand a sequence step's @p operand, no register slot, names: an immediate (a lane's, a
        /// count's of the second of @p operands, a fusion's, k1's), a broadcast constant of the function's
        /// pool (which @p options then asks of EVEX), or @p context's access.
        [[nodiscard]] MachineOperand sequenceOperandOf(SequenceOperand const& operand,
                                                       SequenceContext const& context,
                                                       std::span<ValueId const> operands,
                                                       EvexOptions& options)
        {
            switch (operand.slot)
            {
                case SequenceSlot::Lane:
                    return immediate(LaneImmediate::unpacked(operand.value).of(context.lane));
                case SequenceSlot::Count: return countOperandOf(operand, operands[1]);
                case SequenceSlot::Fused: return immediate(context.fused);
                case SequenceSlot::Mask1: return immediate(std::to_underlying(Opmask::K1));
                case SequenceSlot::Constant:
                    options.broadcast = EmbeddedBroadcast::Element;
                    return _machine.addConstant(static_cast<uint64_t>(operand.value));
                case SequenceSlot::Memory:
                    Require(context.access.has_value()); // a sequence of Mem is an access's
                    return *context.access;
                case SequenceSlot::Immediate:
                default: return immediate(operand.value);
            }
        }

        /// The v128.const each of @p operands is, by its operand slot (P5b D11): a sequence's constant, read
        /// from the module's pool where a step's memory form reads it. None for a fusion's (@p context's
        /// operands), which are its pattern's.
        [[nodiscard]] SequenceConstants operandConstantsOf(std::span<ValueId const> operands,
                                                           SequenceContext const& context) const noexcept
        {
            auto constants = SequenceConstants {};
            if (context.operands)
                return constants;
            for (auto const [position, value]: core::views::enumerate(
                     operands.first(std::min(operands.size(), SequenceOperandSlots.size()))))
                constants[std::to_underlying(SequenceOperandSlots[static_cast<std::size_t>(position)])] =
                    vectorConstantOf(value);
            return constants;
        }

        /// The V128 constant the Pool, ShiftMatrix or ShiftMask step @p step defines: a ShiftMatrix's or a
        /// ShiftMask's of the operation's constant count, the second of @p operands.
        [[nodiscard]] machine::VectorConstant constantOfStep(SequenceStep const& step,
                                                             std::span<ValueId const> operands) const
        {
            auto const count = [&] {
                auto const constant = constantOf(operands[1]);
                Require(constant.has_value()); // a sequence of a count is a RhsConst32 row's
                return *constant;
            };
            auto const quadword = [&]() -> std::optional<uint64_t> {
                switch (step.kind)
                {
                    case SequenceStepKind::ShiftMatrix:
                        return byteShiftMatrixOf(static_cast<ByteShift>(step.constant), count());
                    case SequenceStepKind::ShiftMask:
                        return shiftMaskOf(static_cast<ShiftMask>(step.constant), count());
                    default: return std::nullopt;
                }
            }();
            if (!quadword)
                return machine::VectorConstant { .low = step.constant, .high = step.high };
            return machine::VectorConstant { .low = *quadword, .high = *quadword };
        }
        void emitVectorChoice(SelectionRow const& row, uint32_t index);
        void emitShuffle(uint32_t index);
        void emitVectorStub(SelectionRow const& row, uint32_t index);
        void emitReturn(uint32_t index);

        intermediate::Function const& _function;
        machine::SelectionContext const& _context;
        machine::CpuFeatures _features;
        CallConventions _conventions;
        std::span<SelectionRow const> _table;
        SelectionStatistics& _statistics;
        std::pmr::memory_resource& _memory;
        machine::MachineFunction _machine;
        Writer _writer;
        /// The machine function's growth, polled ahead of each instruction's emission
        /// (MachineFunction::growAhead()).
        intermediate::InterruptionPoll _growth;
        std::pmr::vector<uint32_t> _definition;  ///< Per value, its defining instruction, or Unnumbered.
        std::pmr::vector<uint32_t> _uses;        ///< Per value, its operand uses.
        std::pmr::vector<uint32_t> _addressUses; ///< Per value, its uses read only as an address.
        std::pmr::vector<uint32_t>
            _guardedSlot; ///< Per value, its folded address in _guarded, or Unnumbered.
        std::pmr::vector<GuardedAddress> _guarded; ///< The folded addresses (defineAddress()).
        std::pmr::vector<uint8_t> _boundWidths;    ///< Per value, the widths index-clamped checks of it take.
        std::pmr::vector<uint32_t> _boundLessSlot; ///< Per value, its bound-less registers in _boundsLess.
        /// The bound-less registers bounds' definitions made, per width (makeBoundsLess()).
        std::pmr::vector<std::array<uint32_t, BoundLessWidths>> _boundsLess;
        std::pmr::vector<uint32_t> _foldedUses; ///< Per value, its uses read as immediates.
        std::pmr::vector<uint32_t> _registers;  ///< Per value, its virtual register, or Unnumbered.
        std::pmr::vector<RootValue> _roots;     ///< Per value, whether a safepoint's roots name it.
        std::pmr::vector<uint32_t> _rows;       ///< Per instruction, its row.
        std::pmr::vector<Coverage> _coverage;   ///< Per instruction, whether a later row emits it.
        std::pmr::vector<uint32_t> _position;   ///< Per instruction, its position in its block.
        std::pmr::vector<uint32_t> _blockOf;    ///< Per instruction, its block.
        /// Per FaultMode, per instruction, the last position before it a load of that mode may not pass; -1
        /// for none.
        std::array<std::pmr::vector<int64_t>, machine::FoldRuleTable.size()> _barrierBefore;
        std::pmr::vector<uint32_t> _blocks;       ///< Per IR block, its machine block, or Unnumbered.
        std::pmr::vector<uint32_t> _predecessors; ///< Per IR block, its incoming edges.
        std::pmr::vector<uint32_t>
            _leaderStamp; ///< Per IR block, the terminator edgeLeadersOf() last saw it in.
        std::pmr::vector<std::size_t> _leader;  ///< Per IR block, its first target's position there.
        std::pmr::vector<Type> _resultTypes;    ///< The function's results.
        std::pmr::vector<Type> _parameterTypes; ///< The function's parameters.
        /// How the function's frame is accounted for: charged, or only checked.
        intermediate::FrameAccounting _frameAccounting;
        std::optional<VirtualRegister> _resultArea {}; ///< The caller's result area, when it passes one.
        uint32_t _incomingBytes = 0; ///< The function's own stack-argument bytes, which its ret pops.
        /// Memory 0's view, loaded by the context load just emitted: the loads of one loadContext run (the
        /// IR's loadContext() emits memory 0's base and bound in a row) share it. Kept only from one
        /// LoadContext row to the next: any other row forgets it, a block's terminator among them, so that
        /// every reader is dominated by its load.
        std::optional<VirtualRegister> _memory0View {};
        /// Per IR value, the GC heap's registers its heapBase loaded (P20b): what the accesses of that base
        /// check their objects against. A heapBase's value dominates its uses, so its registers do too.
        std::pmr::vector<std::optional<HeapRegisters>> _heaps;
        /// One object a struct access of this block checked against a heapBase's bound (D12).
        struct CheckedAccess
        {
            ValueId base;          ///< The heapBase the object was checked under.
            ValueId object;        ///< The object's Ref.
            CheckedObject checked; ///< Its offset and the reach checked so far.
        };
        /// The objects this block and the blocks that dominate it checked, so that a later access of one
        /// under the same heapBase reuses its offset and checks only a further reach (P20b). A heapBase
        /// lives within one stretch between collection sites (the verifier's heap-address rule), so an
        /// object a collection may have moved is never found under it. Each block starts from its immediate
        /// dominator's list as that block's walk left it, so that every reuse is dominated by its check.
        std::pmr::vector<CheckedAccess> _checkedAccesses;
        uint32_t _entryInstruction = 0;            ///< The Entry pseudo-instruction.
        uint64_t _handled = 0;                     ///< The work done, every phase's (poll()).
        uint64_t _nextPoll = CancellationInterval; ///< The work at which poll() next asks.
    };

    void FunctionSelection::emitRow(SelectionRow const& row, uint32_t index)
    {
        // The emitters by group, each a switch of its own: values, then memory and tables, then the state the
        // runtime keeps, then control and calls.
        auto const kind = row.emitter.kind;
        if (kind != EmitterKind::LoadContext)
            _memory0View.reset();
        if (endsTrapCountdown(index))
            _writer.trapsStore(std::nullopt);
        if (kind == EmitterKind::Steps)
            emitStepRow(row, index);
        else if (kind >= EmitterKind::HeapBase && kind <= EmitterKind::ConvertView)
            emitAggregate(row, index);
        else if (kind <= EmitterKind::CanonicalizeNanVector)
            emitArithmetic(row, index);
        else if (kind <= EmitterKind::TableSize)
            emitMemory(row, index);
        else if (kind <= EmitterKind::StoreContext)
            emitState(row, index);
        else
            emitControl(row, index);
    }

    VirtualRegister FunctionSelection::checkedFieldObject(ValueId base, ValueId object, uint64_t reach)
    {
        return checkedObject(base, object, reach).offset;
    }

    CheckedObject& FunctionSelection::checkedObject(ValueId base, ValueId object, uint64_t reach)
    {
        auto const& heap = heapOf(base);
        auto const found = std::ranges::find_if(_checkedAccesses, [&](CheckedAccess const& access) {
            return access.base == base && access.object == object;
        });
        if (found == _checkedAccesses.end())
        {
            _checkedAccesses.push_back(
                CheckedAccess { .base = base,
                                .object = object,
                                .checked = checkObject(_writer, heap, registerOf(object), reach) });
            return _checkedAccesses.back().checked;
        }
        extendObjectReach(_writer, heap, found->checked, reach);
        return found->checked;
    }

    VirtualRegister FunctionSelection::elementObjectOffset(ValueId base,
                                                           ValueId array,
                                                           VirtualRegister reference)
    {
        auto const found = std::ranges::find_if(_checkedAccesses, [&](CheckedAccess const& access) {
            return access.base == base && access.object == array;
        });
        return found == _checkedAccesses.end() ? objectOffsetOf(_writer, reference) : found->checked.offset;
    }

    CheckedObject& FunctionSelection::checkedArray(ValueId base, ValueId array)
    {
        auto& checked = checkedObject(base, array, garbagecollection::ArrayHeaderBytes);
        std::ignore = checkedArrayLength(_writer, heapOf(base), checked);
        return checked;
    }

    HeapRegisters const& FunctionSelection::heapOf(ValueId base)
    {
        auto const position = static_cast<std::size_t>(std::to_underlying(base));
        Require(position < _heaps.size() && _heaps[position].has_value()); // the verifier's heap-address rule
        return *_heaps[position];
    }

    void FunctionSelection::emitStubbedAggregate(
        RuntimeStub stub, uint64_t opcode, uint64_t a, uint64_t b, uint32_t index)
    {
        // The operands cross the host scratch, one value per cell, as a throw's payload does: the stub roots
        // them while it runs, so that an allocation's collection rewrites them in place (D18).
        auto const operands = ownOperandsOf(index);
        if (!operands.empty())
        {
            auto const cells = hostScratchCells();
            for (auto const [cell, value]: core::views::enumerate(operands))
                transferCell(registerOf(value),
                             _function.typeOf(value),
                             cells,
                             static_cast<int64_t>(cell) * static_cast<int64_t>(sizeof(runtime::RawValue)),
                             CellTransfer::Store);
        }
        auto const words = std::array { materializeInteger(_writer, IntegerWidth::Bits64, opcode),
                                        materializeInteger(_writer, IntegerWidth::Bits64, a),
                                        materializeInteger(_writer, IntegerWidth::Bits64, b) };
        auto const value = callStub(_writer, _conventions, stub, words);
        if (_function.instruction(index).results.count != 0)
            define(index, value);
    }

    void FunctionSelection::emitAggregate(SelectionRow const& row, uint32_t index)
    {
        using binary::Opcode;
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const spectre = _context.config.spectre;
        switch (row.emitter.kind)
        {
            case EmitterKind::HeapBase: {
                auto const heap = loadHeap(_writer);
                auto const result = _function.operands(_function.instruction(index).results)[0];
                if (_heaps.empty())
                    _heaps.resize(_function.valueCount());
                _heaps[static_cast<std::size_t>(std::to_underlying(result))] = heap;
                define(index, heap.base);
            }
                return;
            case EmitterKind::LoadField:
            case EmitterKind::StoreField: {
                // [address + object's offset + offset]: a struct's field off heapBase, its object checked
                // here; an array's element off checkArrayIndex's address, which checked the element.
                auto const address = operands[0];
                auto const object = registerOf(operands[1]);
                auto const fieldOffset = immediates[0];
                auto const size = immediates[1];
                auto const definition = definitionOf(address);
                Require(definition.has_value());
                auto const& defining = _function.instruction(*definition);
                auto const isElement = defining.operation == Operation::CheckArrayIndex;
                // An element's array was checked by its checkArrayIndex, under that check's heapBase: its
                // offset is reused where this block holds it.
                auto const offset =
                    isElement
                        ? elementObjectOffset(_function.operands(defining.operands)[0], operands[1], object)
                        : checkedFieldObject(address, operands[1], fieldOffset + size);
                auto const access =
                    _writer.indexed(registerOf(address), offset, 1, static_cast<int64_t>(fieldOffset));
                if (row.emitter.kind == EmitterKind::StoreField)
                {
                    // A Ref field is its word, stored as an I64's.
                    auto const valueType = _function.typeOf(operands[2]);
                    auto const form = storeFormOf(valueType == Type::Ref ? Type::I64 : valueType,
                                                  static_cast<uint8_t>(size))
                                          .form;
                    _writer.emit(form, { access, _writer.use(registerOf(operands[2])) });
                    return;
                }
                auto const extension = static_cast<intermediate::Extension>(immediates[2]);
                auto const loaded = static_cast<Type>(immediates[3]);
                auto const result = _writer.create(loaded);
                auto form = Mnemonic::MovdquRM;
                if (loaded == Type::Ref)
                    form = Mnemonic::Mov64RM;
                else if (loaded != Type::V128)
                {
                    auto const found = std::ranges::find_if(LoadFormTable, [&](LoadForm const& candidate) {
                        return candidate.type == loaded && candidate.size == size
                               && (candidate.extension == extension || candidate.type == Type::F32
                                   || candidate.type == Type::F64);
                    });
                    Require(found != LoadFormTable.end());
                    form = found->form;
                }
                _writer.emit(form, { _writer.def(result), access });
                define(index, result);
                return;
            }
            case EmitterKind::ArrayLength:
                define(index, *checkedArray(operands[0], operands[1]).length);
                return;
            case EmitterKind::CheckArrayIndex:
                define(
                    index,
                    checkArrayIndex(_writer,
                                    ArrayIndexCheck { .heap = heapOf(operands[0]),
                                                      .array = &checkedArray(operands[0], operands[1]),
                                                      .index = registerOf(operands[2]),
                                                      .elementBytes = immediates[0],
                                                      .code = static_cast<runtime::TrapCode>(immediates[1]),
                                                      .spectre = spectre }));
                return;
            case EmitterKind::TestCast: {
                auto const heapType = static_cast<binary::AbstractHeapType>(immediates[0]);
                auto const nullable = static_cast<binary::Nullable>(immediates[2]);
                auto const reference = registerOf(operands[1]);
                if (heapType != binary::AbstractHeapType::Concrete)
                {
                    define(index, testKinds(_writer, reference, kindsAcceptedBy(heapType, nullable)));
                    return;
                }
                auto const typeIndex = static_cast<uint32_t>(immediates[1]);
                auto const& composite = _context.module.module().types.at(typeIndex).composite;
                auto const isFunction = std::holds_alternative<binary::FuncType>(composite);
                auto const identifiers = _writer.general();
                _writer.emit(Mnemonic::Mov64RM,
                             { _writer.def(identifiers),
                               at(Gpr::R14, layoutOf(InstanceContextField::TypeIds).offset) });
                auto const target = fieldOf(
                    identifiers, uint64_t { typeIndex } * sizeof(runtime::TypeId), IntegerWidth::Bits32);
                define(
                    index,
                    testDefinedCast(
                        _writer,
                        DefinedCast { .heap = heapOf(operands[0]),
                                      .reference = reference,
                                      .target = target,
                                      .depth = supertypeDepthOf(_context.module.module(), typeIndex),
                                      .referent = isFunction ? CastReferent::Function : CastReferent::Object,
                                      .nullable = nullable,
                                      .rows = isFunction ? dispatchRows() : VirtualRegister {},
                                      .spectre = spectre }));
                return;
            }
            case EmitterKind::AllocateObject: {
                auto const typeIndex = immediates[0];
                if (_function.instruction(index).operation == Operation::AllocateStruct)
                {
                    // struct.new_default takes no operands (Translator's AllocateStruct of none): the stub
                    // decodes none and fills the defaults. A struct of no fields is either alike.
                    auto const opcode =
                        ownOperandsOf(index).empty() ? Opcode::StructNewDefault : Opcode::StructNew;
                    emitStubbedAggregate(
                        RuntimeStub::AllocateObject, std::to_underlying(opcode), typeIndex, 0, index);
                    return;
                }
                auto const& source = ArraySourceOpcodeTable[immediates[1]];
                Require(std::to_underlying(source.source) == immediates[1]);
                auto const b = source.source == intermediate::ArraySource::Fixed ? ownOperandsOf(index).size()
                                                                                 : immediates[2];
                emitStubbedAggregate(
                    RuntimeStub::AllocateObject, std::to_underlying(source.opcode), typeIndex, b, index);
                return;
            }
            case EmitterKind::ReserveObject: {
                auto const typeIndex = static_cast<uint32_t>(immediates[0]);
                if (_function.instruction(index).operation == Operation::ReserveArray)
                {
                    // An array of a length the guest computes: its bytes an operand, its steps worked out.
                    define(index,
                           reserveArray(_writer,
                                        registerOf(ownOperandsOf(index)[0]),
                                        reservationOf(_context.module.module(), typeIndex, 0).kindBits));
                    return;
                }
                define(index,
                       reserveObject(_writer,
                                     reservationOf(_context.module.module(), typeIndex, immediates[1])));
                return;
            }
            case EmitterKind::BulkArray: {
                auto const& bulk = BulkArrayOpcodeTable[immediates[0]];
                Require(std::to_underlying(bulk.kind) == immediates[0]);
                emitStubbedAggregate(RuntimeStub::BulkArray,
                                     std::to_underlying(bulk.opcode),
                                     immediates[1],
                                     immediates[2],
                                     index);
            }
                return;
            case EmitterKind::CopyArrayInline: {
                // Each array checked once per block under this heapBase (checkedArray()), copied out of the
                // block's list, which the second check may grow.
                auto const elementBytes =
                    garbagecollection::layoutOf(_context.module.module().types.at(immediates[0]).composite)
                        .elementBytes;
                auto const destination = checkedArray(operands[0], operands[1]);
                auto const source = checkedArray(operands[0], operands[3]);
                auto const plan =
                    checkArrayCopy(_writer,
                                   ArrayCopyCheck { .heap = heapOf(operands[0]),
                                                    .destination = &destination,
                                                    .source = &source,
                                                    .destinationOffset = registerOf(operands[2]),
                                                    .sourceOffset = registerOf(operands[4]),
                                                    .count = registerOf(operands[5]),
                                                    .elementBytes = elementBytes });
                std::ignore = callStub(_writer,
                                       _conventions,
                                       RuntimeStub::CopyElements,
                                       std::array { plan.destination, plan.source, plan.bytes });
                define(index, plan.copied);
            }
                return;
            case EmitterKind::RefEq:
                define(index, referencesEqual(_writer, registerOf(operands[0]), registerOf(operands[1])));
                return;
            case EmitterKind::RefI31: define(index, boxI31(_writer, registerOf(operands[0]))); return;
            case EmitterKind::I31Get:
                define(index,
                       unboxI31(_writer,
                                registerOf(operands[0]),
                                static_cast<intermediate::Extension>(immediates[0])));
                return;
            case EmitterKind::ConvertView: {
                auto const top = static_cast<binary::AbstractHeapType>(immediates[0]);
                define(index,
                       convertView(_writer,
                                   registerOf(operands[0]),
                                   top,
                                   validate::HeapTable[static_cast<std::size_t>(top)].bottom));
            }
                return;
            default: Require(false); // uncovered(kind-of-another-group)
        }
    }

    void FunctionSelection::emitArithmetic(SelectionRow const& row, uint32_t index)
    {
        auto const& instruction = _function.instruction(index);
        auto const& emitter = row.emitter;
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const type = instruction.type;
        switch (row.emitter.kind)
        {
            case EmitterKind::Nothing: return;
            case EmitterKind::FloatConstant: define(index, floatConstant(type, immediates[0])); return;
            case EmitterKind::Binary: {
                auto const result = twoAddressCopyOf(operands[0]);
                _writer.emit(emitter.form, { _writer.useDef(result), _writer.use(registerOf(operands[1])) });
                define(index, result);
            }
                return;
            case EmitterKind::BinaryImmediate: {
                auto const result = twoAddressCopyOf(operands[0]);
                auto const value = immediateOperand(operands[1], type);
                _writer.emit(fitsByte(value) ? emitter.alternate : emitter.form,
                             { _writer.useDef(result), immediate(value) });
                define(index, result);
            }
                return;
            case EmitterKind::BinaryMemory: {
                auto const result = twoAddressCopyOf(operands[0]);
                _writer.emit(emitter.form, { _writer.useDef(result), foldedLoadAt(index, 1) });
                define(index, result);
            }
                return;
            case EmitterKind::AddImmediate: {
                auto const result = _writer.general();
                _writer.emit(leaOf(type),
                             { _writer.def(result),
                               _writer.at(registerOf(operands[0]), immediateOperand(operands[1], type)) });
                define(index, result);
            }
                return;
            case EmitterKind::AddOfAddImmediate: {
                // lea dst, [a + b + c]: the folded add's two registers and the constant, one hop.
                auto const folded = addOfAddOf(index);
                Require(folded.has_value()); // AddOfAddConst matched it
                auto const result = _writer.general();
                _writer.emit(leaOf(type),
                             { _writer.def(result),
                               _writer.indexed(registerOf(folded->base),
                                               registerOf(folded->index),
                                               1,
                                               immediateOperand(operands[1], type)) });
                define(index, result);
            }
                return;
            case EmitterKind::ScaledAdd: {
                // lea dst, [a + b × scale]: the folded shl's index scaled in the address, with no shl and no
                // copy.
                auto const scaled = scaledIndexOf(index);
                Require(scaled.has_value()); // ScaledIndexAdd matched it
                auto const other = operands[1 - scaled->position];
                auto const result = _writer.general();
                _writer.emit(
                    leaOf(type),
                    { _writer.def(result),
                      _writer.indexed(registerOf(other), registerOf(scaled->index), scaled->scale) });
                define(index, result);
            }
                return;
            case EmitterKind::AndNot: {
                // andn dst, x, y = ~x & y: the folded not's operand complemented, with no not and no copy.
                auto const folded = foldedNotOf(index);
                Require(folded.has_value()); // AndOfNot matched it
                auto const result = _writer.general();
                _writer.emit(emitter.form,
                             { _writer.def(result),
                               _writer.use(registerOf(folded->operand)),
                               _writer.use(registerOf(operands[1 - folded->position])) });
                define(index, result);
            }
                return;
            case EmitterKind::MultiplyImmediate: {
                auto const result = _writer.general();
                _writer.emit(emitter.form,
                             { _writer.def(result),
                               _writer.use(registerOf(operands[0])),
                               immediate(immediateOperand(operands[1], type)) });
                define(index, result);
            }
                return;
            case EmitterKind::Shift: {
                auto const result = twoAddressCopyOf(operands[0]);
                _writer.emit(emitter.form, { _writer.useDef(result), _writer.use(registerOf(operands[1])) });
                define(index, result);
            }
                return;
            case EmitterKind::ShiftImmediate: {
                auto const result = twoAddressCopyOf(operands[0]);
                auto const mask = type == Type::I32 ? 31 : 63;
                _writer.emit(
                    emitter.form,
                    { _writer.useDef(result), immediate(immediateOperand(operands[1], type) & mask) });
                define(index, result);
            }
                return;
            case EmitterKind::RotateImmediate: {
                // Three-address: the result is a register of its own, so a source that stays live is not
                // copied first. The form rotates right; a left rotate by k is a right one by width − k.
                auto const width = type == Type::I32 ? uint64_t { 32 } : uint64_t { 64 };
                auto const count = static_cast<uint64_t>(immediateOperand(operands[1], type)) & (width - 1);
                auto const right = static_cast<RotateDirection>(emitter.parameter) == RotateDirection::Left
                                       ? (width - count) & (width - 1)
                                       : count;
                auto const result = _writer.general();
                _writer.emit(emitter.form,
                             { _writer.def(result),
                               _writer.use(registerOf(operands[0])),
                               immediate(static_cast<int64_t>(right)) });
                define(index, result);
            }
                return;
            case EmitterKind::Compare:
                _writer.emit(emitter.form,
                             { _writer.use(registerOf(operands[0])), _writer.use(registerOf(operands[1])) });
                define(index, flagOf(emitter.condition));
                return;
            case EmitterKind::CompareImmediate: {
                auto const value = immediateOperand(operands[1], _function.typeOf(operands[0]));
                _writer.emit(fitsByte(value) ? emitter.alternate : emitter.form,
                             { _writer.use(registerOf(operands[0])), immediate(value) });
                define(index, flagOf(emitter.condition));
            }
                return;
            case EmitterKind::TestZero: {
                auto const reg = registerOf(operands[0]);
                _writer.emit(emitter.form, { _writer.use(reg), _writer.use(reg) });
                define(index, flagOf(emitter.condition));
            }
                return;
            case EmitterKind::FloatCompare: {
                auto const swapped = static_cast<OperandOrder>(emitter.parameter) == OperandOrder::Swapped;
                auto const first = registerOf(operands[swapped ? 1 : 0]);
                auto const second = registerOf(operands[swapped ? 0 : 1]);
                _writer.emit(emitter.form, { _writer.use(first), _writer.use(second) });
                define(index, flagOf(emitter.condition));
            }
                return;
            case EmitterKind::FloatEqual:
            case EmitterKind::FloatNotEqual: {
                // Equal: ZF set and PF clear; not equal: ZF clear or PF set (unordered).
                auto const isEqual = emitter.kind == EmitterKind::FloatEqual;
                _writer.emit(emitter.form,
                             { _writer.use(registerOf(operands[0])), _writer.use(registerOf(operands[1])) });
                auto const zero = flagOf(isEqual ? ConditionCode::Equal : ConditionCode::NotEqual);
                auto const parity = flagOf(isEqual ? ConditionCode::NoParity : ConditionCode::Parity);
                _writer.emit(isEqual ? Mnemonic::And32RR : Mnemonic::Or32RR,
                             { _writer.useDef(zero), _writer.use(parity) });
                define(index, zero);
            }
                return;
            case EmitterKind::Unary: {
                auto const result = _writer.create(type);
                _writer.emit(emitter.form, { _writer.def(result), _writer.use(registerOf(operands[0])) });
                define(index, result);
            }
                return;
            case EmitterKind::FloatBinary:
                define(index,
                       floatArithmetic(emitter.form, operands[0], _writer.use(registerOf(operands[1]))));
                return;
            case EmitterKind::FloatBinaryMemory:
                define(index, floatArithmetic(emitter.form, operands[0], foldedLoadAt(index, 1)));
                return;
            case EmitterKind::FloatBinaryConstant: {
                auto const [left, right] = row.pattern == Pattern::LhsFloatConst
                                               ? std::pair { operands[1], operands[0] }
                                               : std::pair { operands[0], operands[1] };
                auto const constant = floatConstantOf(right);
                Require(constant.has_value()); // its pattern matched it
                define(index, floatArithmetic(emitter.form, left, _machine.addConstant(*constant)));
            }
                return;
            case EmitterKind::Rounding:
                define(index,
                       nearestSse41(_writer,
                                    floatWidthOf(type),
                                    static_cast<RoundingMode>(emitter.parameter),
                                    registerOf(operands[0])));
                return;
            case EmitterKind::RoundingStub:
                define(index,
                       nearestBaseline(_writer,
                                       _conventions,
                                       floatWidthOf(type),
                                       static_cast<FloatRoundOperation>(emitter.parameter),
                                       registerOf(operands[0])));
                return;
            case EmitterKind::CarryChain:
            case EmitterKind::CarryChainImmediate: {
                auto const lhs =
                    RegisterPair { .low = registerOf(operands[0]), .high = registerOf(operands[1]) };
                auto const rhsLow = registerOf(operands[2]);
                // HighRhsConst8 matched the right high half a constant of an imm8: read as one, in no
                // register.
                auto const rhsHigh = emitter.kind == EmitterKind::CarryChainImmediate
                                         ? immediate(immediateOperand(operands[3], Type::I64))
                                         : _writer.use(registerOf(operands[3]));
                auto const halves =
                    carryChain(_writer, emitter.form, emitter.alternate, lhs, rhsLow, rhsHigh);
                defineAll(index, std::array { halves.low, halves.high });
            }
                return;
            case EmitterKind::WideProduct:
            case EmitterKind::WideProductInRegisters: {
                auto const lower =
                    emitter.kind == EmitterKind::WideProduct ? &wideProduct : &wideProductInRegisters;
                auto const halves =
                    lower(_writer, emitter.form, registerOf(operands[0]), registerOf(operands[1]));
                defineAll(index, std::array { halves.low, halves.high });
            }
                return;
            case EmitterKind::Sequence: emitSequence(static_cast<Sequence>(emitter.parameter), index); return;
            case EmitterKind::VectorSequence: {
                // A fusion row's sequence reads its pattern's operands and immediate (D23).
                auto context = SequenceContext {};
                if (isFusionPattern(row.pattern))
                {
                    auto const fusion = fusionOf(row.pattern, index);
                    Require(fusion.has_value()); // the pattern matched it
                    context.operands = fusion->operands;
                    context.fused = fusion->immediate;
                }
                emitVectorSequence(
                    static_cast<VectorSequence>(emitter.parameter), emitter.encoding, index, context);
            }
                return;
            case EmitterKind::CanonicalizeNanVector:
                emitVectorSequence(static_cast<Type>(immediates[0]) == Type::F32
                                       ? VectorSequence::CanonicalizeNanSingles
                                       : VectorSequence::CanonicalizeNanDoubles,
                                   emitter.encoding,
                                   index);
                return;
            default: Require(false); // uncovered(kind-of-another-group)
        }
    }

    void FunctionSelection::emitMemory(SelectionRow const& row, uint32_t index)
    {
        auto const& instruction = _function.instruction(index);
        auto const& emitter = row.emitter;
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const type = instruction.type;
        auto const spectre = _context.config.spectre;
        switch (row.emitter.kind)
        {
            case EmitterKind::Select:
            case EmitterKind::CompareSelect: {
                if (type == Type::V128)
                {
                    define(index, vectorSelect(emitter.kind, operands));
                    return;
                }
                // select(a, b, c) is c ? a : b: b's bits, replaced by a's on the condition.
                auto const isFloat = machine::registerClassOf(type) == RegisterClass::Float;
                auto const bitsOf = [&](ValueId value) {
                    if (!isFloat)
                        return copyOf(value, Type::I64);
                    auto const bits = _writer.general();
                    _writer.emit(Mnemonic::MovqRX, { _writer.def(bits), _writer.use(registerOf(value)) });
                    return bits;
                };
                auto const result = bitsOf(operands[1]);
                auto const chosen = bitsOf(operands[0]);
                auto condition = ConditionCode::NotEqual;
                if (emitter.kind == EmitterKind::CompareSelect)
                {
                    auto const compare = definitionOf(operands[2]);
                    Require(compare.has_value());
                    condition = compareFolded(*compare);
                }
                else
                {
                    auto const reg = registerOf(operands[2]);
                    _writer.emit(Mnemonic::Test32RR, { _writer.use(reg), _writer.use(reg) });
                }
                _writer.emit(Mnemonic::Cmovcc64RR,
                             { conditionOperand(condition), _writer.useDef(result), _writer.use(chosen) });
                if (isFloat)
                {
                    auto const value = _writer.vector();
                    _writer.emit(Mnemonic::MovqXR, { _writer.def(value), _writer.use(result) });
                    define(index, value);
                }
                else
                    define(index, result);
                return;
            }
            case EmitterKind::VectorConstant: {
                // Zero, all ones or a pool entry, by the pseudo-instruction's expansion (P5b Decision D11).
                auto const result = _writer.wide();
                _writer.emit(Pseudo::LoadVectorConstant,
                             { _writer.def(result),
                               immediate(static_cast<int64_t>(immediates[0])),
                               immediate(static_cast<int64_t>(immediates[1])) });
                define(index, result);
            }
                return;
            case EmitterKind::VectorChoice: emitVectorChoice(row, index); return;
            case EmitterKind::Shuffle: emitShuffle(index); return;
            case EmitterKind::SwizzleStub:
            case EmitterKind::FusedMultiplyAddStub: emitVectorStub(row, index); return;
            case EmitterKind::CheckMemory: {
                if (_function.typeOf(operands[0]) == Type::I32)
                {
                    emitStepRow(StepRowId::CheckMemory32, index);
                    return;
                }
                auto const check = MemoryCheck {
                    .index = registerOf(operands[0]),
                    .base = registerOf(operands[1]),
                    .bound = registerOf(operands[2]),
                    .offset = immediates[1],
                    .size = immediates[2],
                    // None where the check needs no select (checkMemoryContained), as on arm64;
                    // x86-64's stores never tear, so translation emits none for it today.
                    .spectre = intermediate::needsNoSelect(*intermediate::guardRowOf(instruction.operation))
                                   ? SpectreGuard::Disabled
                                   : spectre,
                    .clamp = intermediate::memoryClampOf(
                        immediates[1], immediates[2], memoryMinimumOf(immediates[0])),
                    .limit = boundLessOf(operands[2], immediates[2])
                };
                defineAddress(index, checkMemory64(_writer, check));
            }
                return;
            case EmitterKind::GuardAddress:
                // An index-clamped address stays within the bytes its check covered however far guardAddress
                // moves it (guardCovers()), so it moves on with no select: the delta is a displacement.
                if (auto const address = guardedAddressOf(operands[0]))
                    defineAddress(index, movedOn(*address, immediates[0]));
                else
                    define(index, guardAddress(_writer, registerOf(operands[0]), immediates[0], spectre));
                return;
            case EmitterKind::InBoundsAddress:
                define(index, inBoundsAddress(_writer, registerOf(operands[0]), immediates[1]));
                return;
            case EmitterKind::ClampAddress: {
                // The dominating guard's selected index (the verifier holds it to one of this memory and
                // index), which an index guard always folds into its accesses.
                auto const dominating = guardedAddressOf(operands[intermediate::DominatingGuardOperand]);
                Require(dominating.has_value());
                defineAddress(index, clampAddress32(*dominating, registerOf(operands[1]), immediates[1]));
            }
                return;
            case EmitterKind::UnguardedAddress: {
                // Guard pages serve 32-bit memories only (runtime::boundsStrategyFor(); the verifier).
                Require(_function.typeOf(operands[0]) == Type::I32);
                auto const check = MemoryCheck { .index = registerOf(operands[0]),
                                                 .base = registerOf(operands[1]),
                                                 .bound = operands.size() > 2 ? registerOf(operands[2])
                                                                              : machine::VirtualRegister {},
                                                 .offset = immediates[1],
                                                 .size = immediates[2],
                                                 .spectre = spectre };
                defineAddress(index, unguardedAddress32(_writer, check));
            }
                return;
            case EmitterKind::Load: {
                auto const size = static_cast<uint8_t>(immediates[1]);
                auto const extension = static_cast<intermediate::Extension>(immediates[2]);
                auto const loaded = static_cast<Type>(immediates[3]);
                auto const form = std::ranges::find_if(LoadFormTable, [&](LoadForm const& candidate) {
                    return candidate.type == loaded && candidate.size == size
                           && (candidate.extension == extension || candidate.type == Type::F32
                               || candidate.type == Type::F64);
                });
                Require(form != LoadFormTable.end());
                auto const result = _writer.create(loaded);
                _writer.emit(form->form, { _writer.def(result), accessAt(operands[0], immediates[0]) });
                define(index, result);
            }
                return;
            case EmitterKind::Store: {
                auto const& form =
                    storeFormOf(_function.typeOf(operands[1]), static_cast<uint8_t>(immediates[1]));
                _writer.emit(form.form,
                             { accessAt(operands[0], immediates[0]), _writer.use(registerOf(operands[1])) });
            }
                return;
            case EmitterKind::StoreImmediate: {
                auto const& form =
                    storeFormOf(_function.typeOf(operands[1]), static_cast<uint8_t>(immediates[1]));
                auto const value = storedImmediateOf(form, *constantOf(operands[1]));
                Require(value.has_value()); // StoredConst matched it
                _writer.emit(form.immediateForm, { accessAt(operands[0], immediates[0]), immediate(*value) });
            }
                return;
            case EmitterKind::CheckAlignment:
                checkAlignment(_writer, registerOf(operands[0]), immediates[1], immediates[2]);
                return;
            case EmitterKind::AtomicStore:
                atomicStore(
                    _writer, accessAt(operands[0], immediates[0]), registerOf(operands[1]), immediates[1]);
                return;
            case EmitterKind::AtomicReadModifyWrite:
                define(index,
                       atomicReadModifyWrite(_writer,
                                             accessAt(operands[0], immediates[0]),
                                             registerOf(operands[1]),
                                             static_cast<binary::AtomicOperation>(immediates[2]),
                                             immediates[1]));
                return;
            case EmitterKind::AtomicUnusedReadModifyWrite:
                readModifyWriteInMemory(_writer,
                                        accessAt(operands[0], immediates[0]),
                                        registerOf(operands[1]),
                                        static_cast<binary::AtomicOperation>(immediates[2]),
                                        immediates[1],
                                        Locking::Locked);
                return;
            case EmitterKind::AtomicUnusedReadModifyWriteImmediate: {
                auto const operand = inMemoryImmediateOf(*constantOf(operands[1]), immediates[1]);
                Require(operand.has_value()); // UnusedResultConst matched it
                readModifyWriteInMemoryImmediate(_writer,
                                                 accessAt(operands[0], immediates[0]),
                                                 *operand,
                                                 static_cast<binary::AtomicOperation>(immediates[2]),
                                                 immediates[1],
                                                 Locking::Locked);
            }
                return;
            case EmitterKind::StoredReadModifyWrite:
            case EmitterKind::StoredReadModifyWriteImmediate: {
                auto const stored = storedReadModifyWriteOf(index);
                Require(stored.has_value()); // StoredReadModifyWrite matched it
                auto const access = accessAt(operands[0], immediates[0]);
                if (emitter.kind == EmitterKind::StoredReadModifyWrite)
                    readModifyWriteInMemory(_writer,
                                            access,
                                            registerOf(stored->operand),
                                            stored->readModifyWrite,
                                            immediates[1],
                                            Locking::Plain);
                else
                {
                    auto const operand = inMemoryImmediateOf(*constantOf(stored->operand), immediates[1]);
                    Require(operand.has_value()); // StoredReadModifyWriteConst matched it
                    readModifyWriteInMemoryImmediate(
                        _writer, access, *operand, stored->readModifyWrite, immediates[1], Locking::Plain);
                }
            }
                return;
            case EmitterKind::AtomicCompareExchange:
                define(index,
                       atomicCompareExchange(_writer,
                                             accessAt(operands[0], immediates[0]),
                                             registerOf(operands[1]),
                                             registerOf(operands[2]),
                                             immediates[1]));
                return;
            case EmitterKind::Fence: _writer.emit(emitter.form, {}); return;
            case EmitterKind::MemoryBase:
            case EmitterKind::MemoryBound: {
                auto const view = memoryViewOf(immediates[0]);
                auto const field =
                    emitter.kind == EmitterKind::MemoryBase ? MemoryViewField::Base : MemoryViewField::Bytes;
                define(index, fieldOf(view, layoutOf(field).offset, IntegerWidth::Bits64));
            }
                return;
            case EmitterKind::CheckTable: {
                auto const check = TableCheck { .index = registerOf(operands[0]),
                                                .indexType = _function.typeOf(operands[0]),
                                                .view = tableViewOf(immediates[0]),
                                                .code = static_cast<runtime::TrapCode>(immediates[1]),
                                                .spectre = spectre };
                define(index, checkTable(_writer, check));
            }
                return;
            case EmitterKind::LoadTableElement:
            case EmitterKind::StoreTableElement: {
                auto const offsets = RefSlotOffsets { .word = static_cast<int64_t>(immediates[1]),
                                                      .row = static_cast<int64_t>(immediates[2]) };
                if (emitter.kind == EmitterKind::LoadTableElement)
                    define(index, loadRef(_writer, registerOf(operands[0]), offsets));
                else
                    storeRef(_writer,
                             RefStore { .pointer = registerOf(operands[0]),
                                        .word = registerOf(operands[1]),
                                        .rows = dispatchRows(),
                                        .offsets = offsets,
                                        .spectre = _context.config.spectre });
            }
                return;
            case EmitterKind::TableSize:
                define(index,
                       fieldOf(tableViewOf(immediates[0]),
                               layoutOf(TableViewField::Size).offset,
                               IntegerWidth::Bits64));
                return;
            default: Require(false); // uncovered(kind-of-another-group)
        }
    }

    void FunctionSelection::emitState(SelectionRow const& row, uint32_t index)
    {
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const spectre = _context.config.spectre;
        switch (row.emitter.kind)
        {
            case EmitterKind::LoadTableRow:
                // The subject zero-extended: an I32's register may hold anything above bit 31.
                define(index,
                       loadTableRow(_writer,
                                    TableRowLoad { .slot = registerOf(operands[0]),
                                                   .index = _function.typeOf(operands[1]) == Type::I32
                                                                ? copyOf(operands[1], Type::I32)
                                                                : registerOf(operands[1]),
                                                   .rowOffset = static_cast<int64_t>(immediates[1]),
                                                   .code = static_cast<runtime::TrapCode>(immediates[2]) }));
                return;
            case EmitterKind::CheckFunctionReference:
                define(index,
                       checkFunctionReference(
                           _writer,
                           FunctionReferenceCheck {
                               .reference = registerOf(operands[0]),
                               .rows = dispatchRows(),
                               .code = static_cast<runtime::TrapCode>(immediates[0]),
                               .spectre = spectre,
                               .nullness = static_cast<intermediate::Nullness>(immediates[1]) }));
                return;
            case EmitterKind::LoadDispatchType:
                define(index,
                       fieldOf(registerOf(operands[0]),
                               layoutOf(FunctionDispatchField::TypeId).offset,
                               IntegerWidth::Bits32));
                return;
            case EmitterKind::TypeId: {
                auto const identifiers = _writer.general();
                _writer.emit(Mnemonic::Mov64RM,
                             { _writer.def(identifiers),
                               at(Gpr::R14, layoutOf(InstanceContextField::TypeIds).offset) });
                define(index,
                       fieldOf(identifiers, immediates[0] * sizeof(runtime::TypeId), IntegerWidth::Bits32));
            }
                return;
            case EmitterKind::RefNull:
                define(index,
                       materializeInteger(_writer,
                                          IntegerWidth::Bits64,
                                          uint64_t { std::to_underlying(runtime::RefKind::Null) }
                                              | (immediates[0] << intermediate::RefWordHeapKindShift)));
                return;
            case EmitterKind::RefFunc: {
                auto const functions = _writer.general();
                _writer.emit(Mnemonic::Mov64RM,
                             { _writer.def(functions),
                               at(Gpr::R14, layoutOf(InstanceContextField::Functions).offset) });
                auto const word =
                    fieldOf(functions, immediates[0] * sizeof(runtime::FuncAddr), IntegerWidth::Bits32);
                _writer.emit(Mnemonic::Shl64RI8,
                             { _writer.useDef(word), immediate(intermediate::RefWordAddressShift) });
                auto const kind = uint64_t { std::to_underlying(runtime::RefKind::Func) }
                                  | (uint64_t { std::to_underlying(binary::AbstractHeapType::Func) }
                                     << intermediate::RefWordHeapKindShift);
                _writer.emit(Mnemonic::Or64RI,
                             { _writer.useDef(word), immediate(static_cast<int64_t>(kind)) });
                define(index, word);
            }
                return;
            case EmitterKind::RefIsNull: {
                auto const reference = registerOf(operands[0]);
                static_assert(std::to_underlying(runtime::RefKind::Null) == 0, "a null Ref's kind byte is 0");
                _writer.emit(Mnemonic::Test8RR, { _writer.use(reference), _writer.use(reference) });
                define(index, flagOf(ConditionCode::Equal));
            }
                return;
            case EmitterKind::LoadGlobal:
            case EmitterKind::StoreGlobal: {
                // A global's RawValue cell: a value at its own width in word 0, a Ref in both words.
                auto const cell = globalCellOf(immediates[0]);
                auto const isLoad = row.emitter.kind == EmitterKind::LoadGlobal;
                auto const valueType =
                    isLoad ? static_cast<Type>(immediates[1]) : _function.typeOf(operands[0]);
                auto const value = isLoad ? _writer.create(valueType) : registerOf(operands[0]);
                if (valueType == Type::Ref)
                {
                    auto const first = _writer.general();
                    auto const second = _writer.general();
                    auto const reg = [&](RefRegister which, OperandRole role) {
                        auto name = which == RefRegister::First ? first : second;
                        if (which == RefRegister::Word)
                            name = value;
                        return MachineOperand { machine::RegisterOperand { .name = _machine.name(name),
                                                                           .role = role } };
                    };
                    auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> list) {
                        _writer.emit(mnemonic, list);
                    };
                    if (isLoad)
                        refWordFromCell(emit, reg, _writer.at(cell), _writer.at(cell, 8));
                    else
                        refWordToCell(emit, reg, _writer.at(cell), _writer.at(cell, 8));
                }
                else if (isLoad)
                    _writer.emit(valueFormOf(valueType).load, { _writer.def(value), _writer.at(cell) });
                else
                    _writer.emit(valueFormOf(valueType).store, { _writer.at(cell), _writer.use(value) });
                if (isLoad)
                    define(index, value);
            }
                return;
            case EmitterKind::LoadContext: {
                switch (static_cast<intermediate::ContextValue>(immediates[0]))
                {
                    case intermediate::ContextValue::StepCountdown: {
                        auto const steps = _writer.general();
                        _writer.emit(Mnemonic::Mov64RM,
                                     { _writer.def(steps),
                                       at(Gpr::R15, layoutOf(ExecutionStateField::StepsLeft).offset) });
                        define(index, steps);
                    }
                    break;
                    case intermediate::ContextValue::Memory0Base:
                    case intermediate::ContextValue::Memory0Bound: {
                        // The view's address is the instance's for good: the runtime rewrites what the view
                        // holds when the memory grows, not where it is.
                        if (!_memory0View)
                        {
                            _memory0View = _writer.general();
                            _writer.emit(Mnemonic::Mov64RM,
                                         { _writer.def(*_memory0View),
                                           at(Gpr::R14, layoutOf(InstanceContextField::Memory0).offset) });
                        }
                        auto const view = *_memory0View;
                        auto const field = static_cast<intermediate::ContextValue>(immediates[0])
                                                   == intermediate::ContextValue::Memory0Base
                                               ? MemoryViewField::Base
                                               : MemoryViewField::Bytes;
                        define(index, fieldOf(view, layoutOf(field).offset, IntegerWidth::Bits64));
                    }
                    break;
                }
            }
                return;
            case EmitterKind::TrapCountdown: _writer.trapsStore(registerOf(operands[0])); return;
            case EmitterKind::CountdownPastEntry: {
                // sub borrows only from a countdown of 0, which cmovb then puts back.
                auto const result = copyOf(operands[0], Type::I64);
                _writer.emit(Mnemonic::Sub64RI8, { _writer.useDef(result), immediate(1) });
                _writer.emit(Mnemonic::Cmovcc64RR,
                             { conditionOperand(ConditionCode::Below),
                               _writer.useDef(result),
                               _writer.use(registerOf(operands[0])) });
                define(index, result);
                return;
            }
            case EmitterKind::InterruptFlagAddress: {
                auto const flag = _writer.general();
                _writer.emit(
                    Mnemonic::Mov64RM,
                    { _writer.def(flag), at(Gpr::R15, layoutOf(ExecutionStateField::InterruptFlag).offset) });
                define(index, flag);
            }
                return;
            case EmitterKind::StoreContext:
                Require(static_cast<intermediate::ContextValue>(immediates[0])
                        == intermediate::ContextValue::StepCountdown);
                _writer.emit(Mnemonic::Mov64MR,
                             { at(Gpr::R15, layoutOf(ExecutionStateField::StepsLeft).offset),
                               _writer.use(registerOf(operands[0])) });
                return;
            default: Require(false); // uncovered(kind-of-another-group)
        }
    }

    void FunctionSelection::emitControl(SelectionRow const& row, uint32_t index)
    {
        auto const& instruction = _function.instruction(index);
        auto const& emitter = row.emitter;
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const spectre = _context.config.spectre;
        switch (row.emitter.kind)
        {
            case EmitterKind::Poll:
            case EmitterKind::PollCountdown:
            case EmitterKind::PollStored: {
                auto pollOperands = std::pmr::vector<MachineOperand> { &_memory };
                auto steps = std::optional<VirtualRegister> {};
                if (emitter.kind != EmitterKind::PollStored)
                {
                    steps = copyOf(operands[0], Type::I64);
                    pollOperands.push_back(_writer.useDef(*steps));
                    if (emitter.kind == EmitterKind::Poll)
                        pollOperands.push_back(_writer.use(registerOf(operands[1])));
                }
                pollOperands.push_back(immediate(static_cast<int64_t>(immediates[0])));
                // Its slow path keeps what the host call would clobber (pollSlowPath()): a loop's values
                // stay in their registers across the poll.
                pollOperands.emplace_back(
                    machine::ClobberOperand { .convention = machine::Convention::Safepoint });
                auto const poll = _writer.append(pollPseudoOf(emitter.kind), pollOperands);
                _machine.addCallSite(poll, stubOutgoingBytes(_conventions.host, 1, _memory));
                if (steps)
                    define(index, *steps);
            }
                return;
            case EmitterKind::EnterFrame:
                chargeFrame(_writer, immediates[0]);
                // Its leaveFrame gives nothing back (LeaveCheckedFrame): the charge's traps alone were asked
                // for.
                if (_frameAccounting == intermediate::FrameAccounting::CheckedOnly)
                    releaseFrame(_writer, immediates[0]);
                return;
            case EmitterKind::LeaveFrame: releaseFrame(_writer, immediates[0]); return;
            case EmitterKind::Call: {
                Require(immediates[0] >= _context.importedFunctions);
                auto const codeIndex = static_cast<uint32_t>(immediates[0] - _context.importedFunctions);
                // Unknown (no per-function table) is MayDiffer: the call reloads.
                auto const onReturn = codeIndex < _context.contextOnReturn.size()
                                          ? _context.contextOnReturn[codeIndex]
                                          : machine::ContextOnReturn::MayDiffer;
                defineAll(index,
                          callDirect(_writer,
                                     _conventions,
                                     DirectCallee { .codeIndex = codeIndex, .onReturn = onReturn },
                                     callArguments(index, 0),
                                     resultTypesOf(index)));
            }
                return;
            case EmitterKind::CallIndirect:
                // loadTableRow's or checkFunctionReference's row (GuardedUseTable).
                Require(definitionOf(operands[0]).has_value());
                defineAll(index,
                          callIndirect(_writer,
                                       _conventions,
                                       registerOf(operands[0]),
                                       callArguments(index, 1),
                                       resultTypesOf(index)));
                return;
            case EmitterKind::CallImport:
                defineAll(index,
                          callImport(_writer,
                                     _conventions,
                                     static_cast<uint32_t>(immediates[0]),
                                     callArguments(index, 0),
                                     resultTypesOf(index)));
                return;
            case EmitterKind::TailCall: {
                auto const function = static_cast<uint32_t>(immediates[0]);
                auto const frame =
                    TailFrame { .incomingBytes = _incomingBytes, .resultPointer = _resultArea };
                if (function < _context.importedFunctions)
                {
                    tailCallImport(
                        _writer, _conventions, function, frame, callArguments(index, 0), _resultTypes);
                    recordDiscardedSite();
                    return;
                }
                // A call of the function itself jumps to its entry through r11: a jmp rel32 inside its own
                // range would not read as an epilogue (P5b Decision D7).
                auto const codeIndex = function - _context.importedFunctions;
                tailCallDirect(_writer,
                               _conventions,
                               codeIndex,
                               codeIndex == _context.codeIndex ? TailJump::Register : TailJump::Relative,
                               frame,
                               callArguments(index, 0),
                               _resultTypes);
                return;
            }
            case EmitterKind::TailCallIndirect:
                // loadTableRow's or checkFunctionReference's row (GuardedUseTable).
                Require(definitionOf(operands[0]).has_value());
                tailCallIndirect(_writer,
                                 _conventions,
                                 registerOf(operands[0]),
                                 TailFrame { .incomingBytes = _incomingBytes, .resultPointer = _resultArea },
                                 callArguments(index, 1),
                                 _resultTypes);
                recordDiscardedSite();
                return;
            case EmitterKind::CopyMemory: copyMemory(operands, Pseudo::CopyMemory); return;
            case EmitterKind::SharedCopyMemory: copyMemory(operands, Pseudo::SharedCopyMemory); return;
            case EmitterKind::FillMemory: fillMemory(operands, Pseudo::FillMemory); return;
            case EmitterKind::SharedFillMemory: fillMemory(operands, Pseudo::SharedFillMemory); return;
            case EmitterKind::CallStub: {
                auto stubOperands = std::pmr::vector<VirtualRegister> { &_memory };
                for (auto const value: ownOperandsOf(index))
                {
                    // Every operand is one 64-bit word: an I32 constant index is zero-extended.
                    auto const reg = registerOf(value);
                    stubOperands.push_back(_function.typeOf(value) == Type::I32 ? copyOf(value, Type::I32)
                                                                                : reg);
                }
                auto const value =
                    callStub(_writer, _conventions, static_cast<RuntimeStub>(immediates[0]), stubOperands);
                if (instruction.results.count != 0)
                    define(index, value);
            }
                return;
            case EmitterKind::TrapIf:
            case EmitterKind::CompareTrapIf: {
                // A folded comparison sets the flags its condition is; any other condition is tested for
                // non-zero.
                auto const trapsOn = [&] {
                    if (emitter.kind == EmitterKind::CompareTrapIf)
                    {
                        auto const compare = definitionOf(operands[0]);
                        Require(compare.has_value());
                        return compareFolded(*compare);
                    }
                    auto const condition = registerOf(operands[0]);
                    _writer.emit(Mnemonic::Test32RR, { _writer.use(condition), _writer.use(condition) });
                    return ConditionCode::NotEqual;
                }();
                _writer.emitTrap(
                    Pseudo::TrapIf,
                    { conditionOperand(trapsOn), immediate(static_cast<int64_t>(immediates[0])) });
            }
                return;
            case EmitterKind::Jump: {
                auto const labels = edgesOf(index);
                _writer.emit(Mnemonic::Jmp, { machine::LabelOperand { .block = labels[0] } });
            }
                return;
            case EmitterKind::Branch: {
                auto const condition = registerOf(operands[0]);
                auto const labels = edgesOf(index);
                _writer.emit(Pseudo::Branch,
                             { _writer.use(condition),
                               machine::LabelOperand { .block = labels[0] },
                               machine::LabelOperand { .block = labels[1] } });
            }
                return;
            case EmitterKind::CompareBranch: {
                auto const compare = definitionOf(operands[0]);
                Require(compare.has_value());
                auto const folded = foldedComparisonOf(*compare);
                auto const labels = edgesOf(index);
                _writer.emit(folded.operands == RegisterClass::Float ? Pseudo::FloatCompareBranch
                                                                     : Pseudo::CompareBranch,
                             { immediate(std::to_underlying(folded.form)),
                               conditionOperand(folded.condition),
                               folded.left,
                               folded.right,
                               machine::LabelOperand { .block = labels[0] },
                               machine::LabelOperand { .block = labels[1] } });
            }
                return;
            case EmitterKind::Switch: {
                auto const indexReg = registerOf(operands[0]);
                auto const labels = edgesOf(index);
                auto switchOperands = std::pmr::vector<MachineOperand> { &_memory };
                switchOperands.push_back(_writer.use(indexReg));
                switchOperands.push_back(_writer.early(_writer.general()));
                switchOperands.push_back(_writer.early(_writer.general()));
                auto const count = static_cast<uint64_t>(labels.size() - 1);
                switchOperands.push_back(immediate(static_cast<int64_t>(count)));
                auto const guard = [&] {
                    if (upperBoundOf(operands[0]) <= count)
                        return SwitchGuard::Bounded;
                    return spectre == SpectreGuard::Enabled ? SwitchGuard::Clamp : SwitchGuard::Branch;
                }();
                switchOperands.push_back(immediate(std::to_underlying(guard)));
                for (auto const label: labels)
                    switchOperands.emplace_back(machine::LabelOperand { .block = label });
                _writer.emit(Pseudo::Switch, switchOperands);
            }
                return;
            case EmitterKind::Return: emitReturn(index); return;
            case EmitterKind::EntryPoll: _machine.operands(_entryInstruction)[0] = immediate(1); return;
            case EmitterKind::EntryCharge: {
                auto entry = _machine.operands(_entryInstruction);
                entry[1] = immediate(std::to_underlying(
                    _frameAccounting == intermediate::FrameAccounting::Charged ? EntryFrame::Charge
                                                                               : EntryFrame::Check));
                entry[2] = immediate(static_cast<int64_t>(immediates[0]));
            }
                return;
            case EmitterKind::Trap:
                _machine.setEdges(_writer.block(), {});
                _writer.emitTrap(Pseudo::Trap, { immediate(static_cast<int64_t>(immediates[0])) });
                return;
            case EmitterKind::CaughtValue: emitCaughtValue(index); return;
            case EmitterKind::Throw:
            case EmitterKind::ThrowReference: emitThrow(emitter.kind, index); return;
            default: Require(false); // uncovered(kind-of-another-group)
        }
    }
    void FunctionSelection::emitSequence(Sequence sequence, uint32_t index)
    {
        auto const& instruction = _function.instruction(index);
        auto const operands = operandsOf(index);
        auto const type = instruction.type;
        auto const a = registerOf(operands[0]);
        auto const second = [&] {
            return registerOf(operands[1]);
        };
        auto const result = [&]() -> VirtualRegister {
            switch (sequence)
            {
                case Sequence::FloatMin: return floatMin(_writer, floatWidthOf(type), a, second());
                case Sequence::FloatMax: return floatMax(_writer, floatWidthOf(type), a, second());
                case Sequence::FloatAbs:
                    return floatSign(_writer, floatWidthOf(type), SignOperation::Abs, a, std::nullopt);
                case Sequence::FloatNeg:
                    return floatSign(_writer, floatWidthOf(type), SignOperation::Neg, a, std::nullopt);
                case Sequence::FloatCopysign:
                    return floatSign(_writer, floatWidthOf(type), SignOperation::Copysign, a, second());
                case Sequence::TruncateChecked:
                case Sequence::TruncateSaturating: {
                    auto const row = truncationOf(instruction.operation);
                    Require(row.has_value());
                    return sequence == Sequence::TruncateChecked ? truncateChecked(_writer, *row, a)
                                                                 : truncateSaturating(_writer, *row, a);
                }
                case Sequence::ConvertU32: return convertU32(_writer, floatWidthOf(type), a);
                case Sequence::ConvertU64:
                    return type == Type::F32 ? convertU64ToF32(_writer, a) : convertU64ToF64(_writer, a);
                case Sequence::PopcntBaseline: return popcntBaseline(_writer, integerWidthOf(type), a);
                case Sequence::ClzBaseline: return clzBaseline(_writer, integerWidthOf(type), a);
                case Sequence::CtzBaseline: return ctzBaseline(_writer, integerWidthOf(type), a);
                case Sequence::DivSigned: return divSigned(_writer, integerWidthOf(type), a, second());
                case Sequence::RemSigned: return remSigned(_writer, integerWidthOf(type), a, second());
                case Sequence::DivUnsigned:
                    return divideUnsigned(
                        _writer, integerWidthOf(type), DivisionResult::Quotient, a, second());
                case Sequence::RemUnsigned:
                    return divideUnsigned(
                        _writer, integerWidthOf(type), DivisionResult::Remainder, a, second());
                case Sequence::DivUnsignedConst:
                case Sequence::RemUnsignedConst: {
                    Require(type == Type::I32); // only I32 rows name these sequences
                    auto const plan =
                        machine::unsignedDivision32(static_cast<uint32_t>(*constantOf(operands[1])));
                    Require(plan.has_value()); // RhsNonZeroConst matched a nonzero divisor
                    return divideUnsignedByConstant(_writer,
                                                    *plan,
                                                    sequence == Sequence::DivUnsignedConst
                                                        ? DivisionResult::Quotient
                                                        : DivisionResult::Remainder,
                                                    a);
                }
                case Sequence::CanonicalizeNan: return canonicalizeNan(_writer, floatWidthOf(type), a);
            }
            Require(false);
            return a; // uncovered(sequence-without-case)
        }();
        define(index, result);
    }

    void FunctionSelection::emitReturn(uint32_t index)
    {
        auto const values = operandsOf(index);
        auto types = std::pmr::vector<Type> { &_memory };
        for (auto const value: values)
            types.push_back(_function.typeOf(value));
        auto const assignment = machine::assignResults(_conventions.internal, types, _memory);
        // The Return pseudo-instruction reads the internal result registers by position: rax, rdx, xmm0,
        // xmm1.
        auto operands =
            std::array { immediate(0), immediate(0), immediate(0), immediate(0), immediate(_incomingBytes) };
        auto const positionOf = [&](PhysicalRegister reg) -> std::size_t {
            auto const& row = _conventions.internal;
            for (auto const [position, candidate]: core::views::enumerate(row.integerResults))
                if (candidate == reg)
                    return static_cast<std::size_t>(position);
            for (auto const [position, candidate]: core::views::enumerate(row.floatResults))
                if (candidate == reg)
                    return 2 + static_cast<std::size_t>(position);
            Require(false); // a result register is one of the row's
            return 0;       // uncovered(result-register-of-another-row)
        };
        for (auto const [position, location]: core::views::enumerate(assignment.locations))
        {
            auto const value = registerOf(values[static_cast<std::size_t>(position)]);
            if (auto const* reg = std::get_if<PhysicalRegister>(&location))
            {
                operands[positionOf(*reg)] = _writer.use(value);
                continue;
            }
            Require(_resultArea.has_value()); // the caller passed its area
            auto const offset = static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes);
            // A stack result takes its slot whole: a word, or a V128's 16 bytes.
            auto const form =
                slotMoveOf(slotClassOf(_machine.width(value), _machine.registerClass(value))).store;
            _writer.emit(form, { _writer.at(*_resultArea, offset), _writer.use(value) });
        }
        // The internal convention splits its results (SplitAcrossRegisters): no pointer to them comes back.
        Require(assignment.area != machine::ResultArea::HiddenPointer);
        _machine.setEdges(_writer.block(), {});
        _writer.emit(Pseudo::Return, operands);
    }

    /// The vector sequence @p row of the instruction at @p index, in @p encoding (VectorSequences.hpp):
    /// each step's form of its operands, the result and each temporary a register of its own, created as a
    /// step first names it: a temporary vector V128-wide, a General temporary a word, the result of the
    /// instruction's type. A two-address form (a legacy one, a General one, or a VEX or EVEX row's whose
    /// destination is read) copies its first source into its destination first (movaps, or mov of a General
    /// register); a VEX one names all three. A pool constant (P5b D11) is the module pool's: the memory
    /// operand of each step whose form has a memory form reading it from ModRM.rm (memoryFormOf()), and
    /// loaded by Pseudo::LoadVectorConstant only where another step reads it in a register. The access (Mem)
    /// is @p context's, and a lane() immediate is made of its lane; a store step names the access first and
    /// defines nothing; a step of General registers alone is emitted as it is in every encoding. A Count
    /// operand is the immediate of the operation's constant second operand, which a RhsConst32 row folds,
    /// masked and offset (countImmediateOf()); a ShiftMatrix step the pool constant of byteShiftMatrixOf() by
    /// that constant, a ShiftMask step that of shiftMaskOf(). In Evex
    /// (D23), k1 is the Immediate 1, a broadcast constant a slot of the function's pool, and a step's
    /// instance asks its write mask and the broadcast of EVEX.
    void FunctionSelection::emitVectorSequence(VectorSequenceRow const& row,
                                               VectorEncoding encoding,
                                               uint32_t index,
                                               SequenceContext const& context)
    {
        auto const operands = operandsOf(index);
        auto created = std::array<std::optional<VirtualRegister>, SequenceRegisterSlots> {};
        // Operand @p position: the instruction's, or a fusion's (SequenceContext::operands).
        auto const operandAt = [&](std::size_t position) {
            return context.operands ? (*context.operands)[position] : operands[position];
        };
        // The register of a slot read: an operand's own, or the one its definition created.
        auto const registerFor = [&](SequenceSlot slot) {
            switch (slot)
            {
                case SequenceSlot::Operand0: return registerOf(operandAt(0));
                case SequenceSlot::Operand1: return registerOf(operandAt(1));
                case SequenceSlot::Operand2: return registerOf(operandAt(2));
                default: break;
            }
            auto const& reg = created[std::to_underlying(slot)];
            Require(reg.has_value()); // isWellFormed(): a slot is defined before it is read
            return *reg;
        };
        // The register a step defining @p slot writes, of the kind @p kind its form writes.
        auto const defined = [&](SequenceSlot slot, OperandKind kind) {
            auto& reg = created[std::to_underlying(slot)];
            Require(!reg.has_value()); // isWellFormed(): each slot is defined once
            if (slot == SequenceSlot::Result)
            {
                auto const type = _function.instruction(index).type;
                // The result's class is its instruction's type's, which the form's written kind must be.
                Require((kind == OperandKind::Vector)
                        == (machine::registerClassOf(type) == RegisterClass::Float));
                reg = type == Type::V128 ? _writer.wide() : _writer.create(type);
            }
            else
                reg = isGeneralKind(kind) ? _writer.general() : _writer.wide();
            return *reg;
        };
        auto const steps = std::span { row.steps.data(), row.count };
        auto constants = operandConstantsOf(operands, context);
        for (auto const& step: steps)
        {
            if (step.kind != SequenceStepKind::Instruction)
            {
                auto const slot = step.operands[0].slot;
                auto const constant = constantOfStep(step, operands);
                constants[std::to_underlying(slot)] = constant;
                if (!isOnlyMemoryRead(steps, slot, encoding))
                    emitConstantStep(constant, defined(slot, OperandKind::Vector));
                continue;
            }
            emitSequenceStep(
                step,
                SequenceStepContext {
                    .encoding = encoding, .operands = operands, .context = context, .constants = constants },
                registerFor,
                defined);
        }
        if (created[std::to_underlying(SequenceSlot::Result)])
            define(index, *created[std::to_underlying(SequenceSlot::Result)]);
    }

    /// The constant @p constant of a vector sequence's Pool or ShiftMatrix step, loaded into @p destination
    /// (Pseudo::LoadVectorConstant): an idiom's, or its entry's in the module's pool.
    void FunctionSelection::emitConstantStep(machine::VectorConstant constant, VirtualRegister destination)
    {
        _writer.emit(Pseudo::LoadVectorConstant,
                     { _writer.def(destination),
                       immediate(static_cast<int64_t>(constant.low)),
                       immediate(static_cast<int64_t>(constant.high)) });
    }

    /// The instruction at @p index of a VectorChoices.def operation at @p row's tier: VectorChoiceTable's row
    /// of its shape and lane at that tier or below, its sequence in the function's encoding, the access its
    /// address and memory make (accessAt(): a fault site where its guard relies on the guard pages) for a
    /// load's or a lane's load and store.
    void FunctionSelection::emitVectorChoice(SelectionRow const& row, uint32_t index)
    {
        auto const& instruction = _function.instruction(index);
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const scalar = operands.size() > 1 ? _function.typeOf(operands[1]) : Type::V128;
        auto const shape = vectorShapeOf(instruction.operation, immediates, scalar);
        auto const lane = vectorLaneOf(instruction.operation, immediates);
        auto const* choice = vectorChoiceOf(
            instruction.operation, shape, lane, static_cast<VectorTier>(row.emitter.parameter));
        Require(choice != nullptr); // isVectorChoiceTableComplete(): every shape has an SSE2 row
        auto context = SequenceContext { .lane = lane };
        if (instruction.operation != Operation::ExtractLane
            && instruction.operation != Operation::ReplaceLane)
            context.access = accessAt(operands[0], immediates[0]);
        emitVectorSequence(choice->sequence, vectorEncodingFor(_features), index, context);
    }
    /// i8x16.shuffle at @p index (EmitterKind::Shuffle): ShufflePatternTable's cheapest row the target's
    /// features run, in the function's encoding: its sequence (shuffleSequenceOf()), or SSE2's fallback
    /// (shuffleWords()).
    void FunctionSelection::emitShuffle(uint32_t index)
    {
        // Index the lanes by their own extent, not the immediates': GCC's release optimizer cannot bound
        // the immediates' count and reports the store as a stringop-overflow (-Werror=stringop-overflow=).
        auto const immediates = immediatesOf(index);
        Require(immediates.size()
                == std::tuple_size_v<ShuffleLanes>); // i8x16.shuffle has sixteen lane immediates
        auto lanes = ShuffleLanes {};
        for (auto const position: std::views::iota(std::size_t { 0 }, lanes.size()))
            lanes[position] = static_cast<uint8_t>(immediates[position]);
        auto const encoding = vectorEncodingFor(_features);
        auto const match = selectShuffle(lanes, _features);
        if (auto const sequence = shuffleSequenceOf(lanes, match))
        {
            Require(isWellFormed(*sequence));
            emitVectorSequence(*sequence, encoding, index, {});
            return;
        }
        auto const operands = operandsOf(index);
        define(index,
               shuffleWords(_writer, encoding, lanes, { registerOf(operands[0]), registerOf(operands[1]) }));
    }

    /// A vector operation through a stub per 64-bit half (EmitterKind::FusedMultiplyAddStub, SwizzleStub):
    /// fusedMultiplyAddStub() of the row's operation, or swizzleStub().
    void FunctionSelection::emitVectorStub(SelectionRow const& row, uint32_t index)
    {
        auto const operands = operandsOf(index);
        auto const encoding = vectorEncodingFor(_features);
        if (row.emitter.kind == EmitterKind::FusedMultiplyAddStub)
        {
            define(index,
                   fusedMultiplyAddStub(
                       _writer,
                       _conventions,
                       encoding,
                       static_cast<FusedMultiplyAddOperation>(row.emitter.parameter),
                       { registerOf(operands[0]), registerOf(operands[1]), registerOf(operands[2]) }));
            return;
        }
        define(
            index,
            swizzleStub(_writer, _conventions, encoding, registerOf(operands[0]), registerOf(operands[1])));
    }
} // namespace

std::expected<machine::MachineFunction, CompileError> Selector::select(
    intermediate::Function const& function, machine::SelectionContext const& context)
{
    return FunctionSelection { function, context, _features, _conventions, _table, _statistics }.run();
}

} // namespace isoline::compiler::x86_64
