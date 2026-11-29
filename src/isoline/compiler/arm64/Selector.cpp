// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Selector.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler::arm64
{

using intermediate::BlockId;
using intermediate::Operation;
using intermediate::Type;
using intermediate::ValueId;
using machine::MachineOperand;
using machine::PhysicalRegister;
using machine::RegisterClass;
using machine::VirtualRegister;

namespace
{
    /// How many instructions selection handles between polls of its cancellation.
    constexpr auto CancellationInterval = uint32_t { 65'536 };

    /// Whether every value fmov's 8-bit immediate stands for is a float as well as a double: ±(16 … 31) / 16
    /// × 2^(−3 … 4) needs 5 significant bits and a small exponent, so a float constant's
    /// encodeFloatImmediate() of its value widened is exact at 32 bits too.
    constexpr bool EveryFloatImmediateIsAFloat = [] {
        for (auto const encoded: std::views::iota(0, 256))
        {
            auto const value = decodeFloatImmediate(static_cast<uint8_t>(encoded));
            if (static_cast<double>(static_cast<float>(value)) != value)
                return false;
        }
        return true;
    }();
    static_assert(EveryFloatImmediateIsAFloat, "every fmov immediate must be a float exactly");

    /// The operand width of an integer type: W for I32, X for every other (I64, Ref, Pointer).
    [[nodiscard]] constexpr OperandWidth widthOf(Type type) noexcept
    {
        return type == Type::I32 ? OperandWidth::W32 : OperandWidth::X64;
    }

    /// The IR type of a function result's value type (V128 is refused before compilation).
    [[nodiscard]] Type typeOf(binary::ValueType const& type) noexcept
    {
        switch (type.kind)
        {
            case binary::ValueKind::I32: return Type::I32;
            case binary::ValueKind::I64: return Type::I64;
            case binary::ValueKind::F32: return Type::F32;
            case binary::ValueKind::F64: return Type::F64;
            case binary::ValueKind::Ref: return Type::Ref;
            case binary::ValueKind::V128: break; // uncovered(v128-refused-before)
        }
        core::unreachable(); // uncovered(v128-refused-before)
    } // uncovered(v128-refused-before)

    /// An immediate operand of @p value.
    [[nodiscard]] MachineOperand immediate(int64_t value) noexcept
    {
        return machine::Immediate { .value = value };
    }

    /// The condition operand of @p condition.
    [[nodiscard]] MachineOperand conditionOperand(ConditionCode condition) noexcept
    {
        return immediate(std::to_underlying(condition));
    }

    /// A label operand of @p block.
    [[nodiscard]] MachineOperand labelOf(machine::BlockId block) noexcept
    {
        return machine::LabelOperand { .block = block };
    }

    /// The zero register, read or written (a comparison's discarded result).
    [[nodiscard]] MachineOperand zeroRegister(machine::OperandRole role) noexcept
    {
        return machine::RegisterOperand { .name = machine::RegisterName::of(physical(GeneralRegister::Zero)),
                                          .role = role };
    }

    /// The forms of a branch on whether a register is zero, by its width.
    struct ZeroTestForms
    {
        OperandWidth width; ///< The width; equal to the row's index.
        Mnemonic ifZero;    ///< cbz.
        Mnemonic ifNonZero; ///< cbnz.
    };

    constexpr auto ZeroTestFormTable = std::to_array<ZeroTestForms>({
        { .width = OperandWidth::W32, .ifZero = Mnemonic::CbzW, .ifNonZero = Mnemonic::CbnzW },
        { .width = OperandWidth::X64, .ifZero = Mnemonic::CbzX, .ifNonZero = Mnemonic::CbnzX },
    });

    static_assert(std::to_underlying(ZeroTestFormTable[0].width) == 0
                      && std::to_underlying(ZeroTestFormTable[1].width) == 1,
                  "ZeroTestFormTable must hold one row per OperandWidth, at the index of its enumerator");

    /// The conditional select of a value of @p type.
    struct SelectForm
    {
        Type type;     ///< The type; equal to the row's index.
        Mnemonic form; ///< csel or fcsel.
    };

    constexpr auto SelectFormTable = std::to_array<SelectForm>({
        { .type = Type::I32, .form = Mnemonic::CselW },
        { .type = Type::I64, .form = Mnemonic::CselX },
        { .type = Type::F32, .form = Mnemonic::FcselS },
        { .type = Type::F64, .form = Mnemonic::FcselD },
        { .type = Type::Ref, .form = Mnemonic::CselX },
        { .type = Type::Pointer, .form = Mnemonic::CselX },
    });

    static_assert(
        [] {
            if (SelectFormTable.size() != static_cast<std::size_t>(intermediate::LastType) + 1)
                return false;
            for (auto const index: std::views::iota(std::size_t { 0 }, SelectFormTable.size()))
                if (static_cast<std::size_t>(SelectFormTable[index].type) != index)
                    return false;
            return true;
        }(),
        "SelectFormTable must hold one row per Type, at the index of its enumerator");

    /// A shift a shifted-register operand folds: its operation, and the shift its field encodes (the same
    /// numbers in add's and sub's ArithmeticShiftType as in a logical instruction's ShiftType).
    struct FoldableShift
    {
        Operation operation; ///< The shift.
        uint8_t shiftType;   ///< lsl 0, lsr 1, asr 2.
    };

    constexpr auto FoldableShiftTable = std::to_array<FoldableShift>({
        { .operation = Operation::I32Shl, .shiftType = 0 },
        { .operation = Operation::I32ShrS, .shiftType = 2 },
        { .operation = Operation::I32ShrU, .shiftType = 1 },
        { .operation = Operation::I64Shl, .shiftType = 0 },
        { .operation = Operation::I64ShrS, .shiftType = 2 },
        { .operation = Operation::I64ShrU, .shiftType = 1 },
    });

    /// The shift @p operation is, when a shifted-register operand folds it.
    [[nodiscard]] constexpr std::optional<FoldableShift> foldableShiftOf(Operation operation) noexcept
    {
        for (auto const& row: FoldableShiftTable)
            if (row.operation == operation)
                return row;
        return std::nullopt;
    }

    /// Which operands of a MultiplyAccumulate root its mul may be.
    enum class MultiplySide : uint8_t
    {
        Second, ///< The second only: sub(c, mul(a, b)) is msub, sub(mul(a, b), c) none.
        Either, ///< Either: add commutes.
    };

    /// A root a MultiplyAccumulate row folds a mul into: the mul's operation, and where it may stand.
    struct MultiplyAccumulateRoot
    {
        Operation root;     ///< The add or sub.
        Operation multiply; ///< The mul of its type.
        MultiplySide side;  ///< Where the mul may stand.
    };

    constexpr auto MultiplyAccumulateTable = std::to_array<MultiplyAccumulateRoot>({
        { .root = Operation::I32Add, .multiply = Operation::I32Mul, .side = MultiplySide::Either },
        { .root = Operation::I32Sub, .multiply = Operation::I32Mul, .side = MultiplySide::Second },
        { .root = Operation::I64Add, .multiply = Operation::I64Mul, .side = MultiplySide::Either },
        { .root = Operation::I64Sub, .multiply = Operation::I64Mul, .side = MultiplySide::Second },
    });

    /// What a branch on an integer comparison with zero tests.
    enum class ZeroTest : uint8_t
    {
        IsZero,    ///< Branches when the operand is zero: eq, eqz.
        IsNonZero, ///< Branches when it is not: ne.
    };

    /// A comparison a branch tests with cbz, cbnz, tbz or tbnz: eqz, or eq and ne with a constant 0.
    struct ZeroTestRow
    {
        Operation operation;      ///< The comparison.
        ZeroTest test;            ///< What it tests.
        uint8_t operandCount = 1; ///< 1 for eqz; 2 for eq and ne, whose second is the constant 0.
    };

    constexpr auto ZeroTestTable = std::to_array<ZeroTestRow>({
        { .operation = Operation::I32Eqz, .test = ZeroTest::IsZero, .operandCount = 1 },
        { .operation = Operation::I32Eq, .test = ZeroTest::IsZero, .operandCount = 2 },
        { .operation = Operation::I32Ne, .test = ZeroTest::IsNonZero, .operandCount = 2 },
        { .operation = Operation::I64Eqz, .test = ZeroTest::IsZero, .operandCount = 1 },
        { .operation = Operation::I64Eq, .test = ZeroTest::IsZero, .operandCount = 2 },
        { .operation = Operation::I64Ne, .test = ZeroTest::IsNonZero, .operandCount = 2 },
    });

    /// The ands a bit test folds: a single-bit mask of the value.
    constexpr auto BitTestAnds = std::to_array<Operation>({ Operation::I32And, Operation::I64And });

    /// Whether an instruction is emitted by its own row or by a later instruction's.
    enum class Coverage : uint8_t
    {
        Emitted, ///< Selected by its own row.
        Folded,  ///< Folded into a later instruction's row: emitted by it.
    };

    /// The most instructions, and the most constants read as immediates, one row folds.
    constexpr auto MaximumFolded = std::size_t { 2 };

    /// What a pattern folds into its root: the instructions emitted by its row, the constants it reads as
    /// immediates, and the row a folded comparison sets the flags by.
    struct Match
    {
        std::array<std::optional<uint32_t>, MaximumFolded> folded {};    ///< Emitted by this row.
        std::array<std::optional<ValueId>, MaximumFolded> immediates {}; ///< Read as immediates.
        std::optional<uint32_t>
            compareRow {}; ///< folded[0]'s row, when it is a comparison whose flags it sets.
    };

    /// A single-bit test a BitTestIntoBranch row branches on.
    struct BitTest
    {
        ValueId tested {};                ///< The value whose bit is tested.
        uint8_t bit = 0;                  ///< The bit.
        ZeroTest test = ZeroTest::IsZero; ///< Whether the branch is taken when the bit is clear (tbz) or set.
        Match match {};                   ///< What it folds.
    };

    /// Appends instructions to one block of a machine function.
    class Writer
    {
      public:
        Writer(machine::MachineFunction& function, machine::BlockId block) noexcept:
            _function { &function }, _block { block }
        {
        }

        [[nodiscard]] machine::BlockId block() const noexcept { return _block; }

        void moveTo(machine::BlockId block) noexcept { _block = block; }

        [[nodiscard]] VirtualRegister create(RegisterClass registerClass) const
        {
            return _function->createVirtualRegister(registerClass);
        }

        [[nodiscard]] MachineOperand use(VirtualRegister reg) const
        {
            return machine::RegisterOperand { .name = _function->name(reg),
                                              .role = machine::OperandRole::Use };
        }

        [[nodiscard]] MachineOperand def(VirtualRegister reg) const
        {
            return machine::RegisterOperand { .name = _function->name(reg),
                                              .role = machine::OperandRole::Def };
        }

        void emit(Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) const
        {
            std::ignore = _function->append(
                _block, opcodeOf(mnemonic), std::span { operands.begin(), operands.size() });
        }

        void emit(Pseudo pseudo, std::initializer_list<MachineOperand> operands) const
        {
            std::ignore =
                _function->append(_block, opcodeOf(pseudo), std::span { operands.begin(), operands.size() });
        }

      private:
        machine::MachineFunction* _function;
        machine::BlockId _block;
    };

    /// One function's selection.
    class FunctionSelection
    {
      public:
        FunctionSelection(intermediate::Function const& function,
                          machine::SelectionContext const& context,
                          machine::CpuFeatures features,
                          machine::ConventionRow const& internal,
                          std::span<SelectionRow const> table,
                          RowRanges const& ranges,
                          SelectionStatistics& statistics):
            _function { function },
            _context { context },
            _features { features },
            _internal { internal },
            _table { table },
            _ranges { ranges },
            _statistics { statistics },
            _memory { context.memory },
            _machine { context.memory },
            _writer { _machine, machine::BlockId { 0 } },
            _definition(function.valueCount(), intermediate::Unnumbered, &_memory),
            _uses(function.valueCount(), 0, &_memory),
            _foldedUses(function.valueCount(), 0, &_memory),
            _registers(function.valueCount(), intermediate::Unnumbered, &_memory),
            _rows(function.instructionCount(), intermediate::Unnumbered, &_memory),
            _coverage(function.instructionCount(), Coverage::Emitted, &_memory),
            _position(function.instructionCount(), 0, &_memory),
            _blockOf(function.instructionCount(), 0, &_memory),
            _blocks(function.blockCount(), intermediate::Unnumbered, &_memory),
            _predecessors(function.blockCount(), 0, &_memory),
            _resultTypes { &_memory }
        {
        }

        std::expected<machine::MachineFunction, CompileError> run()
        {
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
            for (auto const& result: module.types[module.functions[_context.codeIndex]].results)
                _resultTypes.push_back(typeOf(result));
        }

        [[nodiscard]] static std::unexpected<CompileError> unsupported()
        {
            return std::unexpected { CompileError { .code = CompileErrorCode::UnsupportedTarget } };
        }

        /// Every phase's poll, one count across them: every CancellationInterval instructions handled.
        [[nodiscard]] std::expected<void, CompileError> poll()
        {
            if (++_handled % CancellationInterval == 0
                && _context.cancellation.state() == CancellationState::Cancelled)
                return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
            return {};
        }

        /// Every value's definition and use count, every instruction's block and position, and every block's
        /// incoming edges; UnsupportedTarget for an operation PendingOperationTable still holds.
        [[nodiscard]] std::expected<void, CompileError> countUses()
        {
            // The entry block is also entered from the machine function's own entry, which passes the
            // arguments.
            if (_function.blockCount() != 0)
                _predecessors[0] = 1;
            for (auto const block: std::views::iota(uint32_t { 0 }, _function.blockCount()))
            {
                for (auto const [position, index]:
                     core::views::enumerate(_function.block(BlockId { block }).instructions))
                {
                    if (auto polled = poll(); !polled)
                        return polled;
                    auto const& instruction = _function.instruction(index);
                    auto const& range = _ranges[static_cast<std::size_t>(instruction.operation)];
                    if (range.begin == range.end)
                        return unsupported();
                    _position[index] = static_cast<uint32_t>(position);
                    _blockOf[index] = block;
                    for (auto const value: _function.operands(instruction.operands))
                        ++_uses[std::to_underlying(value)];
                    for (auto const result: _function.operands(instruction.results))
                        _definition[std::to_underlying(result)] = index;
                    if (intermediate::isTerminator(instruction.operation))
                        _function.forEachTarget(instruction, [&](intermediate::BranchTarget const& target) {
                            ++_predecessors[std::to_underlying(target.block)];
                        });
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

        /// The constant @p value is, if an integer constant defines it: its bits, zero above an I32's.
        [[nodiscard]] std::optional<uint64_t> constantOf(ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition)
                return std::nullopt;
            auto const& instruction = _function.instruction(*definition);
            if (instruction.operation != Operation::I32Const && instruction.operation != Operation::I64Const)
                return std::nullopt;
            return _function.immediates(instruction.immediates)[0] & maskOf(widthOf(instruction.type));
        }

        /// The constant @p value is, as a signed value of its type's width (an I32 sign-extended).
        [[nodiscard]] std::optional<int64_t> signedConstantOf(ValueId value) const noexcept
        {
            auto const constant = constantOf(value);
            if (!constant)
                return std::nullopt;
            if (_function.typeOf(value) == Type::I32)
                return static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(*constant)));
            return static_cast<int64_t>(*constant);
        }

        /// The instruction defining @p value, when it may fold into @p user: of one use, earlier in the
        /// block, and of one of @p operations. Every operation a fold moves is Pure: it moves to its user
        /// unchanged.
        [[nodiscard]] std::optional<uint32_t> foldable(uint32_t user,
                                                       ValueId value,
                                                       std::span<Operation const> operations) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition || _uses[std::to_underlying(value)] != 1
                || _blockOf[*definition] != _blockOf[user] || _position[*definition] >= _position[user])
                return std::nullopt;
            auto const operation = _function.instruction(*definition).operation;
            if (std::ranges::find(operations, operation) == operations.end())
                return std::nullopt;
            return definition;
        }

        /// The instruction defining @p value, when it may fold into @p user as a comparison of @p kind: an
        /// integer comparison, or a float one.
        [[nodiscard]] std::optional<uint32_t> foldableCompare(
            uint32_t user, ValueId value, std::span<EmitterKind const> kinds) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition)
                return std::nullopt;
            auto const operation = _function.instruction(*definition).operation;
            auto const& range = _ranges[static_cast<std::size_t>(operation)];
            if (std::ranges::find(kinds, _table[range.end - 1].emitter.kind) == kinds.end())
                return std::nullopt;
            return foldable(user, value, std::array { operation });
        }

        /// The zero test @p value is, when a branch at @p user may fold it: its row, and what it folds.
        [[nodiscard]] std::optional<std::pair<ZeroTestRow, Match>> zeroTestOf(uint32_t user,
                                                                              ValueId value) const noexcept
        {
            for (auto const& row: ZeroTestTable)
            {
                auto const compare = foldable(user, value, std::array { row.operation });
                if (!compare)
                    continue;
                auto match = Match { .folded = { compare } };
                if (row.operandCount == 2)
                {
                    auto const zero = operandsOf(*compare)[1];
                    if (constantOf(zero) != uint64_t { 0 })
                        return std::nullopt;
                    match.immediates[0] = zero;
                }
                return std::pair { row, match };
            }
            return std::nullopt;
        }

        /// The single-bit and defining @p value, when @p user may fold it: the value, its bit and its mask.
        [[nodiscard]] std::optional<BitTest> singleBitAndOf(uint32_t user, ValueId value) const noexcept
        {
            auto const mask = foldable(user, value, BitTestAnds);
            if (!mask)
                return std::nullopt;
            auto const operands = operandsOf(*mask);
            auto const bits = constantOf(operands[1]);
            if (!bits || !std::has_single_bit(*bits))
                return std::nullopt;
            return BitTest { .tested = operands[0],
                             .bit = static_cast<uint8_t>(std::countr_zero(*bits)),
                             .test = ZeroTest::IsNonZero,
                             .match = Match { .folded = { mask }, .immediates = { operands[1] } } };
        }

        /// The single-bit test a branch at @p user on @p condition is: the and itself, or its zero test.
        [[nodiscard]] std::optional<BitTest> bitTestOf(uint32_t user, ValueId condition) const noexcept
        {
            if (auto direct = singleBitAndOf(user, condition))
                return direct;
            auto const zeroTest = zeroTestOf(user, condition);
            if (!zeroTest)
                return std::nullopt;
            auto const& [row, match] = *zeroTest;
            auto const compare = *match.folded[0];
            auto bitTest = singleBitAndOf(compare, operandsOf(compare)[0]);
            if (!bitTest)
                return std::nullopt;
            bitTest->test = row.test;
            bitTest->match.folded[1] = compare;
            bitTest->match.immediates[1] = match.immediates[0];
            return bitTest;
        }

        /// Whether @p pattern matches the instruction at @p index, and what it folds.
        [[nodiscard]] std::optional<Match> matches(Pattern pattern, uint32_t index) const
        {
            auto const& instruction = _function.instruction(index);
            auto const operands = _function.operands(instruction.operands);
            auto const width = widthOf(instruction.type);
            switch (pattern)
            {
                case Pattern::Any: return Match {};
                case Pattern::RhsArithmeticImmediate: {
                    auto const constant = signedConstantOf(operands[1]);
                    if (!constant || !encodeArithmeticImmediate(*constant))
                        return std::nullopt;
                    return Match { .immediates = { operands[1] } };
                }
                case Pattern::RhsLogicalImmediate: {
                    auto const constant = constantOf(operands[1]);
                    if (!constant || !encodeLogicalImmediate(*constant, width))
                        return std::nullopt;
                    return Match { .immediates = { operands[1] } };
                }
                case Pattern::RhsShiftImmediate:
                    if (!constantOf(operands[1]))
                        return std::nullopt;
                    return Match { .immediates = { operands[1] } };
                case Pattern::RhsShiftedRegister: {
                    auto const definition = definitionOf(operands[1]);
                    if (!definition)
                        return std::nullopt;
                    auto const shift = foldableShiftOf(_function.instruction(*definition).operation);
                    if (!shift || !foldable(index, operands[1], std::array { shift->operation }))
                        return std::nullopt;
                    auto const amount = operandsOf(*definition)[1];
                    if (!constantOf(amount))
                        return std::nullopt;
                    return Match { .folded = { definition }, .immediates = { amount } };
                }
                case Pattern::MultiplyAccumulate: {
                    for (auto const& root: MultiplyAccumulateTable)
                    {
                        if (root.root != instruction.operation)
                            continue;
                        auto const multiply = std::array { root.multiply };
                        if (auto const second = foldable(index, operands[1], multiply))
                            return Match { .folded = { second } };
                        if (root.side == MultiplySide::Either)
                            if (auto const first = foldable(index, operands[0], multiply))
                                return Match { .folded = { first } };
                    }
                    return std::nullopt;
                }
                case Pattern::BitTestIntoBranch: {
                    auto const bitTest = bitTestOf(index, operands[0]);
                    if (!bitTest)
                        return std::nullopt;
                    return bitTest->match;
                }
                case Pattern::ZeroTestIntoBranch: {
                    auto const zeroTest = zeroTestOf(index, operands[0]);
                    if (!zeroTest)
                        return std::nullopt;
                    return zeroTest->second;
                }
                case Pattern::CompareIntoBranch: return compareMatch(index, operands[0], IntegerComparisons);
                case Pattern::FloatCompareIntoBranch:
                    return compareMatch(index, operands[0], FloatComparisons);
                case Pattern::CompareIntoSelect: return compareMatch(index, operands[2], EveryComparison);
            }
            return std::nullopt; // uncovered(pattern-without-case)
        }

        /// The comparison kinds an integer comparison's rows emit.
        static constexpr auto IntegerComparisons =
            std::to_array({ EmitterKind::CompareZero, EmitterKind::CompareImmediate, EmitterKind::Compare });

        /// The comparison kind a float comparison's rows emit.
        static constexpr auto FloatComparisons = std::to_array({ EmitterKind::FloatCompare });

        /// Every comparison kind.
        static constexpr auto EveryComparison = std::to_array({ EmitterKind::CompareZero,
                                                                EmitterKind::CompareImmediate,
                                                                EmitterKind::Compare,
                                                                EmitterKind::FloatCompare });

        /// The match of a row folding the comparison defining @p condition into @p user: the comparison, its
        /// own row, and the constant that row reads as an immediate.
        [[nodiscard]] std::optional<Match> compareMatch(uint32_t user,
                                                        ValueId condition,
                                                        std::span<EmitterKind const> kinds) const
        {
            auto const compare = foldableCompare(user, condition, kinds);
            if (!compare)
                return std::nullopt;
            auto const [row, match] = rowFor(*compare);
            return Match { .folded = { compare }, .immediates = match.immediates, .compareRow = row };
        }

        /// Whether the target has what @p row requires.
        [[nodiscard]] bool hasRequirement(SelectionRow const& row) const noexcept
        {
            return _features.containsAll(row.requirement);
        }

        /// The first row of the instruction at @p index that the target has and that matches, and its match:
        /// at the latest its operation's baseline row, which matches anything (isSelectionTableComplete()).
        [[nodiscard]] std::pair<uint32_t, Match> rowFor(uint32_t index) const
        {
            auto const operation = _function.instruction(index).operation;
            auto const& range = _ranges[static_cast<std::size_t>(operation)];
            for (auto const rowIndex: std::views::iota(uint32_t { range.begin }, uint32_t { range.end }))
            {
                auto const& row = _table[rowIndex];
                if (!hasRequirement(row))
                    continue;
                if (auto match = matches(row.pattern, index))
                    return std::pair { rowIndex, *match };
            }
            Require(false); // every operation with rows has a baseline row, which matches anything
            return {};      // uncovered(no-baseline-row)
        }

        /// Bottom-up, per block: each instruction's row, and what it folds.
        [[nodiscard]] std::expected<void, CompileError> decide()
        {
            for (auto const block: std::views::iota(uint32_t { 0 }, _function.blockCount()))
            {
                auto const instructions = std::span { _function.block(BlockId { block }).instructions };
                for (auto const index: std::views::reverse(instructions))
                {
                    if (auto polled = poll(); !polled)
                        return polled;
                    if (_coverage[index] == Coverage::Folded)
                        continue;
                    auto const [row, match] = rowFor(index);
                    _rows[index] = row;
                    for (auto const folded: match.folded)
                        if (folded)
                            _coverage[*folded] = Coverage::Folded;
                    for (auto const constant: match.immediates)
                        if (constant)
                            ++_foldedUses[std::to_underlying(*constant)];
                    if (match.compareRow)
                        _rows[*match.folded[0]] = *match.compareRow;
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
                reg = std::to_underlying(
                    _machine.createVirtualRegister(machine::registerClassOf(_function.typeOf(value))));
            return VirtualRegister { reg };
        }

        /// Gives @p value the register @p reg, which holds it.
        void bind(ValueId value, VirtualRegister reg)
        {
            auto& existing = _registers[std::to_underlying(value)];
            // Blocks are emitted in reverse postorder, reachable ones only, so a definition, which dominates
            // its uses, is emitted before every one of them reads it.
            Require(existing == intermediate::Unnumbered);
            existing = std::to_underlying(reg);
        }

        [[nodiscard]] machine::BlockId blockOf(BlockId block) noexcept
        {
            auto& mapped = _blocks[std::to_underlying(block)];
            if (mapped == intermediate::Unnumbered)
                mapped = std::to_underlying(_machine.createBlock(_function.block(block).hotness));
            return machine::BlockId { mapped };
        }

        [[nodiscard]] std::span<ValueId const> operandsOf(uint32_t index) const noexcept
        {
            return _function.operands(_function.instruction(index).operands);
        }

        [[nodiscard]] std::span<uint64_t const> immediatesOf(uint32_t index) const noexcept
        {
            return _function.immediates(_function.instruction(index).immediates);
        }

        /// The register of the instruction at @p index's first result: a new one, bound to it.
        [[nodiscard]] VirtualRegister resultOf(uint32_t index)
        {
            auto const& instruction = _function.instruction(index);
            auto const reg = _writer.create(machine::registerClassOf(instruction.type));
            bind(_function.operands(instruction.results)[0], reg);
            return reg;
        }

        /// The use of @p value's register.
        [[nodiscard]] MachineOperand use(ValueId value) { return _writer.use(registerOf(value)); }

        // --- Emission
        // -----------------------------------------------------------------------------------------

        [[nodiscard]] std::expected<void, CompileError> emit()
        {
            if (auto entered = emitEntry(); !entered)
                return entered;
            auto const graph = intermediate::controlFlowGraphOf(_function, _memory);
            auto const order = machine::reversePostorderOf(graph, _memory);
            for (auto const block: order)
            {
                auto const id = BlockId { block };
                _writer.moveTo(blockOf(id));
                auto parameters = std::pmr::vector<VirtualRegister> { &_memory };
                for (auto const parameter: _function.operands(_function.block(id).parameters))
                    parameters.push_back(registerOf(parameter));
                if (block != 0)
                    _machine.setParameters(blockOf(id), parameters);
                for (auto const index: _function.block(id).instructions)
                {
                    if (auto polled = poll(); !polled)
                        return polled;
                    if (_coverage[index] == Coverage::Folded || isFoldedConstant(index))
                        continue;
                    auto const& row = _table[_rows[index]];
                    ++_statistics.hits[static_cast<std::size_t>(row.row)];
                    emitRow(row, index);
                }
            }
            return {};
        }

        /// The entry block: the result area's pointer (x8) when the results need one, then each argument,
        /// copied out of the register the internal convention passes it in; then a b into the function's
        /// first block with them. (An argument on the stack is refused here: its incoming load is Task 9's.)
        [[nodiscard]] std::expected<void, CompileError> emitEntry()
        {
            auto const entry = _machine.createBlock(intermediate::Hotness::Normal);
            _writer.moveTo(entry);
            auto const parameters = _function.operands(_function.block(BlockId { 0 }).parameters);
            auto parameterTypes = std::pmr::vector<Type> { &_memory };
            for (auto const parameter: parameters)
                parameterTypes.push_back(_function.typeOf(parameter));
            auto const assignment = machine::assignCall(_internal, parameterTypes, _resultTypes, _memory);
            auto const copyIn = [&](PhysicalRegister incoming, RegisterClass registerClass) {
                auto const reg = _writer.create(registerClass);
                auto const source = MachineOperand { machine::RegisterOperand {
                    .name = machine::RegisterName::of(incoming), .role = machine::OperandRole::Use } };
                if (registerClass == RegisterClass::Float)
                    _writer.emit(Mnemonic::FmovD, { _writer.def(reg), source });
                else
                    _writer.emit(Mnemonic::OrrX,
                                 { _writer.def(reg), zeroRegister(machine::OperandRole::Use), source });
                return reg;
            };
            // A convention without a result-area register passes the area's pointer as a first argument;
            // arm64's (x8) passes it beside them, so that none moves up.
            if (assignment.resultPointer)
            {
                auto const* pointer = std::get_if<PhysicalRegister>(&*assignment.resultPointer);
                Require(pointer != nullptr); // the internal row names x8
                _resultArea = copyIn(*pointer, RegisterClass::General);
            }
            auto const hidden = assignment.arguments.locations.size() - parameterTypes.size();
            auto arguments = std::pmr::vector<VirtualRegister> { &_memory };
            for (auto const [index, type]: core::views::enumerate(parameterTypes))
            {
                auto const& location =
                    assignment.arguments.locations[hidden + static_cast<std::size_t>(index)];
                auto const* incoming = std::get_if<PhysicalRegister>(&location);
                if (incoming == nullptr)
                    return unsupported();
                arguments.push_back(copyIn(*incoming, machine::registerClassOf(type)));
            }
            auto const first = blockOf(BlockId { 0 });
            for (auto const [index, parameter]: core::views::enumerate(parameters))
                bind(parameter, arguments[static_cast<std::size_t>(index)]);
            _machine.setEdges(_writer.block(), std::array { machine::EdgeTo { .target = first } });
            _writer.emit(Mnemonic::B, { labelOf(first) });
            return {};
        }

        /// Whether the instruction at @p index is a constant every use of which reads it as an immediate.
        [[nodiscard]] bool isFoldedConstant(uint32_t index) const noexcept
        {
            auto const& instruction = _function.instruction(index);
            if (instruction.operation != Operation::I32Const && instruction.operation != Operation::I64Const)
                return false;
            auto const value = std::to_underlying(_function.operands(instruction.results)[0]);
            return _foldedUses[value] == _uses[value];
        }

        /// The edges of a terminator and its targets' labels: each target with its arguments, through a split
        /// block when the edge is critical (two successors here, two predecessors there).
        [[nodiscard]] std::pmr::vector<machine::BlockId> edgesOf(uint32_t index)
        {
            auto const targets = _function.targets(_function.instruction(index));
            auto const critical = targets.size() > 1;
            auto edges = std::pmr::vector<machine::EdgeTo> { &_memory };
            auto labels = std::pmr::vector<machine::BlockId> { &_memory };
            auto arguments = std::pmr::vector<std::pmr::vector<VirtualRegister>> { &_memory };
            arguments.reserve(targets.size());
            for (auto const& target: targets)
            {
                auto& passed = arguments.emplace_back();
                for (auto const value: _function.operands(target.arguments))
                    passed.push_back(registerOf(value));
            }
            auto const here = _writer.block();
            for (auto const [position, target]: core::views::enumerate(targets))
            {
                auto const destination = blockOf(target.block);
                auto const& passed = arguments[static_cast<std::size_t>(position)];
                if (critical && _predecessors[std::to_underlying(target.block)] > 1)
                {
                    auto const split = _machine.createBlock(intermediate::Hotness::Normal);
                    _machine.setEdges(
                        split, std::array { machine::EdgeTo { .target = destination, .arguments = passed } });
                    std::ignore =
                        _machine.append(split, opcodeOf(Mnemonic::B), std::array { labelOf(destination) });
                    edges.push_back(machine::EdgeTo { .target = split });
                    labels.push_back(split);
                }
                else
                {
                    edges.push_back(machine::EdgeTo { .target = destination, .arguments = passed });
                    labels.push_back(destination);
                }
            }
            _machine.setEdges(here, edges);
            return labels;
        }

        /// The comparison at @p compare emitted as its row's flag-setting instruction (subs, adds or fcmp).
        /// @return The condition under which the comparison's result is 1.
        [[nodiscard]] ConditionCode emitFlags(uint32_t compare)
        {
            auto const& emitter = _table[_rows[compare]].emitter;
            auto const operands = operandsOf(compare);
            auto const discarded = zeroRegister(machine::OperandRole::Def);
            switch (emitter.kind)
            {
                case EmitterKind::CompareZero: emitCompareWithZero(emitter.form, operands[0]); break;
                case EmitterKind::CompareImmediate:
                    emitArithmeticImmediate(emitter, discarded, operands[0], operands[1]);
                    break;
                case EmitterKind::Compare:
                    _writer.emit(emitter.form, { discarded, use(operands[0]), use(operands[1]) });
                    break;
                case EmitterKind::FloatCompare:
                    _writer.emit(emitter.form, { use(operands[0]), use(operands[1]) });
                    break;
                case EmitterKind::Nothing:
                case EmitterKind::Constant:
                case EmitterKind::FloatConstant:
                case EmitterKind::Unary:
                case EmitterKind::UnaryPair:
                case EmitterKind::PopulationCount:
                case EmitterKind::Binary:
                case EmitterKind::ArithmeticImmediate:
                case EmitterKind::LogicalImmediate:
                case EmitterKind::ShiftedRegister:
                case EmitterKind::MultiplyAccumulate:
                case EmitterKind::Multiply:
                case EmitterKind::ShiftImmediate:
                case EmitterKind::RotateLeft:
                case EmitterKind::Move:
                case EmitterKind::Extend:
                case EmitterKind::Select:
                case EmitterKind::CompareSelect:
                case EmitterKind::Jump:
                case EmitterKind::Branch:
                case EmitterKind::BitTestBranch:
                case EmitterKind::ZeroTestBranch:
                case EmitterKind::CompareBranch:
                    // Only a comparison's row folds into a branch or a select (the Into patterns).
                    Require(false); // uncovered(flags-of-a-non-comparison)
                    break;
            }
            return emitter.condition;
        }

        /// @p emitter's form, or for a negated immediate its alternate, of @p destination, @p left and @p
        /// constant as an add/sub immediate (RhsArithmeticImmediate matched it).
        void emitArithmeticImmediate(Emission const& emitter,
                                     MachineOperand const& destination,
                                     ValueId left,
                                     ValueId constant)
        {
            auto const encoded = encodeArithmeticImmediate(*signedConstantOf(constant));
            Require(encoded.has_value()); // RhsArithmeticImmediate matched it
            _writer.emit(encoded->sign == ImmediateSign::Negated ? emitter.alternate : emitter.form,
                         { destination,
                           use(left),
                           immediate(encoded->immediate12),
                           immediate(encoded->shift == ImmediateShift::Lsl12 ? 1 : 0) });
        }

        /// The flags of @p value compared with zero: @p form (a subs immediate) into the zero register.
        void emitCompareWithZero(Mnemonic form, ValueId value)
        {
            _writer.emit(form,
                         { zeroRegister(machine::OperandRole::Def), use(value), immediate(0), immediate(0) });
        }

        /// The select at @p index of its type's form: its first operand on @p condition, else its second.
        void emitSelect(uint32_t index, ConditionCode condition)
        {
            auto const operands = operandsOf(index);
            auto const form =
                SelectFormTable[static_cast<std::size_t>(_function.instruction(index).type)].form;
            _writer.emit(form,
                         { _writer.def(resultOf(index)),
                           use(operands[0]),
                           use(operands[1]),
                           conditionOperand(condition) });
        }

        /// The folded instruction of @p index's operand @p position, emitted by @p index's row.
        [[nodiscard]] uint32_t foldedAt(uint32_t index, std::size_t position) const noexcept
        {
            auto const definition = definitionOf(operandsOf(index)[position]);
            Require(definition.has_value() && _coverage[*definition] == Coverage::Folded);
            return *definition;
        }

        void emitRow(SelectionRow const& row, uint32_t index);

        intermediate::Function const& _function;
        machine::SelectionContext const& _context;
        machine::CpuFeatures _features;
        machine::ConventionRow const& _internal;
        std::span<SelectionRow const> _table;
        RowRanges const& _ranges; ///< Per operation, its rows in _table.
        SelectionStatistics& _statistics;
        std::pmr::memory_resource& _memory;
        machine::MachineFunction _machine;
        Writer _writer;
        std::pmr::vector<uint32_t> _definition;   ///< Per value, its defining instruction, or Unnumbered.
        std::pmr::vector<uint32_t> _uses;         ///< Per value, its operand uses.
        std::pmr::vector<uint32_t> _foldedUses;   ///< Per value, its uses read as immediates.
        std::pmr::vector<uint32_t> _registers;    ///< Per value, its virtual register, or Unnumbered.
        std::pmr::vector<uint32_t> _rows;         ///< Per instruction, its row (a folded comparison's too).
        std::pmr::vector<Coverage> _coverage;     ///< Per instruction, whether a later row emits it.
        std::pmr::vector<uint32_t> _position;     ///< Per instruction, its position in its block.
        std::pmr::vector<uint32_t> _blockOf;      ///< Per instruction, its block.
        std::pmr::vector<uint32_t> _blocks;       ///< Per IR block, its machine block, or Unnumbered.
        std::pmr::vector<uint32_t> _predecessors; ///< Per IR block, its incoming edges.
        std::pmr::vector<Type> _resultTypes;      ///< The function's results.
        std::optional<VirtualRegister> _resultArea {}; ///< The caller's result area, when it passes one.
        uint32_t _handled = 0;                         ///< The instructions handled, every phase's (poll()).
    };

    void FunctionSelection::emitRow(SelectionRow const& row, uint32_t index)
    {
        auto const& instruction = _function.instruction(index);
        auto const& emitter = row.emitter;
        auto const operands = operandsOf(index);
        auto const width = widthOf(instruction.type);
        switch (emitter.kind)
        {
            case EmitterKind::Nothing: return;
            case EmitterKind::Constant:
                _writer.emit(Pseudo::MoveConstant,
                             { _writer.def(resultOf(index)),
                               immediate(static_cast<int64_t>(immediatesOf(index)[0] & maskOf(width))),
                               immediate(std::to_underlying(width)) });
                return;
            case EmitterKind::FloatConstant: {
                // fmov's immediate where it stands for the constant bit for bit; else the bits through a
                // General register (the zero register's for +0).
                auto const bitsWidth = instruction.type == Type::F32 ? OperandWidth::W32 : OperandWidth::X64;
                auto const bits = immediatesOf(index)[0] & maskOf(bitsWidth);
                auto const value =
                    bitsWidth == OperandWidth::W32
                        ? static_cast<double>(std::bit_cast<float>(static_cast<uint32_t>(bits)))
                        : std::bit_cast<double>(bits);
                // encodeFloatImmediate() matches the double bit for bit, and every immediate is a float too
                // (EveryFloatImmediateIsAFloat), so an encoding is exact at either width.
                auto const encoded = encodeFloatImmediate(value);
                auto const result = resultOf(index);
                if (encoded)
                    _writer.emit(emitter.form, { _writer.def(result), immediate(*encoded) });
                else if (bits == 0)
                    _writer.emit(emitter.alternate,
                                 { _writer.def(result), zeroRegister(machine::OperandRole::Use) });
                else
                {
                    auto const general = _writer.create(RegisterClass::General);
                    _writer.emit(Pseudo::MoveConstant,
                                 { _writer.def(general),
                                   immediate(static_cast<int64_t>(bits)),
                                   immediate(std::to_underlying(bitsWidth)) });
                    _writer.emit(emitter.alternate, { _writer.def(result), _writer.use(general) });
                }
            }
                return;
            case EmitterKind::CompareZero:
            case EmitterKind::CompareImmediate:
            case EmitterKind::Compare:
            case EmitterKind::FloatCompare: {
                auto const condition = emitFlags(index);
                // cset is csinc of the zero register on the inverse condition.
                auto const inverted = inverse(condition);
                Require(inverted.has_value()); // no comparison's row holds al or nv
                _writer.emit(Mnemonic::CsincW,
                             { _writer.def(resultOf(index)),
                               zeroRegister(machine::OperandRole::Use),
                               zeroRegister(machine::OperandRole::Use),
                               conditionOperand(*inverted) });
            }
                return;
            case EmitterKind::Unary:
                _writer.emit(emitter.form, { _writer.def(resultOf(index)), use(operands[0]) });
                return;
            case EmitterKind::UnaryPair: {
                auto const step = _writer.create(RegisterClass::General);
                _writer.emit(emitter.form, { _writer.def(step), use(operands[0]) });
                _writer.emit(emitter.alternate, { _writer.def(resultOf(index)), _writer.use(step) });
            }
                return;
            case EmitterKind::PopulationCount: {
                // The value into a vector register, a count per byte, their sum, back.
                auto const vector = _writer.create(RegisterClass::Float);
                _writer.emit(emitter.form, { _writer.def(vector), use(operands[0]) });
                auto const counts = _writer.create(RegisterClass::Float);
                _writer.emit(Mnemonic::CntEightBytes, { _writer.def(counts), _writer.use(vector) });
                auto const sum = _writer.create(RegisterClass::Float);
                _writer.emit(Mnemonic::AddvEightBytes, { _writer.def(sum), _writer.use(counts) });
                _writer.emit(Mnemonic::FmovWS, { _writer.def(resultOf(index)), _writer.use(sum) });
            }
                return;
            case EmitterKind::Binary:
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)), use(operands[0]), use(operands[1]) });
                return;
            case EmitterKind::ArithmeticImmediate:
                emitArithmeticImmediate(emitter, _writer.def(resultOf(index)), operands[0], operands[1]);
                return;
            case EmitterKind::LogicalImmediate:
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               use(operands[0]),
                               immediate(static_cast<int64_t>(*constantOf(operands[1]))) });
                return;
            case EmitterKind::ShiftedRegister: {
                auto const shift = foldedAt(index, 1);
                auto const shiftOperands = operandsOf(shift);
                auto const amount = *constantOf(shiftOperands[1]) & (bitsOf(width) - 1);
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               use(operands[0]),
                               use(shiftOperands[0]),
                               immediate(foldableShiftOf(_function.instruction(shift).operation)->shiftType),
                               immediate(static_cast<int64_t>(amount)) });
            }
                return;
            case EmitterKind::MultiplyAccumulate: {
                // The mul is the second operand where it may be (matches() tries it first), else the first.
                auto const second = definitionOf(operands[1]);
                auto const isSecond = second && _coverage[*second] == Coverage::Folded;
                auto const multiply = foldedAt(index, isSecond ? 1 : 0);
                auto const factors = operandsOf(multiply);
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               use(factors[0]),
                               use(factors[1]),
                               use(operands[isSecond ? 0 : 1]) });
            }
                return;
            case EmitterKind::Multiply:
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               use(operands[0]),
                               use(operands[1]),
                               zeroRegister(machine::OperandRole::Use) });
                return;
            case EmitterKind::ShiftImmediate: {
                // Wasm masks the amount to the width; then lsl #k is ubfm #(-k mod w), #(w-1-k), and lsr or
                // asr #k is ubfm or sbfm #k, #(w-1).
                auto const bits = bitsOf(width);
                auto const amount = static_cast<uint32_t>(*constantOf(operands[1]) & (bits - 1));
                auto const isLeft = static_cast<ShiftDirection>(emitter.parameter) == ShiftDirection::Left;
                auto const rotation = isLeft ? (bits - amount) % bits : amount;
                auto const topBit = isLeft ? bits - 1 - amount : bits - 1;
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               use(operands[0]),
                               immediate(rotation),
                               immediate(topBit) });
            }
                return;
            case EmitterKind::RotateLeft: {
                // rotl by k is rotr by -k: rorv takes the amount modulo the width, as Wasm does.
                auto const negated = _writer.create(RegisterClass::General);
                _writer.emit(
                    emitter.alternate,
                    { _writer.def(negated), zeroRegister(machine::OperandRole::Use), use(operands[1]) });
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)), use(operands[0]), _writer.use(negated) });
            }
                return;
            case EmitterKind::Move:
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               zeroRegister(machine::OperandRole::Use),
                               use(operands[0]) });
                return;
            case EmitterKind::Extend:
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               use(operands[0]),
                               immediate(0),
                               immediate(emitter.parameter) });
                return;
            case EmitterKind::Select:
                emitCompareWithZero(emitter.form, operands[2]);
                emitSelect(index, ConditionCode::NotEqual);
                return;
            case EmitterKind::CompareSelect: emitSelect(index, emitFlags(foldedAt(index, 2))); return;
            case EmitterKind::Jump: {
                auto const labels = edgesOf(index);
                _writer.emit(emitter.form, { labelOf(labels[0]) });
            }
                return;
            case EmitterKind::Branch: {
                auto const condition = use(operands[0]);
                auto const labels = edgesOf(index);
                _writer.emit(emitter.form, { condition, labelOf(labels[0]) });
                _writer.emit(emitter.alternate, { labelOf(labels[1]) });
            }
                return;
            case EmitterKind::BitTestBranch: {
                auto const bitTest = bitTestOf(index, operands[0]);
                Require(bitTest.has_value()); // BitTestIntoBranch matched it
                auto const tested = use(bitTest->tested);
                auto const labels = edgesOf(index);
                _writer.emit(bitTest->test == ZeroTest::IsZero ? Mnemonic::Tbz : Mnemonic::Tbnz,
                             { tested, immediate(bitTest->bit), labelOf(labels[0]) });
                _writer.emit(Mnemonic::B, { labelOf(labels[1]) });
            }
                return;
            case EmitterKind::ZeroTestBranch: {
                auto const zeroTest = zeroTestOf(index, operands[0]);
                Require(zeroTest.has_value()); // ZeroTestIntoBranch matched it
                auto const tested = operandsOf(*zeroTest->second.folded[0])[0];
                auto const& forms = ZeroTestFormTable[std::to_underlying(widthOf(_function.typeOf(tested)))];
                auto const reg = use(tested);
                auto const labels = edgesOf(index);
                _writer.emit(zeroTest->first.test == ZeroTest::IsZero ? forms.ifZero : forms.ifNonZero,
                             { reg, labelOf(labels[0]) });
                _writer.emit(Mnemonic::B, { labelOf(labels[1]) });
            }
                return;
            case EmitterKind::CompareBranch: {
                auto const condition = emitFlags(foldedAt(index, 0));
                auto const labels = edgesOf(index);
                _writer.emit(Mnemonic::BCond, { conditionOperand(condition), labelOf(labels[0]) });
                _writer.emit(Mnemonic::B, { labelOf(labels[1]) });
            }
                return;
        }
    }
} // namespace

std::expected<machine::MachineFunction, CompileError> Selector::select(
    intermediate::Function const& function, machine::SelectionContext const& context)
{
    return FunctionSelection { function, context, _features, *_internal, _table, _ranges, _statistics }.run();
}

} // namespace isoline::compiler::arm64
