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
#include <limits>
#include <map>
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
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/GcSelection.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/StepInterpreter.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/FrameAccounting.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/KnownBits.hpp>
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/validate/Subtyping.hpp>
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
    /// How many units of work selection does between polls of its cancellation: each instruction it handles,
    /// and each of its operands and immediates (a switch's targets among them) one more.
    constexpr auto CancellationInterval = uint64_t { 65'536 };

    /// The pseudo-instruction a poll's emitter appends: Poll, PollCountdown, or PollStored for the stored
    /// form.
    [[nodiscard]] constexpr Pseudo pollPseudoOf(EmitterKind kind) noexcept
    {
        if (kind == EmitterKind::Poll)
            return Pseudo::Poll;
        return kind == EmitterKind::PollCountdown ? Pseudo::PollCountdown : Pseudo::PollStored;
    }

    /// The operand width of an integer type: W for I32, X for every other (I64, Ref, Pointer).
    [[nodiscard]] constexpr OperandWidth widthOf(Type type) noexcept
    {
        return type == Type::I32 ? OperandWidth::W32 : OperandWidth::X64;
    }

    /// How far below its base an unscaled access (ldur, stur) reaches: imm9's most negative value, −256.
    constexpr auto UnscaledReach = uint64_t { 1 } << (valueBitsOf(fieldRow(Field::Immediate9)) - 1);

    static_assert(intermediate::MaximumCheckSpan <= (uint64_t { 1 } << 12),
                  "a widened check's bias is subtracted by one sub immediate (Lsl12 reaches 4'096)");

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

    /// The largest value an int64_t holds, as an unsigned count.
    constexpr auto Int64Maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

    /// The furthest an outgoing slot lies from sp as an immediate: a doubleword's scaled 12-bit offset. A
    /// call's stack arguments and results stay below it under the default DecodeLimits (1'000 of each); past
    /// raised limits a slot is reached through its address (stackAt()).
    constexpr auto OutgoingReach = uint64_t { 4095 } * 8;

    /// The furthest emitStackAddress() reaches from sp by two add immediates, the high one shifted by 12.
    constexpr auto StackAddressReach = (uint64_t { 1 } << 24) - 1;

    /// The operand of physical register @p reg in @p role.
    [[nodiscard]] MachineOperand physicalOperand(PhysicalRegister reg, machine::OperandRole role) noexcept
    {
        return machine::RegisterOperand { .name = machine::RegisterName::of(reg), .role = role };
    }

    /// The memory operand [@p base, #@p displacement] of a pinned register.
    [[nodiscard]] MachineOperand pinnedAt(GeneralRegister base, uint64_t displacement) noexcept
    {
        return machine::MemoryOperand { .base = machine::RegisterName::of(physical(base)),
                                        .displacement = static_cast<int64_t>(displacement) };
    }

    /// The execution state's @p field: [x28, #offset].
    [[nodiscard]] MachineOperand stateAt(ExecutionStateField field) noexcept
    {
        return pinnedAt(ExecutionStateRegister, layoutOf(field).offset);
    }

    /// The instance context's @p field: [x27, #offset].
    [[nodiscard]] MachineOperand contextAt(InstanceContextField field) noexcept
    {
        return pinnedAt(InstanceContextRegister, layoutOf(field).offset);
    }

    /// Where a context value lives: a field of the execution state, or of memory 0's view in the context.
    struct ContextValueRow
    {
        intermediate::ContextValue value; ///< The value; equal to the row's index.
        /// Its field of the execution state, read through x28 (the step countdown); none for a view's.
        std::optional<ExecutionStateField> state;
        MemoryViewField view; ///< Otherwise its field of memory 0's view, read through x27's Memory0.
    };

    constexpr auto ContextValueTable = std::to_array<ContextValueRow>({
        { .value = intermediate::ContextValue::StepCountdown,
          .state = ExecutionStateField::StepsLeft,
          .view = MemoryViewField::Base },
        { .value = intermediate::ContextValue::Memory0Base,
          .state = std::nullopt,
          .view = MemoryViewField::Base },
        { .value = intermediate::ContextValue::Memory0Bound,
          .state = std::nullopt,
          .view = MemoryViewField::Bytes },
    });

    /// Whether every TruncateChecked row's root is a trapping truncation with bounds, which its emitter
    /// reads.
    constexpr auto EveryCheckedTruncationHasBounds =
        std::ranges::all_of(SelectionTable, [](SelectionRow const& row) {
            return row.emitter.kind != EmitterKind::TruncateChecked
                   || intermediate::truncationBoundsOf(row.root).has_value();
        });
    static_assert(EveryCheckedTruncationHasBounds);

    static_assert(
        [] {
            if (ContextValueTable.size()
                != std::to_underlying(intermediate::LastContextValue) + std::size_t { 1 })
                return false;
            for (auto const index: std::views::iota(std::size_t { 0 }, ContextValueTable.size()))
                if (std::to_underlying(ContextValueTable[index].value) != index)
                    return false;
            return true;
        }(),
        "ContextValueTable must hold one row per ContextValue, at the index of its enumerator");

    /// What a frame's charge or release does to one execution-state count.
    struct FrameCountRow
    {
        ExecutionStateField field; ///< The count.
        OperandWidth width;        ///< Its width.
        /// Whether it is charged by one (the call depth) or by the frame's cost (the stack values).
        enum class Amount : uint8_t
        {
            One,
            FrameCost,
        } amount;
    };

    /// The counts an enterFrame charges, in the reference's order: the call depth, then the stack values. A
    /// leaveFrame gives each back.
    constexpr auto FrameCountTable = std::to_array<FrameCountRow>({
        { .field = ExecutionStateField::CallDepthLeft,
          .width = OperandWidth::W32,
          .amount = FrameCountRow::Amount::One },
        { .field = ExecutionStateField::StackValuesLeft,
          .width = OperandWidth::X64,
          .amount = FrameCountRow::Amount::FrameCost },
    });

    /// The forms of a count's arithmetic, by its width (FrameCountPair's ldp and stp move it).
    struct CountForms
    {
        OperandWidth width;         ///< The width; equal to the row's index.
        Mnemonic subtract;          ///< subs, register.
        Mnemonic add;               ///< add, register.
        Mnemonic subtractImmediate; ///< subs, immediate.
        Mnemonic addImmediate;      ///< add, immediate.
    };

    constexpr auto CountFormTable = std::to_array<CountForms>({
        { .width = OperandWidth::W32,
          .subtract = Mnemonic::SubsW,
          .add = Mnemonic::AddW,
          .subtractImmediate = Mnemonic::SubsImmediateW,
          .addImmediate = Mnemonic::AddImmediateW },
        { .width = OperandWidth::X64,
          .subtract = Mnemonic::SubsX,
          .add = Mnemonic::AddX,
          .subtractImmediate = Mnemonic::SubsImmediateX,
          .addImmediate = Mnemonic::AddImmediateX },
    });

    static_assert(std::to_underlying(CountFormTable[0].width) == 0
                      && std::to_underlying(CountFormTable[1].width) == 1,
                  "CountFormTable must hold W32's forms, then X64's");

    /// A value passed to or returned from a call.
    struct CallValue
    {
        VirtualRegister reg {}; ///< Its register.
        Type type = Type::I64;  ///< Its type.
    };

    /// Whether a call's operands end in its signature's types, as Immediates.
    enum class TrailingTypes : uint8_t
    {
        No,  ///< They do not.
        Yes, ///< The parameter count, each parameter's type, then each result's (CallDispatched's host path).
    };

    /// Whether a call's operands end in the bytes of its stack arguments, as an Immediate.
    enum class TrailingStackBytes : uint8_t
    {
        Omitted,       ///< They do not.
        WhereItHasAny, ///< They do where it passes any (Pseudo::CallDirect, Pseudo::TailCallDirect).
    };

    /// What a call sequence emits around its pseudo-instruction.
    struct CallShape
    {
        Pseudo pseudo;                            ///< CallDirect, CallDispatched or CallStub.
        CallLayout layout;                        ///< Its operands' layout.
        machine::ConventionRow const& convention; ///< Its convention.
        std::span<MachineOperand const> lead;     ///< Its leading operands.
        std::span<CallValue const> arguments;     ///< Its arguments.
        std::span<Type const> results;            ///< Its results' types.
        TrailingTypes types = TrailingTypes::No;  ///< Whether its types follow as Immediates.
        /// The outgoing bytes it needs at least: a dispatched call's host path calls CallHost from the same
        /// frame bottom.
        uint32_t minimumOutgoing = 0;
        /// Whether its stack arguments' bytes follow as an Immediate where it passes any (CallDirect's, which
        /// subtracts them again after the callee popped them).
        TrailingStackBytes stackBytes = TrailingStackBytes::Omitted;
    };

    /// The position of argument register @p reg among @p row's argument registers, General then Float
    /// (Require: one of them): a call's operand position past its layout's lead.
    [[nodiscard]] std::size_t argumentIndexOf(machine::ConventionRow const& row, PhysicalRegister reg)
    {
        for (auto const [position, candidate]: core::views::enumerate(row.integerArguments))
            if (candidate == reg)
                return static_cast<std::size_t>(position);
        for (auto const [position, candidate]: core::views::enumerate(row.floatArguments))
            if (candidate == reg)
                return row.integerArguments.size() + static_cast<std::size_t>(position);
        Require(false); // an argument register is one of its row's
        return 0;       // uncovered(argument-register-of-another-row)
    }

    /// The outgoing bytes a stub call with @p operands operands needs: none on AAPCS64, which passes every
    /// stub's eight words at most in registers and returns StubResult in x0:x1; derived, so that a row that
    /// did otherwise would be counted.
    [[nodiscard]] uint32_t stubOutgoingBytes(std::size_t operands, std::pmr::memory_resource& memory)
    {
        auto const parameters = std::pmr::vector<Type>(2 + operands, Type::I64, &memory);
        auto const results = std::array { Type::I64, Type::I64 };
        auto const assignment = machine::assignCall(pseudoRows::Host, parameters, results, memory);
        return assignment.arguments.memoryBytes + assignment.results.memoryBytes;
    }

    /// The forms that load and store a value of each type from a slot: an 8-byte word for every type but a
    /// V128, whose 16 bytes are a q register's (P5b Decision D4).
    [[nodiscard]] constexpr Mnemonic slotLoadOf(RegisterClass registerClass,
                                                machine::ValueWidth width) noexcept
    {
        if (width == machine::ValueWidth::Vector)
            return Mnemonic::LdrQ;
        return registerClass == RegisterClass::Float ? Mnemonic::LdrD : Mnemonic::LdrX;
    }

    /// @copydoc slotLoadOf
    [[nodiscard]] constexpr Mnemonic slotStoreOf(RegisterClass registerClass,
                                                 machine::ValueWidth width) noexcept
    {
        if (width == machine::ValueWidth::Vector)
            return Mnemonic::StrQ;
        return registerClass == RegisterClass::Float ? Mnemonic::StrD : Mnemonic::StrX;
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
        Mnemonic form; ///< csel or fcsel; bsl for a V128, under a mask of the condition (emitSelect()).
    };

    constexpr auto SelectFormTable = std::to_array<SelectForm>({
        { .type = Type::I32, .form = Mnemonic::CselW },
        { .type = Type::I64, .form = Mnemonic::CselX },
        { .type = Type::F32, .form = Mnemonic::FcselS },
        { .type = Type::F64, .form = Mnemonic::FcselD },
        { .type = Type::Ref, .form = Mnemonic::CselX },
        { .type = Type::Pointer, .form = Mnemonic::CselX },
        { .type = Type::V128, .form = Mnemonic::BslSixteenBytes },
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

    /// Which roots a shift folds into as a shifted-register operand.
    enum class ShiftRoots : uint8_t
    {
        Every,   ///< add, sub and the logical instructions.
        Logical, ///< and, orr and eor only: ror is reserved in add's and sub's shift field.
    };

    /// How a folded shift's amount becomes the field's.
    enum class ShiftAmount : uint8_t
    {
        AsGiven, ///< The amount, masked to the width.
        Negated, ///< Its negation modulo the width: rotl by k is ror by (width - k) mod width.
    };

    /// A shift a shifted-register operand folds: its operation, the shift its field encodes (the same
    /// numbers in add's and sub's ArithmeticShiftType as in a logical instruction's ShiftType), the roots it
    /// folds into, and how its amount is encoded.
    struct FoldableShift
    {
        Operation operation; ///< The shift.
        uint8_t shiftType;   ///< lsl 0, lsr 1, asr 2, ror 3.
        ShiftRoots roots;    ///< The roots it folds into.
        ShiftAmount amount;  ///< How its amount is encoded.
    };

    constexpr auto FoldableShiftTable = std::to_array<FoldableShift>({
        { .operation = Operation::I32Shl,
          .shiftType = 0,
          .roots = ShiftRoots::Every,
          .amount = ShiftAmount::AsGiven },
        { .operation = Operation::I32ShrS,
          .shiftType = 2,
          .roots = ShiftRoots::Every,
          .amount = ShiftAmount::AsGiven },
        { .operation = Operation::I32ShrU,
          .shiftType = 1,
          .roots = ShiftRoots::Every,
          .amount = ShiftAmount::AsGiven },
        { .operation = Operation::I32Rotr,
          .shiftType = 3,
          .roots = ShiftRoots::Logical,
          .amount = ShiftAmount::AsGiven },
        { .operation = Operation::I32Rotl,
          .shiftType = 3,
          .roots = ShiftRoots::Logical,
          .amount = ShiftAmount::Negated },
        { .operation = Operation::I64Shl,
          .shiftType = 0,
          .roots = ShiftRoots::Every,
          .amount = ShiftAmount::AsGiven },
        { .operation = Operation::I64ShrS,
          .shiftType = 2,
          .roots = ShiftRoots::Every,
          .amount = ShiftAmount::AsGiven },
        { .operation = Operation::I64ShrU,
          .shiftType = 1,
          .roots = ShiftRoots::Every,
          .amount = ShiftAmount::AsGiven },
        { .operation = Operation::I64Rotr,
          .shiftType = 3,
          .roots = ShiftRoots::Logical,
          .amount = ShiftAmount::AsGiven },
        { .operation = Operation::I64Rotl,
          .shiftType = 3,
          .roots = ShiftRoots::Logical,
          .amount = ShiftAmount::Negated },
    });

    /// Which operands of a shifted-register root the shift may be.
    enum class ShiftedSide : uint8_t
    {
        Second, ///< The second only: sub(a, shl(b, k)) is sub's shifted form, sub(shl(b, k), a) none.
        Either, ///< Either: the root commutes.
    };

    /// A root a RhsShiftedRegister row folds a shift into: where the shift may stand, and which shifts its
    /// shift field takes.
    struct ShiftedRegisterRoot
    {
        Operation root;   ///< The add, sub, and, or or xor.
        ShiftedSide side; ///< Where the shift may stand.
        ShiftRoots kind;  ///< Logical for and, or and xor, whose field takes ror; Every for add and sub.
    };

    constexpr auto ShiftedRegisterRootTable = std::to_array<ShiftedRegisterRoot>({
        { .root = Operation::I32Add, .side = ShiftedSide::Either, .kind = ShiftRoots::Every },
        { .root = Operation::I32Sub, .side = ShiftedSide::Second, .kind = ShiftRoots::Every },
        { .root = Operation::I32And, .side = ShiftedSide::Either, .kind = ShiftRoots::Logical },
        { .root = Operation::I32Or, .side = ShiftedSide::Either, .kind = ShiftRoots::Logical },
        { .root = Operation::I32Xor, .side = ShiftedSide::Either, .kind = ShiftRoots::Logical },
        { .root = Operation::I64Add, .side = ShiftedSide::Either, .kind = ShiftRoots::Every },
        { .root = Operation::I64Sub, .side = ShiftedSide::Second, .kind = ShiftRoots::Every },
        { .root = Operation::I64And, .side = ShiftedSide::Either, .kind = ShiftRoots::Logical },
        { .root = Operation::I64Or, .side = ShiftedSide::Either, .kind = ShiftRoots::Logical },
        { .root = Operation::I64Xor, .side = ShiftedSide::Either, .kind = ShiftRoots::Logical },
    });
    static_assert(std::ranges::all_of(SelectionTable,
                                      [](SelectionRow const& row) {
                                          return row.pattern != Pattern::RhsShiftedRegister
                                                 || std::ranges::find(ShiftedRegisterRootTable,
                                                                      row.root,
                                                                      &ShiftedRegisterRoot::root)
                                                        != ShiftedRegisterRootTable.end();
                                      }),
                  "every RhsShiftedRegister row's root must have a ShiftedRegisterRootTable row");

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

    /// A root a SplatOperand row folds a splat into: the splat of its lanes' type. Either operand may be
    /// the splat: a product commutes.
    struct SplatOperandRoot
    {
        Operation root;  ///< The product.
        Operation splat; ///< The splat of its lane type.
    };

    constexpr auto SplatOperandTable = std::to_array<SplatOperandRoot>({
        { .root = Operation::F32x4Mul, .splat = Operation::F32x4Splat },
        { .root = Operation::F64x2Mul, .splat = Operation::F64x2Splat },
    });
    static_assert(std::ranges::all_of(SelectionTable,
                                      [](SelectionRow const& row) {
                                          return row.pattern != Pattern::SplatOperand
                                                 || std::ranges::find(
                                                        SplatOperandTable, row.root, &SplatOperandRoot::root)
                                                        != SplatOperandTable.end();
                                      }),
                  "every SplatOperand row's root must have a SplatOperandTable row");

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

    /// Whether @p function keeps no InstanceContext slot in any module: it has no exception handler, whose
    /// landing pads reload the context from the slot, and each of its direct calls reaches a function that
    /// returns with its caller's context (machine::ContextOnReturn::Kept, @p contextOnReturn), after which
    /// nothing reloads it. Its other calls leave the context as they found it: a dispatched call restores it,
    /// a stub is host code, and a tail call does not return.
    [[nodiscard]] bool keepsNoContext(intermediate::Function const& function,
                                      std::span<machine::ContextOnReturn const> contextOnReturn,
                                      uint32_t importedFunctions) noexcept
    {
        if (!function.handlers().empty())
            return false;
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            auto const& instruction = function.instruction(index);
            if (instruction.operation != Operation::Call)
                continue;
            auto const callee = function.immediates(instruction.immediates)[0];
            ISOLINE_INVARIANT(callee >= importedFunctions); // an import's call is a CallImport
            if (callee - importedFunctions >= contextOnReturn.size()
                || contextOnReturn[callee - importedFunctions] != machine::ContextOnReturn::Kept)
                return false;
        }
        return true;
    }

    /// How many access sizes a bound's definition makes bound − size for (1 to 16 bytes, by their log2).
    constexpr auto BoundLessSizes = uint8_t { 5 };

    /// What is known of an I32 register's bits 63:32 (isZeroExtendedI32()).
    enum class UpperHalf : uint8_t
    {
        Unknown, ///< Anything: a merge, a load, a call's result, a parameter, or an X form's write.
        Zero,    ///< Zero: W forms alone wrote it.
    };

    /// The ands a bit test folds: a single-bit mask of the value.
    constexpr auto BitTestAnds = std::to_array<Operation>({ Operation::I32And, Operation::I64And });

    /// Whether an instruction is emitted by its own row or by a later instruction's.
    enum class Coverage : uint8_t
    {
        Emitted,       ///< Selected by its own row.
        Folded,        ///< Folded into a later instruction's row: emitted by it.
        AddressFolded, ///< A checkMemory emitted by its own row, its address formed by its one access.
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
            compareRow {};                  ///< folded[0]'s row, when it is a comparison whose flags it sets.
        std::optional<uint32_t> address {}; ///< The checkMemory whose address the row forms itself.
    };

    /// A single-bit test a BitTestIntoBranch row branches on.
    struct BitTest
    {
        ValueId tested {};                ///< The value whose bit is tested.
        uint8_t bit = 0;                  ///< The bit.
        ZeroTest test = ZeroTest::IsZero; ///< Whether the branch is taken when the bit is clear (tbz) or set.
        Match match {};                   ///< What it folds.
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
            // A function that catches nothing and calls nothing that may leave another context keeps no
            // context slot, whatever its module's ContextReload says (keepsNoContext()).
            _machine { context.memory,
                       keepsNoContext(function, context.contextOnReturn, context.importedFunctions)
                           ? machine::ContextReload::None
                           : context.contextReload,
                       keepsNoContext(function, context.contextOnReturn, context.importedFunctions)
                           ? machine::ContextSlot::None
                           : machine::contextSlotOf(context.contextReload),
                       context.config.spectre == SpectreGuard::Disabled ? SpeculationBarrier::None
                                                                        : context.config.speculationBarrier,
                       context.config.rowContextEntry,
                       safepointRootsFor(context.config.features,
                                         context.lowered.value_or(compiledFeatures()),
                                         context.config.rootPolicy) },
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
            _onlyPredecessor(function.blockCount(), intermediate::Unnumbered, &_memory),
            _resultTypes { &_memory },
            _leaderStamp(function.blockCount(), intermediate::Unnumbered, &_memory),
            _leader(function.blockCount(), 0, &_memory),
            _indexed(function.valueCount(), std::nullopt, &_memory),
            _checkedIndexUses(function.valueCount(), 0, &_memory),
            _widened(function.valueCount(), std::nullopt, &_memory),
            _boundLess(function.valueCount(), std::nullopt, &_memory),
            _boundSizes(function.valueCount(), 0, &_memory),
            _boundsLess(
                std::size_t { function.valueCount() } * BoundLessSizes, intermediate::Unnumbered, &_memory),
            _upperHalves(function.valueCount(), UpperHalf::Unknown, &_memory),
            _frameAccounting { intermediate::frameAccountingOf(function) }
        {
        }

        std::expected<machine::MachineFunction, CompileError> run()
        {
            // A value no row of this target lowers is refused before anything reads its type.
            if (auto lowered = checkValuesLowered(
                    _function,
                    _context.lowered.value_or(moduleFeatures(machine::Architecture::Arm64)),
                    _context.codeIndex);
                !lowered)
                return std::unexpected { lowered.error() };
            readSignature();
            return countUses()
                .and_then([this] { return decide(); })
                .transform([this] { noteBoundSizes(); })
                .and_then([this] { return emit(); })
                .transform([this] {
                    // A frame only checked ran no other code (FrameAccounting::CheckedOnly): no call site.
                    Require(_frameAccounting == intermediate::FrameAccounting::Charged
                            || _machine.callSites().empty());
                    return std::move(_machine);
                });
        }

      private:
        // --- Analysis
        // ---------------------------------------------------------------------------------------

        void readSignature()
        {
            auto const& module = _context.module.module();
            Require(_context.codeIndex < module.functions.size());
            for (auto const& result: module.funcType(module.functions[_context.codeIndex]).results)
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

        /// Every value's definition and use count, every instruction's block and position, and every block's
        /// incoming edges.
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
                    if (auto polled = poll(index); !polled)
                        return polled;
                    auto const& instruction = _function.instruction(index);
                    _position[index] = static_cast<uint32_t>(position);
                    _blockOf[index] = block;
                    for (auto const value: _function.operands(instruction.operands))
                        ++_uses[std::to_underlying(value)];
                    if (instruction.operation == Operation::CheckMemory
                        || instruction.operation == Operation::CheckMemoryContained)
                        ++_checkedIndexUses[std::to_underlying(_function.operands(instruction.operands)[0])];
                    for (auto const result: _function.operands(instruction.results))
                        _definition[std::to_underlying(result)] = index;
                    if (intermediate::isTerminator(instruction.operation))
                    {
                        // A switch's targets to one block with the same arguments are one edge.
                        auto const targets = _function.targets(instruction);
                        auto const leaders = edgeLeadersOf(index, targets);
                        for (auto const [slot, target]: core::views::enumerate(targets))
                            if (leaders[static_cast<std::size_t>(slot)] == static_cast<std::size_t>(slot))
                            {
                                auto const into = std::to_underlying(target.block);
                                _onlyPredecessor[into] =
                                    ++_predecessors[into] == 1 ? block : intermediate::Unnumbered;
                            }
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

        /// Whether one of AlwaysWWrittenI32Operations defines @p value, an I32: a W register's write, which
        /// zeroed the register's upper half, whatever row selected it.
        [[nodiscard]] bool isAlwaysWWrittenI32(ValueId value) const noexcept
        {
            auto const definition = definitionOf(value);
            if (!definition)
                return false;
            auto const& defined = _function.instruction(*definition);
            return std::ranges::contains(AlwaysWWrittenI32Operations, defined.operation)
                   && defined.type == intermediate::Type::I32;
        }

        /// Whether @p value, an I32, is zero-extended in its register: noteUpperHalves() saw the row that
        /// selected its definition, an operation of ZeroExtendingI32Operations or
        /// AlwaysWWrittenI32Operations, write its register as a W register alone (Arm's rule: a write to a W
        /// register clears bits 63:32 of its X register). Nothing else is taken for one: not a block's
        /// parameter (a merge of what its edges pass), a call's result or a function's parameter (AAPCS64
        /// leaves an argument's upper half unspecified); the guards' contract lets any I32 register hold bits
        /// there (intermediate/Guards.hpp). The register allocator's moves and spills keep all 64 bits of a
        /// General register (a MovX, a StrX and LdrX), so a definition moved or spilled stays one.
        [[nodiscard]] bool isZeroExtendedI32(ValueId value) const noexcept
        {
            return _upperHalves[std::to_underlying(value)] == UpperHalf::Zero;
        }

        /// Notes the results of the row just emitted for the instruction at @p index whose upper half is
        /// zero: an I32 of an operation ZeroExtendingI32Operations lists, or of AlwaysWWrittenI32Operations
        /// (isAlwaysWWrittenI32()), whose register every instruction the row appended since the @p before-th
        /// that writes it writes as a W register. What the row emits decides, not the operation: a result the
        /// row binds to another value's register, or defines by a pseudo or an X register's write, stays
        /// unknown.
        void noteUpperHalves(uint32_t index, uint32_t before)
        {
            auto const& instruction = _function.instruction(index);
            // An i32.wrap_i64 its operand's register holds, known below 2^32 (Pattern::NarrowI64Operand).
            if (instruction.operation == Operation::I32WrapI64
                && _table[_rows[index]].pattern == Pattern::NarrowI64Operand)
            {
                _upperHalves[std::to_underlying(_function.operands(instruction.results)[0])] =
                    UpperHalf::Zero;
                return;
            }
            auto const listed = std::ranges::contains(ZeroExtendingI32Operations, instruction.operation);
            for (auto const result: _function.operands(instruction.results))
                if (_function.typeOf(result) == intermediate::Type::I32
                    && (listed || isAlwaysWWrittenI32(result))
                    && writesOnlyW(_machine.name(registerOf(result)), before))
                    _upperHalves[std::to_underlying(result)] = UpperHalf::Zero;
        }

        /// Whether an instruction appended since the @p before-th writes @p reg, and every one that does
        /// writes it as a W register: an instruction form whose operand slot for it is spelled as one
        /// (RegisterView::Word), a W arithmetic form or a W load alike.
        [[nodiscard]] bool writesOnlyW(machine::RegisterName reg, uint32_t before) const noexcept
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
                        || slots[static_cast<std::size_t>(slot)].view != RegisterView::Word)
                        return false;
                    ++writes;
                }
            return writes != 0;
        }

        /// What a guard of the I32 index @p value knows of its register's upper half (IndexHighHalf).
        [[nodiscard]] IndexHighHalf indexHighHalfOf(ValueId value) const noexcept
        {
            return isZeroExtendedI32(value) ? IndexHighHalf::Zero : IndexHighHalf::Unknown;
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

        /// Whether the instruction at @p index stores an integer zero: from the zero register, which every
        /// store form's value takes, so that no register is set to 0 for it.
        [[nodiscard]] bool storesZero(uint32_t index) const noexcept
        {
            return _function.instruction(index).operation == Operation::Store
                   && constantOf(operandsOf(index)[1]) == uint64_t { 0 };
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

        /// The splat the product at @p index may fold, and which operand it is: a single-use splat of the
        /// product's lane type (SplatOperandTable), earlier in the block, the second operand tried first.
        [[nodiscard]] std::optional<std::pair<uint32_t, std::size_t>> splatOperandOf(
            uint32_t index) const noexcept
        {
            auto const operation = _function.instruction(index).operation;
            auto const root = std::ranges::find(SplatOperandTable, operation, &SplatOperandRoot::root);
            if (root == SplatOperandTable.end())
                return std::nullopt; // uncovered(splat-operand-row-without-root)
            auto const operands = operandsOf(index);
            for (auto const side: { std::size_t { 1 }, std::size_t { 0 } })
                if (auto const splat = foldable(index, operands[side], std::array { root->splat }))
                    return std::pair { *splat, side };
            return std::nullopt;
        }

        /// The shuffle the instruction at @p index may fold as the high half of one of its operands, and that
        /// operand: a single-use Shuffle, earlier in the block, whose low doubleword is the high doubleword
        /// of one operand (its high doubleword unread).
        [[nodiscard]] std::optional<std::pair<uint32_t, ValueId>> highHalfOf(uint32_t index) const noexcept
        {
            auto const shuffle = foldable(index, operandsOf(index)[0], std::array { Operation::Shuffle });
            if (!shuffle)
                return std::nullopt;
            auto const lanes = immediatesOf(*shuffle);
            for (auto const operand: { uint64_t { 0 }, uint64_t { 1 } })
                if (std::ranges::all_of(std::views::iota(uint64_t { 0 }, uint64_t { 8 }), [&](uint64_t lane) {
                        return lanes[lane] == (operand * 16) + 8 + lane;
                    }))
                    return std::pair { *shuffle, operandsOf(*shuffle)[operand] };
            return std::nullopt;
        }

        /// The lanes of the shuffle at @p index; composed with those of @p inner, a shuffle it reads every
        /// lane of, each the inner lane it reads, of the inner shuffle's operands.
        [[nodiscard]] ShuffleLanes shuffleLanesOf(uint32_t index,
                                                  std::optional<uint32_t> inner = std::nullopt) const
        {
            auto const innerLanes = immediatesOf(inner.value_or(index));
            auto lanes = ShuffleLanes {};
            for (auto const [position, lane]: core::views::enumerate(immediatesOf(index)))
                lanes[static_cast<std::size_t>(position)] =
                    static_cast<uint8_t>(inner ? innerLanes[lane % 16] : lane);
            return lanes;
        }

        /// The cost of the shuffle of @p lanes: its cheapest pattern's (selectShuffle()).
        [[nodiscard]] static uint8_t shuffleCostOf(ShuffleLanes const& lanes) noexcept
        {
            return ShufflePatternTable[std::to_underlying(selectShuffle(lanes).pattern)].cost;
        }

        /// The Shuffle the shuffle at @p index reads every lane of, when it may fold into it: of no use but
        /// this shuffle's (as one operand or both), earlier in the block, and the two composed cheaper than
        /// the two apart.
        [[nodiscard]] std::optional<uint32_t> innerShuffleOf(uint32_t index) const
        {
            auto const operands = operandsOf(index);
            auto const lanes = immediatesOf(index);
            auto const reads = [&](std::size_t operand) {
                return std::ranges::any_of(lanes, [&](uint64_t lane) { return lane / 16 == operand; });
            };
            auto const value = reads(0) ? operands[0] : operands[1];
            if ((reads(0) && operands[0] != value) || (reads(1) && operands[1] != value))
                return std::nullopt;
            auto const definition = definitionOf(value);
            auto const occurrences = static_cast<uint32_t>(std::ranges::count(operands, value));
            if (!definition || _function.instruction(*definition).operation != Operation::Shuffle
                || _uses[std::to_underlying(value)] != occurrences || _blockOf[*definition] != _blockOf[index]
                || _position[*definition] >= _position[index])
                return std::nullopt;
            auto const apart = uint32_t { shuffleCostOf(shuffleLanesOf(*definition)) }
                               + uint32_t { shuffleCostOf(shuffleLanesOf(index)) };
            if (shuffleCostOf(shuffleLanesOf(index, definition)) >= apart)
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

        /// The single-bit test @p condition is when an i32.wrap_i64 of a single-bit i64.and below bit 32
        /// defines it, both folding into @p user: the wrap keeps that bit as it is, so the branch tests it in
        /// the and's operand.
        [[nodiscard]] std::optional<BitTest> wrappedBitTestOf(uint32_t user, ValueId condition) const noexcept
        {
            auto const wrap = foldable(user, condition, std::array { Operation::I32WrapI64 });
            if (!wrap)
                return std::nullopt;
            auto bitTest = singleBitAndOf(*wrap, operandsOf(*wrap)[0]);
            if (!bitTest || bitTest->bit >= 32)
                return std::nullopt;
            bitTest->match.folded[1] = wrap;
            return bitTest;
        }

        /// The single-bit test a branch at @p user on @p condition is: the and itself, it under an
        /// i32.wrap_i64, or its zero test.
        [[nodiscard]] std::optional<BitTest> bitTestOf(uint32_t user, ValueId condition) const noexcept
        {
            if (auto direct = singleBitAndOf(user, condition))
                return direct;
            if (auto wrapped = wrappedBitTestOf(user, condition))
                return wrapped;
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

        /// The shift by a constant defining @p value, when it may fold into @p user, a root of @p kind, as
        /// its shifted-register operand: the shift and its amount.
        [[nodiscard]] std::optional<Match> shiftedOperandOf(uint32_t user,
                                                            ValueId value,
                                                            ShiftRoots kind) const
        {
            auto const definition = definitionOf(value);
            if (!definition)
                return std::nullopt;
            auto const shift = foldableShiftOf(_function.instruction(*definition).operation);
            if (!shift || (shift->roots == ShiftRoots::Logical && kind != ShiftRoots::Logical)
                || !foldable(user, value, std::array { shift->operation }))
                return std::nullopt;
            auto const amount = operandsOf(*definition)[1];
            if (!constantOf(amount))
                return std::nullopt;
            return Match { .folded = { definition }, .immediates = { amount } };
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
                case Pattern::RhsNonZeroConstant:
                    if (constantOf(operands[1]).value_or(0) == 0)
                        return std::nullopt;
                    return Match { .immediates = { operands[1] } };
                case Pattern::RhsShiftedRegister: {
                    auto const root = std::ranges::find(
                        ShiftedRegisterRootTable, instruction.operation, &ShiftedRegisterRoot::root);
                    if (root == ShiftedRegisterRootTable.end())
                        return std::nullopt; // uncovered(shifted-register-row-without-root)
                    if (auto match = shiftedOperandOf(index, operands[1], root->kind))
                        return match;
                    if (root->side == ShiftedSide::Either)
                        return shiftedOperandOf(index, operands[0], root->kind);
                    return std::nullopt;
                }
                case Pattern::MultiplyAccumulate: return multiplyAccumulateOf(index, operands);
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
                case Pattern::FunctionEntry:
                    if (isAtFunctionEntry(index))
                        return Match {};
                    return std::nullopt;
                case Pattern::RegisterOffsetAccess: {
                    // The pointer an unclamped check of offset 0 forms is base + index + size, which the
                    // access takes back by −size; [base, index] is the same address in one instruction. A
                    // check is unclamped with the Spectre guard off, or where it needs no select.
                    // GuardedUseTable: an access's pointer comes from its guard, through guardAddress only.
                    auto const check = definitionOf(operands[0]);
                    Require(check.has_value());
                    auto const operation = _function.instruction(*check).operation;
                    if ((operation != Operation::CheckMemory && operation != Operation::CheckMemoryContained)
                        || spectreOf(operation) != SpectreGuard::Disabled || immediatesOf(*check)[1] != 0
                        || _uses[std::to_underlying(operands[0])] != 1 || _blockOf[*check] != _blockOf[index])
                        return std::nullopt;
                    return Match { .address = check };
                }
                case Pattern::GuardPageAccess: {
                    // The guard-page guards are the operations whose rows emit GuardPageAddress, or steps
                    // that bind a guarded address.
                    auto const guard = definitionOf(operands[0]);
                    Require(guard.has_value()); // GuardedUseTable, as RegisterOffsetAccess's
                    auto const& range =
                        _ranges[static_cast<std::size_t>(_function.instruction(*guard).operation)];
                    if (range.begin == range.end || !leavesGuardPageAddress(_table[range.end - 1].emitter))
                        return std::nullopt;
                    return Match {};
                }
                case Pattern::ZeroExtendedI32Operand:
                    if (!isAlwaysWWrittenI32(operands[0]))
                        return std::nullopt;
                    return Match {};
                case Pattern::SplatOperand:
                    return splatOperandOf(index).transform(
                        [](auto const& splat) { return Match { .folded = { splat.first } }; });
                case Pattern::NarrowI64Operand:
                    if (intermediate::knownBitsOf(_function, _definition, operands[0]).maximum
                        > std::numeric_limits<uint32_t>::max())
                        return std::nullopt;
                    return Match {};
                case Pattern::HighHalfOperand:
                    return highHalfOf(index).transform(
                        [](auto const& high) { return Match { .folded = { high.first } }; });
                case Pattern::ShuffleOfShuffle:
                    return innerShuffleOf(index).transform(
                        [](uint32_t inner) { return Match { .folded = { inner } }; });
                case Pattern::CheckedOnlyFrame:
                    if (_frameAccounting != intermediate::FrameAccounting::CheckedOnly)
                        return std::nullopt;
                    return Match {};
                case Pattern::IntoTailCall:
                    if (!tailCallTakingTheReleaseAfter(index))
                        return std::nullopt;
                    return Match {};
                case Pattern::ZeroSecondHigh:
                    if (constantOf(operands[3]) != uint64_t { 0 })
                        return std::nullopt;
                    return Match { .immediates = { operands[3] } };
            }
            return std::nullopt; // uncovered(pattern-without-case)
        }

        /// The step countdown the direct tail call at @p index, leaving @p pending of its frame's release to
        /// the callee's tail entry, hands that entry (TailCountdown): none (an Immediate) where it leaves
        /// none (NoPendingRelease); else the live one's register (liveCountdownAt()), or the stored one
        /// loaded, which a tail call finds stored (the translation stores it before the call's checks).
        [[nodiscard]] MachineOperand tailCountdown(uint32_t index, int64_t pending)
        {
            if (pending == NoPendingRelease)
                return immediate(0);
            auto const live = liveCountdownAt(index);
            switch (live.source)
            {
                case LiveCountdown::Source::Value: return _writer.use(registerOf(live.value));
                case LiveCountdown::Source::Entry:
                    Require(_entryCountdown.has_value()); // tailCallsHandTheEntryCountdown() saw this call
                    return _writer.use(*_entryCountdown);
                case LiveCountdown::Source::Stored: break;
            }
            auto const stored = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdrX, { _writer.def(stored), stateAt(ExecutionStateField::StepsLeft) });
            return _writer.use(stored);
        }

        /// Whether the instruction at @p index, an entry poll or a frame charge (Require: in the entry
        /// block), is where the prologue runs it: the FunctionEntry poll first in the entry block, the charge
        /// first or right after that poll.
        [[nodiscard]] bool isAtFunctionEntry(uint32_t index) const noexcept
        {
            auto const isEntryPoll = [this](uint32_t candidate) {
                auto const& instruction = _function.instruction(candidate);
                return instruction.operation == Operation::PollStored
                       && static_cast<runtime::PollSite>(_function.immediates(instruction.immediates)[0])
                              == runtime::PollSite::FunctionEntry;
            };
            // The translator emits the entry poll and the frame charge in the entry block only.
            ISOLINE_INVARIANT(_blockOf[index] == 0);
            auto const& instructions = _function.block(BlockId { 0 }).instructions;
            auto const position = _position[index];
            if (_function.instruction(index).operation == Operation::PollStored)
                return position == 0 && isEntryPoll(index);
            return position == 0 || (position == 1 && isEntryPoll(instructions[0]));
        }

        /// The load of the step countdown the FunctionEntry poll's register stands in for (EntryCountdown):
        /// the entry block's first, when that poll opens the block and only the frame's charge and other
        /// context loads come between them.
        [[nodiscard]] std::optional<uint32_t> entryCountdownLoad() const noexcept
        {
            auto const instructions = std::span { _function.block(BlockId { 0 }).instructions };
            if (instructions.empty()
                || _function.instruction(instructions[0]).operation != Operation::PollStored
                || !isAtFunctionEntry(instructions[0]))
                return std::nullopt;
            auto const isBetween = [&](uint32_t index) {
                auto const operation = _function.instruction(index).operation;
                return operation == Operation::EnterFrame
                       || (operation == Operation::LoadContext
                           && ContextValueTable[immediatesOf(index)[0]].value
                                  != intermediate::ContextValue::StepCountdown);
            };
            // The block ends in a terminator, which comes between nothing: the search stops before its end.
            auto const rest = instructions.subspan(1);
            auto const load = std::ranges::find_if_not(rest, isBetween);
            ISOLINE_INVARIANT(load != rest.end());
            if (_function.instruction(*load).operation != Operation::LoadContext)
                return std::nullopt;
            return *load;
        }

        /// The comparison kinds an integer comparison's rows emit, and ref.is_null's, whose flags are its
        /// kind byte's test (emitFlags()): what a branch or a trap folds.
        static constexpr auto IntegerComparisons = std::to_array({ EmitterKind::CompareZero,
                                                                   EmitterKind::CompareImmediate,
                                                                   EmitterKind::Compare,
                                                                   EmitterKind::RefIsNull });

        /// The comparison kind a float comparison's rows emit.
        static constexpr auto FloatComparisons = std::to_array({ EmitterKind::FloatCompare });

        /// Every comparison kind.
        static constexpr auto EveryComparison = std::to_array({ EmitterKind::CompareZero,
                                                                EmitterKind::CompareImmediate,
                                                                EmitterKind::Compare,
                                                                EmitterKind::FloatCompare });

        /// The match of a MultiplyAccumulate row at @p index, of @p operands: the single-use mul it folds,
        /// the second operand where it may be (madd or msub), else the first of a commuting root (madd).
        [[nodiscard]] std::optional<Match> multiplyAccumulateOf(uint32_t index,
                                                                std::span<ValueId const> operands) const
        {
            auto const operation = _function.instruction(index).operation;
            for (auto const& root: MultiplyAccumulateTable)
            {
                if (root.root != operation)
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
                    if (auto polled = poll(index); !polled)
                        return polled;
                    if (_coverage[index] == Coverage::Folded)
                        continue;
                    auto const [row, match] = rowFor(index);
                    _rows[index] = row;
                    if (storesZero(index))
                        ++_foldedUses[std::to_underlying(operandsOf(index)[1])];
                    for (auto const folded: match.folded)
                        if (folded)
                            _coverage[*folded] = Coverage::Folded;
                    for (auto const constant: match.immediates)
                        if (constant)
                            ++_foldedUses[std::to_underlying(*constant)];
                    if (match.address)
                        _coverage[*match.address] = Coverage::AddressFolded;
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
                    _machine.createVirtualRegister(machine::registerClassOf(_function.typeOf(value)),
                                                   machine::valueWidthOf(_function.typeOf(value))));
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
            auto const reg = _machine.createVirtualRegister(machine::registerClassOf(instruction.type),
                                                            machine::valueWidthOf(instruction.type));
            bind(_function.operands(instruction.results)[0], reg);
            return reg;
        }

        /// The use of @p value's register.
        [[nodiscard]] MachineOperand use(ValueId value) { return _writer.use(registerOf(value)); }

        // --- Emission
        // -----------------------------------------------------------------------------------------

        [[nodiscard]] std::expected<void, CompileError> emit()
        {
            emitEntry();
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
                _writer.trapsStore(std::nullopt); // what a TrapCountdown names ends with its block
                _checkedAccesses.clear();
                if (auto const dominator = dominators.immediateDominator(id))
                    _checkedAccesses = exits[std::to_underlying(*dominator)];
                auto parameters = std::pmr::vector<VirtualRegister> { &_memory };
                for (auto const parameter: _function.operands(_function.block(id).parameters))
                    parameters.push_back(registerOf(parameter));
                if (block != 0)
                    _machine.setParameters(blockOf(id), parameters);
                for (auto const parameter: _function.operands(_function.block(id).parameters))
                    makeBoundsLess(parameter);
                for (auto const index: _function.block(id).instructions)
                {
                    if (auto polled = poll(index); !polled)
                        return polled;
                    if (endsTrapCountdown(index))
                        _writer.trapsStore(std::nullopt);
                    if (_coverage[index] == Coverage::Folded || isFoldedConstant(index))
                        continue;
                    auto const& row = _table[_rows[index]];
                    ++_statistics.hits[static_cast<std::size_t>(row.row)];
                    if (row.emitter.kind == EmitterKind::Unlowered)
                        // uncovered-begin(no-unlowered-row-on-arm64)
                        return std::unexpected { CompileError {
                            .code = CompileErrorCode::UnsupportedFeature,
                            .feature = static_cast<Feature>(row.emitter.parameter),
                            .function = _context.codeIndex } };
                    // uncovered-end(no-unlowered-row-on-arm64)
                    // A call or throw that is a safepoint (P5b Decisions D15, D16): its site recorded for the
                    // stack maps, with its roots; one with exception edges clobbers every register, so that
                    // every value its landing pads read waits in a slot (machine::EdgeKind::Exceptional).
                    auto const safepoint = _function.safepointOf(_function.instruction(index));
                    _callClobbers = safepoint && safepoint->edgeCount != 0
                                        ? machine::ClobberScope::Everything
                                        : machine::ClobberScope::Unpreserved;
                    auto const before = _machine.instructionCount();
                    emitRow(row, index);
                    _callClobbers = machine::ClobberScope::Unpreserved;
                    if (safepoint)
                        recordSafepoint(index, *safepoint, before);
                    noteUpperHalves(index, before);
                    for (auto const result: _function.operands(_function.instruction(index).results))
                        makeBoundsLess(result);
                }
                exits[block] = _checkedAccesses;
            }
            return {};
        }

        /// Records the safepoint @p safepoint of instruction @p index, just selected, whose machine
        /// instructions start at @p first: the one call of compiled code among them (CallDirect,
        /// CallDispatched) is a call's site, the stub call (CallStub) a throw's, a wait's or an allocation's;
        /// its roots are its references' registers, which the allocator keeps in root cells.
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
                // A landing pad is its edge's alone, the unwinder's way in: where the passes left the edge
                // to a block with other predecessors (a pad that only forwarded, threaded away), a split
                // block of its own is the pad.
                auto const destination = blockOf(target.block);
                auto pad = destination;
                auto padArguments = std::span<VirtualRegister const> { passed };
                if (_predecessors[std::to_underlying(target.block)] > 1)
                // uncovered-begin(pad-not-alone)
                {
                    pad = _machine.createBlock(intermediate::Hotness::Cold);
                    _machine.setEdges(
                        pad, std::array { machine::EdgeTo { .target = destination, .arguments = passed } });
                    std::ignore =
                        _machine.append(pad, opcodeOf(Mnemonic::B), std::array { labelOf(destination) });
                    padArguments = {};
                }
                // uncovered-end(pad-not-alone)
                edges.push_back(machine::EdgeTo {
                    .target = pad, .arguments = padArguments, .kind = machine::EdgeKind::Exceptional });
            }
        }

        /// A context value's load: an execution-state field through x28, or a word of memory 0's
        /// view, two adjacent ones by one ldp (viewLoadPairedWith()).
        void emitLoadContext(uint32_t index)
        {
            if (index == _entryCountdownLoad)
                return; // emitEntry() bound it to the entry poll's countdown
            auto const& context = ContextValueTable[immediatesOf(index)[0]];
            if (context.state)
            {
                _writer.emit(Mnemonic::LdrX, { _writer.def(resultOf(index)), stateAt(*context.state) });
                return;
            }
            if (index == _pairedViewLoad)
                return; // the load before it read both of the view's words (viewLoadPairedWith())
            auto const view = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdrX, { _writer.def(view), contextAt(InstanceContextField::Memory0) });
            auto const offset = static_cast<int64_t>(layoutOf(context.view).offset);
            if (auto const next = viewLoadPairedWith(index))
            {
                // Both words of the view by one ldp: this load's, then the next one's, right above it.
                _writer.emit(
                    Mnemonic::LdpX,
                    { _writer.def(resultOf(index)), _writer.def(resultOf(*next)), _writer.at(view, offset) });
                _pairedViewLoad = next;
                return;
            }
            _writer.emit(Mnemonic::LdrX, { _writer.def(resultOf(index)), _writer.at(view, offset) });
        }

        /// checkTable of the table its immediate names: its view's data and size by one ldp, then the guard.
        void emitCheckTable(uint32_t index)
        {
            auto const operands = operandsOf(index);
            auto const immediates = immediatesOf(index);
            auto const view = tableViewOf(immediates[0]);
            // The view's data and size, adjacent words, by one ldp.
            static_assert(layoutOf(TableViewField::Size).offset == layoutOf(TableViewField::Data).offset + 8
                              && layoutOf(TableViewField::Data).size == 8
                              && layoutOf(TableViewField::Size).size == 8,
                          "a table view's data and size are one pair of words");
            auto const data = _writer.create(RegisterClass::General);
            auto const size = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdpX,
                         { _writer.def(data),
                           _writer.def(size),
                           _writer.at(view, static_cast<int64_t>(layoutOf(TableViewField::Data).offset)) });
            define(index,
                   checkTable(_writer,
                              TableCheck { .index = registerOf(operands[0]),
                                           .indexType = _function.typeOf(operands[0]),
                                           .indexHighHalf = indexHighHalfOf(operands[0]),
                                           .data = data,
                                           .size = size,
                                           .code = static_cast<runtime::TrapCode>(immediates[1]),
                                           .spectre = _context.config.spectre,
                                           .barrier = _context.config.speculationBarrier }));
        }

        /// Whether @p reference is non-null at the instruction at @p index: a trapIf on its ref.is_null (as
        /// ref.as_non_null makes) comes before it, in its block or, while a block has only one incoming edge,
        /// in the block it comes from; or such a block ends in a branch on its ref.is_null (as br_on_null
        /// makes) whose zero edge is that one edge. A Ref is a value: what one test ruled out stays ruled
        /// out.
        [[nodiscard]] bool isKnownNonNull(ValueId reference, uint32_t index) const noexcept
        {
            auto const testsIt = [&](ValueId condition) {
                auto const definition = definitionOf(condition);
                return definition && _function.instruction(*definition).operation == Operation::RefIsNull
                       && operandsOf(*definition)[0] == reference;
            };
            auto block = _blockOf[index];
            auto end = std::size_t { _position[index] };
            for ([[maybe_unused]] auto const step: std::views::iota(uint32_t { 0 }, _function.blockCount()))
            {
                for (auto const at: std::span { _function.block(BlockId { block }).instructions }.first(end))
                    if (_function.instruction(at).operation == Operation::TrapIf
                        && testsIt(operandsOf(at)[0]))
                        return true;
                auto const from = _onlyPredecessor[block];
                if (from == intermediate::Unnumbered)
                    return false;
                auto const& instructions = _function.block(BlockId { from }).instructions;
                auto const& terminator = _function.instruction(instructions.back());
                if (terminator.operation == Operation::Branch
                    && testsIt(_function.operands(terminator.operands)[0]))
                {
                    auto const targets = _function.targets(terminator);
                    if (std::to_underlying(targets[1].block) == block
                        && std::to_underlying(targets[0].block) != block)
                        return true;
                }
                block = from;
                end = instructions.size();
            }
            // A cycle of single edges, which no reachable block is on.
            return false; // uncovered(single-edge-cycle)
        }

        /// The load of a word of memory 0's view right after the one at @p index, itself one, of the word
        /// right above its own, which one ldp then reads with it: the translation loads the view's context
        /// values one after another, in the view's order (Translation::loadContext()).
        [[nodiscard]] std::optional<uint32_t> viewLoadPairedWith(uint32_t index) const noexcept
        {
            auto const instructions = std::span { _function.block(BlockId { _blockOf[index] }).instructions };
            auto const position = std::size_t { _position[index] } + 1;
            if (position >= instructions.size())
                return std::nullopt; // uncovered(view-load-ends-no-block)
            auto const next = instructions[position];
            if (_function.instruction(next).operation != Operation::LoadContext)
                return std::nullopt;
            auto const& own = ContextValueTable[immediatesOf(index)[0]];
            auto const& other = ContextValueTable[immediatesOf(next)[0]];
            if (other.state || layoutOf(other.view).offset != layoutOf(own.view).offset + 8)
                return std::nullopt;
            return next;
        }

        /// The live step countdown at the instruction at @p index, where a tail call there finds it in a
        /// register (liveCountdownAt()).
        struct LiveCountdown
        {
            /// Where it is.
            enum class Source : uint8_t
            {
                Stored, ///< Only in the execution state, which holds it where a tail call is.
                Value,  ///< In value's register.
                Entry,  ///< Where the FunctionEntry poll left it (EntryCountdown), as no load of it took it.
            };
            Source source = Source::Stored; ///< Where it is.
            ValueId value {};               ///< Source::Value's value.
        };

        /// The live step countdown at the instruction at @p index: what the latest instruction before it that
        /// changes, stores or reloads it (endsTrapCountdown()) made live, searched back through its block
        /// and, while a block has only one incoming edge, through the block it comes from (which dominates
        /// it, so that its values are this one's; one the edge passes as a parameter is the same countdown);
        /// or the FunctionEntry poll's, reached at the prologue's. Only the stored one past a call, which
        /// leaves the state holding the callee's countdown until a reload, past any other pollStored, which
        /// charges the stored countdown, or at a merge.
        [[nodiscard]] LiveCountdown liveCountdownAt(uint32_t index) const noexcept
        {
            using Source = LiveCountdown::Source;
            auto block = _blockOf[index];
            auto end = std::size_t { _position[index] };
            for ([[maybe_unused]] auto const step: std::views::iota(uint32_t { 0 }, _function.blockCount()))
            {
                auto const instructions =
                    std::span { _function.block(BlockId { block }).instructions }.first(end);
                for (auto const at: instructions | std::views::reverse)
                {
                    auto const& instruction = _function.instruction(at);
                    auto const isCountdown = [&] {
                        return _function.immediates(instruction.immediates)[0]
                               == std::to_underlying(intermediate::ContextValue::StepCountdown);
                    };
                    switch (intermediate::countdownRuleOf(instruction.operation))
                    {
                        // uncovered-begin(tail-countdown-unstored)
                        case intermediate::CountdownRule::Changes:
                            return { .source = Source::Value,
                                     .value = _function.operands(instruction.results)[0] };
                        // uncovered-end(tail-countdown-unstored)
                        case intermediate::CountdownRule::Stores:
                            if (isCountdown())
                                return { .source = Source::Value,
                                         .value = _function.operands(instruction.operands)[0] };
                            break; // uncovered(store-of-another-context-value)
                        case intermediate::CountdownRule::Reloads:
                            if (isCountdown())
                                return { .source = Source::Value,
                                         .value = _function.operands(instruction.results)[0] };
                            break;
                        case intermediate::CountdownRule::FollowsStored:
                            return { .source = Source::Value,
                                     .value = _function.operands(instruction.results)[0] };
                        case intermediate::CountdownRule::ReadsStored:
                            if (block == 0 && _position[at] == 0 && isAtFunctionEntry(at))
                                return { .source = Source::Entry };
                            return {}; // uncovered(stored-poll-only-at-entry)
                        case intermediate::CountdownRule::Call: return {};
                        case intermediate::CountdownRule::Neutral:
                        case intermediate::CountdownRule::TrapSite:
                        case intermediate::CountdownRule::TrapsStore: break;
                    }
                }
                block = _onlyPredecessor[block];
                if (block == intermediate::Unnumbered)
                    return {};
                end = _function.block(BlockId { block }).instructions.size();
            }
            // A cycle of single edges, which no reachable block is on.
            return {}; // uncovered(single-edge-cycle)
        }

        /// Whether a tail call of the function hands its callee the countdown the FunctionEntry poll
        /// left (LiveCountdown::Source::Entry), which the entry then copies out of EntryCountdown.
        [[nodiscard]] bool tailCallsHandTheEntryCountdown() const noexcept
        {
            for (auto const index: std::views::iota(uint32_t { 0 }, _function.instructionCount()))
                if (intermediate::releasesFrameFirst(_function.instruction(index).operation)
                    && liveCountdownAt(index).source == LiveCountdown::Source::Entry)
                    return true;
            return false;
        }

        /// Whether instruction @p index ends what a TrapCountdown named to the trap sites after it: a poll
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

        /// The entry block: Pseudo::Entry, which the prologue reads; the result area's pointer (x8) when the
        /// results need one, then each argument, copied out of the register the internal convention passes it
        /// in or loaded from the caller's stack; then a b into the function's first block with them.
        void emitEntry()
        {
            auto const entry = _machine.createBlock(intermediate::Hotness::Normal);
            _writer.moveTo(entry);
            auto const parameters = _function.operands(_function.block(BlockId { 0 }).parameters);
            auto parameterTypes = std::pmr::vector<Type> { &_memory };
            for (auto const parameter: parameters)
                parameterTypes.push_back(_function.typeOf(parameter));
            auto const assignment = machine::assignCall(_internal, parameterTypes, _resultTypes, _memory);
            // The stack arguments' bytes, which the function pops as it returns or tail-calls (Callee).
            auto entryOperands = std::pmr::vector<MachineOperand>(3, immediate(0), &_memory);
            if (assignment.arguments.memoryBytes != 0)
                entryOperands.push_back(immediate(static_cast<int64_t>(assignment.arguments.memoryBytes)));
            _entryInstruction = _writer.append(Pseudo::Entry, entryOperands);
            auto const copyIn = [&](PhysicalRegister incoming,
                                    RegisterClass registerClass,
                                    machine::ValueWidth width = machine::ValueWidth::Word) {
                auto const reg = _machine.createVirtualRegister(registerClass, width);
                auto const source = MachineOperand { machine::RegisterOperand {
                    .name = machine::RegisterName::of(incoming), .role = machine::OperandRole::Use } };
                if (width == machine::ValueWidth::Vector)
                    _writer.emit(Mnemonic::OrrSixteenBytes, { _writer.def(reg), source, source });
                else if (registerClass == RegisterClass::Float)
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
            // The countdown the FunctionEntry poll left in EntryCountdown, first, before any copy may reuse
            // the register: the body's load of it is that copy.
            _entryCountdownLoad = entryCountdownLoad();
            if (_entryCountdownLoad)
                define(*_entryCountdownLoad, copyIn(physical(EntryCountdown), RegisterClass::General));
            else if (tailCallsHandTheEntryCountdown())
                _entryCountdown = copyIn(physical(EntryCountdown), RegisterClass::General);
            auto const hidden = assignment.arguments.locations.size() - parameterTypes.size();
            auto arguments = std::pmr::vector<VirtualRegister> { &_memory };
            for (auto const [index, type]: core::views::enumerate(parameterTypes))
            {
                auto const& location =
                    assignment.arguments.locations[hidden + static_cast<std::size_t>(index)];
                auto const registerClass = machine::registerClassOf(type);
                auto const width = machine::valueWidthOf(type);
                if (auto const* incoming = std::get_if<PhysicalRegister>(&location))
                {
                    arguments.push_back(copyIn(*incoming, registerClass, width));
                    continue;
                }
                auto const reg = _machine.createVirtualRegister(registerClass, width);
                auto const loadPseudo = [&] {
                    if (width == machine::ValueWidth::Vector)
                        return Pseudo::LoadIncomingVector;
                    if (registerClass == RegisterClass::Float)
                        return Pseudo::LoadIncomingFloat;
                    return Pseudo::LoadIncomingGeneral;
                }();
                _writer.emit(
                    loadPseudo,
                    { _writer.def(reg),
                      immediate(static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)) });
                arguments.push_back(reg);
            }
            auto const first = blockOf(BlockId { 0 });
            for (auto const [index, parameter]: core::views::enumerate(parameters))
                bind(parameter, arguments[static_cast<std::size_t>(index)]);
            _machine.setEdges(_writer.block(), std::array { machine::EdgeTo { .target = first } });
            _writer.emit(Mnemonic::B, { labelOf(first) });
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

        /// For each target of the terminator at @p index, the position of the target whose edge it takes: its
        /// own, or for a switch the first target to the same block with the same arguments. A jump table
        /// names a target once per entry, and 65'520 entries to two blocks are two edges, not 65'520: one
        /// split block each where the edge is critical, one set of edge moves.
        [[nodiscard]] std::pmr::vector<std::size_t> edgeLeadersOf(
            uint32_t index, std::span<intermediate::BranchTarget const> targets)
        {
            auto leaders = std::pmr::vector<std::size_t> { &_memory };
            leaders.reserve(targets.size());
            auto const grouped = _function.instruction(index).operation == Operation::Switch;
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
            // Each edge's arguments, alive until setEdges() has taken them: one per leader.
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
                for (auto const value: _function.operands(target.arguments))
                    passed.push_back(registerOf(value));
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
            if (edgeCall)
                appendExceptionEdges(*edgeCall, edges, arguments);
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
                case EmitterKind::RefIsNull:
                    // A null's kind byte is 0 (the RefIsNull emitter's tst): eq when it is null.
                    emitRefKindTest(operands[0]);
                    return ConditionCode::Equal;
                // uncovered-begin(flags-of-a-non-comparison)
                case EmitterKind::Nothing:
                case EmitterKind::SameRegister:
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
                case EmitterKind::CarryChain:
                case EmitterKind::WideProduct:
                case EmitterKind::ShiftImmediate:
                case EmitterKind::RotateLeft:
                case EmitterKind::RotateImmediate:
                case EmitterKind::Move:
                case EmitterKind::Extend:
                case EmitterKind::Divide:
                case EmitterKind::Remainder:
                case EmitterKind::DivideByConstant:
                case EmitterKind::TruncateChecked:
                case EmitterKind::CopySign:
                case EmitterKind::CanonicalizeNan:
                case EmitterKind::Select:
                case EmitterKind::CompareSelect:
                case EmitterKind::Jump:
                case EmitterKind::Branch:
                case EmitterKind::BitTestBranch:
                case EmitterKind::ZeroTestBranch:
                case EmitterKind::CompareBranch:
                case EmitterKind::LoadContext:
                case EmitterKind::StoreContext:
                case EmitterKind::TrapCountdown:
                case EmitterKind::CountdownPastEntry:
                case EmitterKind::InterruptFlagAddress:
                case EmitterKind::Poll:
                case EmitterKind::PollCountdown:
                case EmitterKind::PollStored:
                case EmitterKind::EntryPoll:
                case EmitterKind::EnterFrame:
                case EmitterKind::EntryCharge:
                case EmitterKind::LeaveFrame:
                case EmitterKind::Call:
                case EmitterKind::CallImport:
                case EmitterKind::CallStub:
                case EmitterKind::TrapIf:
                case EmitterKind::CheckMemory:
                case EmitterKind::GuardAddress:
                case EmitterKind::InBoundsAddress:
                case EmitterKind::GuardPageAddress:
                case EmitterKind::Steps:
                case EmitterKind::Load:
                case EmitterKind::Store:
                case EmitterKind::MemoryBase:
                case EmitterKind::MemoryBound:
                case EmitterKind::CheckTable:
                case EmitterKind::LoadTableElement:
                case EmitterKind::StoreTableElement:
                case EmitterKind::TableSize:
                case EmitterKind::LoadTableRow:
                case EmitterKind::LoadDispatchType:
                case EmitterKind::CheckFunctionReference:
                case EmitterKind::TypeId:
                case EmitterKind::RefNull:
                case EmitterKind::RefFunc:
                case EmitterKind::LoadGlobal:
                case EmitterKind::StoreGlobal:
                case EmitterKind::CallIndirect:
                case EmitterKind::CheckAlignment:
                case EmitterKind::AtomicLoad:
                case EmitterKind::AtomicStore:
                case EmitterKind::AtomicReadModifyWrite:
                case EmitterKind::AtomicCompareExchange:
                case EmitterKind::Fence:
                case EmitterKind::SharedMemorySize:
                case EmitterKind::SwappedBinary:
                case EmitterKind::ByLaneZero:
                case EmitterKind::HighHalf:
                case EmitterKind::VectorShiftImmediate:
                case EmitterKind::VectorSequence:
                case EmitterKind::CanonicalizeNanVector:
                case EmitterKind::VectorConstant:
                case EmitterKind::VectorLoad:
                case EmitterKind::LaneLoad:
                case EmitterKind::LaneStore:
                case EmitterKind::ExtractLane:
                case EmitterKind::ReplaceLane:
                case EmitterKind::Shuffle:
                case EmitterKind::Switch:
                case EmitterKind::Return:
                case EmitterKind::Trap:
                case EmitterKind::TailCall:
                case EmitterKind::TailCallIndirect:
                case EmitterKind::CaughtValue:
                case EmitterKind::Throw:
                case EmitterKind::ThrowReference:
                case EmitterKind::HeapBase:
                case EmitterKind::LoadField:
                case EmitterKind::StoreField:
                case EmitterKind::ArrayLength:
                case EmitterKind::CheckArrayIndex:
                case EmitterKind::TestCast:
                case EmitterKind::AllocateObject:
                case EmitterKind::ReserveObject:
                case EmitterKind::BulkArray:
                case EmitterKind::CopyArrayInline:
                case EmitterKind::RefEq:
                case EmitterKind::RefI31:
                case EmitterKind::I31Get:
                case EmitterKind::ConvertView:
                case EmitterKind::Unlowered:
                    // Only a comparison's row folds into a branch or a select (the Into patterns).
                    Require(false);
                    break;
                    // uncovered-end(flags-of-a-non-comparison)
            }
            return emitter.condition;
        }

        /// Emits a CarryChain row at @p index (i64.add128, i64.sub128): the low halves' flag-setting form,
        /// then the high halves' carrying one. The high halves are read after the low result is written: each
        /// is a use of the second instruction, so the allocator keeps it out of the low result's register. A
        /// second high half of constant 0 (ZeroSecondHigh: a 64-bit addend widened) is xzr.
        void emitCarryChain(uint32_t index, Emission const& emitter, std::span<ValueId const> operands)
        {
            auto const halves =
                std::array { _writer.create(RegisterClass::General), _writer.create(RegisterClass::General) };
            _writer.emit(emitter.form, { _writer.def(halves[0]), use(operands[0]), use(operands[2]) });
            auto const high = _table[_rows[index]].pattern == Pattern::ZeroSecondHigh
                                  ? zeroRegister(machine::OperandRole::Use)
                                  : use(operands[3]);
            _writer.emit(emitter.alternate, { _writer.def(halves[1]), use(operands[1]), high });
            defineAll(index, halves);
        }

        /// Emits a multiply-accumulate row at @p index: the folded mul is the second operand where it may be
        /// (matches() tries it first), else the first; the other operand is the addend.
        void emitMultiplyAccumulate(uint32_t index,
                                    Emission const& emitter,
                                    std::span<ValueId const> operands)
        {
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

        /// @p emitter's form of the instruction at @p index, of @p operands at @p width, with its folded
        /// shift as the shifted-register operand: the second operand where it is the shift, else the first
        /// (RhsShiftedRegister matched one of them).
        void emitShiftedRegister(uint32_t index,
                                 Emission const& emitter,
                                 std::span<ValueId const> operands,
                                 OperandWidth width)
        {
            // The shift is the second operand where it may be (matches() tries it first), else the first.
            auto const second = definitionOf(operands[1]);
            auto const isSecond = second && _coverage[*second] == Coverage::Folded;
            auto const shift = foldedAt(index, isSecond ? 1 : 0);
            auto const shiftOperands = operandsOf(shift);
            auto const folded = *foldableShiftOf(_function.instruction(shift).operation);
            auto const bits = bitsOf(width);
            auto const amount = *constantOf(shiftOperands[1]) & (bits - 1);
            auto const encoded = folded.amount == ShiftAmount::Negated ? (bits - amount) % bits : amount;
            _writer.emit(emitter.form,
                         { _writer.def(resultOf(index)),
                           use(operands[isSecond ? 0 : 1]),
                           use(shiftOperands[0]),
                           immediate(folded.shiftType),
                           immediate(static_cast<int64_t>(encoded)) });
        }

        /// @p emitter's extract of the instruction at @p index's first operand with itself, rotating it by
        /// its constant second operand at @p width in the emitter's direction.
        void emitRotateImmediate(uint32_t index,
                                 Emission const& emitter,
                                 std::span<ValueId const> operands,
                                 OperandWidth width)
        {
            // extr of a register with itself by #k is ror #k; Wasm masks the amount to the width, and rotl by
            // k is ror by (w - k) mod w.
            auto const bits = bitsOf(width);
            auto const amount = static_cast<uint32_t>(*constantOf(operands[1]) & (bits - 1));
            auto const isLeft = static_cast<ShiftDirection>(emitter.parameter) == ShiftDirection::Left;
            _writer.emit(emitter.form,
                         { _writer.def(resultOf(index)),
                           use(operands[0]),
                           use(operands[0]),
                           immediate(isLeft ? (bits - amount) % bits : amount) });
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
            auto const type = static_cast<std::size_t>(_function.instruction(index).type);
            Require(type < SelectFormTable.size());
            auto const form = SelectFormTable[type].form;
            if (form == Mnemonic::BslSixteenBytes)
            {
                // No conditional select of a q: the condition's mask (csetm, every bit of it), in every lane,
                // selects the first operand's bits where it is set and the second's where not.
                auto const inverted = inverse(condition);
                Require(inverted.has_value()); // no select's condition is al or nv
                auto const mask = _writer.create(RegisterClass::General);
                _writer.emit(Mnemonic::CsinvX,
                             { _writer.def(mask),
                               zeroRegister(machine::OperandRole::Use),
                               zeroRegister(machine::OperandRole::Use),
                               conditionOperand(*inverted) });
                auto const result = resultOf(index);
                _writer.emit(Mnemonic::DupGeneralTwoDoublewords, { _writer.def(result), _writer.use(mask) });
                _writer.emit(form, { _writer.useDef(result), use(operands[0]), use(operands[1]) });
                return;
            }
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
            ISOLINE_INVARIANT(definition.has_value() && _coverage[*definition] == Coverage::Folded);
            return *definition;
        }

        // --- Frames, calls and traps (P6 Task 9)
        // ---------------------------------------------------------------------------------------------

        /// The operands of a call's results and arguments, from @p first on.
        [[nodiscard]] std::pmr::vector<CallValue> callArguments(uint32_t index, std::size_t first)
        {
            auto values = std::pmr::vector<CallValue> { &_memory };
            for (auto const value: ownOperandsOf(index).subspan(first))
                values.push_back(CallValue { .reg = registerOf(value), .type = _function.typeOf(value) });
            return values;
        }

        /// The types of the instruction at @p index's results.
        [[nodiscard]] std::pmr::vector<Type> resultTypesOf(uint32_t index) const
        {
            auto types = std::pmr::vector<Type> { &_memory };
            for (auto const value: _function.operands(_function.instruction(index).results))
                types.push_back(_function.typeOf(value));
            return types;
        }

        /// Binds the result of the instruction at @p index to @p reg.
        void define(uint32_t index, VirtualRegister reg)
        {
            bind(_function.operands(_function.instruction(index).results)[0], reg);
        }

        /// Binds each result of the instruction at @p index to its register of @p registers.
        void defineAll(uint32_t index, std::span<VirtualRegister const> registers)
        {
            for (auto const [position, value]:
                 core::views::enumerate(_function.operands(_function.instruction(index).results)))
                bind(value, registers[static_cast<std::size_t>(position)]);
        }

        /// The flags of a ref.is_null of @p reference: tst of its kind byte (ands into the zero register), eq
        /// when it is null.
        void emitRefKindTest(ValueId reference)
        {
            static_assert(std::to_underlying(runtime::RefKind::Null) == 0, "a null Ref's kind byte is 0");
            _writer.emit(Mnemonic::AndsImmediateX,
                         { zeroRegister(machine::OperandRole::Def), use(reference), immediate(0xFF) });
        }

        /// The trap-if pseudo of the IR's trap at @p index, on the flags of its condition: the comparison it
        /// folds (a TrapIfCompare row's), or the condition compared with #0.
        void emitTrapIf(uint32_t index)
        {
            auto const operands = operandsOf(index);
            auto condition = ConditionCode::NotEqual;
            if (_table[_rows[index]].pattern == Pattern::CompareIntoBranch)
                condition = emitFlags(foldedAt(index, 0));
            else
                emitCompareWithZero(Mnemonic::SubsImmediateW, operands[0]);
            auto const code = immediate(static_cast<int64_t>(immediatesOf(index)[0]));
            _writer.emitTrap(Pseudo::TrapIf, { conditionOperand(condition), code });
        }

        /// The poll at @p index, of @p kind (Poll, PollCountdown or PollStored): a register countdown's own
        /// copy, decremented in place, and for Poll the interrupt flag's address, then the site and the
        /// clobbers of the slow path's host call; the countdown left in that copy is the poll's result.
        void emitPoll(uint32_t index, EmitterKind kind, std::span<ValueId const> operands)
        {
            auto pollOperands = std::pmr::vector<MachineOperand> { &_memory };
            auto steps = std::optional<VirtualRegister> {};
            if (kind != EmitterKind::PollStored)
            {
                // The countdown's own register, decremented in place: a copy, so that the operand keeps its
                // value for any other use.
                steps = _writer.create(RegisterClass::General);
                _writer.emit(
                    Mnemonic::OrrX,
                    { _writer.def(*steps), zeroRegister(machine::OperandRole::Use), use(operands[0]) });
                pollOperands.push_back(_writer.useDef(*steps));
                if (kind == EmitterKind::Poll)
                    pollOperands.push_back(use(operands[1]));
            }
            pollOperands.push_back(immediate(static_cast<int64_t>(immediatesOf(index)[0])));
            // Its slow path keeps what the host call would clobber (pollSlowPath()): a loop's values stay in
            // their registers across the poll.
            pollOperands.emplace_back(
                machine::ClobberOperand { .convention = pseudoRows::Safepoint.convention });
            auto const poll = _writer.append(pollPseudoOf(kind), pollOperands);
            _machine.addCallSite(poll, stubOutgoingBytes(1, _memory));
            if (steps)
                define(index, *steps);
        }

        /// One count of FrameCountTable charged (@p sign Charge, trapping CallStackExhausted on a borrow),
        /// only checked (Check: the charge's subs and traps, its stp left out), or given back, by @p
        /// frameCost for the stack values.
        enum class FrameSign : uint8_t
        {
            Release, ///< Given back: an add, which cannot overflow what was charged.
            Charge,  ///< Charged: a subs, trapping on a borrow.
            Check,   ///< Checked: Charge's subs and traps, stored nowhere (FrameAccounting::CheckedOnly).
        };

        void adjustFrameCounts(uint64_t frameCost, FrameSign sign)
        {
            // Both counts are one pair of words (FrameCountPair): one ldp, each adjusted, one stp.
            auto const loaded =
                std::array { _writer.create(RegisterClass::General), _writer.create(RegisterClass::General) };
            _writer.emit(Mnemonic::LdpX,
                         { _writer.def(loaded[0]), _writer.def(loaded[1]), stateAt(FrameCountPair[0]) });
            auto adjustedPair = loaded;
            for (auto const& count: FrameCountTable)
            {
                auto const& forms = CountFormTable[std::to_underlying(count.width)];
                auto const slot = framePairSlotOf(count.field);
                auto const value = loaded[slot];
                auto const amount = count.amount == FrameCountRow::Amount::One ? uint64_t { 1 } : frameCost;
                auto const encoded = encodeArithmeticImmediate(static_cast<int64_t>(amount));
                auto const adjusted = _writer.create(RegisterClass::General);
                auto const discardedFlags = sign != FrameSign::Release;
                if (amount <= Int64Maximum && encoded && encoded->sign == ImmediateSign::AsIs)
                    _writer.emit(discardedFlags ? forms.subtractImmediate : forms.addImmediate,
                                 { _writer.def(adjusted),
                                   _writer.use(value),
                                   immediate(encoded->immediate12),
                                   immediate(encoded->shift == ImmediateShift::Lsl12 ? 1 : 0) });
                else
                {
                    auto const constant = _writer.create(RegisterClass::General);
                    _writer.emit(Pseudo::MoveConstant,
                                 { _writer.def(constant),
                                   immediate(static_cast<int64_t>(amount)),
                                   immediate(std::to_underlying(count.width)) });
                    _writer.emit(discardedFlags ? forms.subtract : forms.add,
                                 { _writer.def(adjusted), _writer.use(value), _writer.use(constant) });
                }
                // A borrow clears C: lo.
                if (sign != FrameSign::Release)
                    _writer.emitTrap(
                        Pseudo::TrapIf,
                        { conditionOperand(ConditionCode::CarryClear),
                          immediate(std::to_underlying(runtime::TrapCode::CallStackExhausted)) });
                adjustedPair[slot] = adjusted;
            }
            if (sign == FrameSign::Check)
                return;
            _writer.emit(
                Mnemonic::StpX,
                { _writer.use(adjustedPair[0]), _writer.use(adjustedPair[1]), stateAt(FrameCountPair[0]) });
        }

        /// @p shape's arguments at their places of @p assignment: each register argument's Use at its
        /// register's position of @p operands, each stack argument stored to the outgoing area. arm64 passes
        /// the result area's pointer in x8, beside the arguments: none shifts.
        void placeArguments(CallShape const& shape,
                            machine::CallAssignment const& assignment,
                            std::pmr::vector<MachineOperand>& operands)
        {
            auto const hidden = assignment.arguments.locations.size() - shape.arguments.size();
            for (auto const [position, argument]: core::views::enumerate(shape.arguments))
            {
                auto const& location =
                    assignment.arguments.locations[hidden + static_cast<std::size_t>(position)];
                if (auto const* reg = std::get_if<PhysicalRegister>(&location))
                    operands[shape.layout.argument(argumentIndexOf(shape.convention, *reg))] =
                        _writer.use(argument.reg);
                else
                {
                    auto const offset = std::get<machine::StackOffset>(location).bytes;
                    _writer.emit(
                        slotStoreOf(_machine.registerClass(argument.reg), _machine.width(argument.reg)),
                        { _writer.use(argument.reg), stackAt(offset) });
                }
            }
        }

        /// The Immediates that follow @p shape's operands: its signature's types (TrailingTypes::Yes), then
        /// its stack arguments' bytes where it passes any and its shape asks for them.
        void appendTrailing(CallShape const& shape,
                            machine::CallAssignment const& assignment,
                            std::pmr::vector<MachineOperand>& operands)
        {
            if (shape.types == TrailingTypes::Yes)
            {
                operands.push_back(immediate(static_cast<int64_t>(shape.arguments.size())));
                for (auto const& argument: shape.arguments)
                    operands.push_back(immediate(std::to_underlying(argument.type)));
                for (auto const type: shape.results)
                    operands.push_back(immediate(std::to_underlying(type)));
            }
            if (shape.stackBytes == TrailingStackBytes::WhereItHasAny
                && assignment.arguments.memoryBytes != 0)
                operands.push_back(immediate(static_cast<int64_t>(assignment.arguments.memoryBytes)));
        }

        /// The tail call of @p shape (P5b Decision D7), a terminator: its arguments placed as a call's, the
        /// stack ones in this frame's outgoing area, which the lowering moves to the caller's incoming area;
        /// the result area's pointer this function was passed handed on in x8, the callee's results being
        /// its own; no result, and no edge.
        void emitTailCall(CallShape const& shape)
        {
            auto parameterTypes = std::pmr::vector<Type> { &_memory };
            for (auto const& argument: shape.arguments)
                parameterTypes.push_back(argument.type);
            auto const assignment =
                machine::assignCall(shape.convention, parameterTypes, _resultTypes, _memory);
            auto operands = std::pmr::vector<MachineOperand>(shape.layout.size(), immediate(0), &_memory);
            std::ranges::copy(shape.lead, operands.begin());
            placeArguments(shape, assignment, operands);
            if (assignment.resultPointer)
            {
                Require(_resultArea.has_value()); // the callee's results are this function's
                operands[shape.layout.pointer()] = _writer.use(*_resultArea);
            }
            operands[shape.layout.clobber()] =
                machine::ClobberOperand { .convention = shape.convention.convention };
            appendTrailing(shape, assignment, operands);
            _machine.setEdges(_writer.block(), {});
            auto const call = _writer.append(shape.pseudo, operands);
            _machine.addCallSite(call, std::max(shape.minimumOutgoing, assignment.arguments.memoryBytes));
        }

        /// The internal convention's call of @p shape: stack arguments stored to the outgoing area, the
        /// result area's pointer in x8 when the results need one, the pseudo-instruction with an argument at
        /// each register's position and a result at each result register's, the call site recorded with the
        /// outgoing bytes it needs, and the results in memory loaded after it.
        /// @return The results' registers, in order.
        std::pmr::vector<VirtualRegister> emitCall(CallShape const& shape)
        {
            auto parameterTypes = std::pmr::vector<Type> { &_memory };
            for (auto const& argument: shape.arguments)
                parameterTypes.push_back(argument.type);
            auto const assignment =
                machine::assignCall(shape.convention, parameterTypes, shape.results, _memory);
            auto operands = std::pmr::vector<MachineOperand>(shape.layout.size(), immediate(0), &_memory);
            std::ranges::copy(shape.lead, operands.begin());
            placeArguments(shape, assignment, operands);
            auto const resultArea = assignment.arguments.memoryBytes;
            if (assignment.resultPointer)
            {
                Require(shape.layout.resultPointer != 0); // the layout has x8's position
                auto const pointer = _writer.create(RegisterClass::General);
                emitStackAddress(pointer, resultArea);
                operands[shape.layout.pointer()] = _writer.use(pointer);
            }
            auto results = std::pmr::vector<VirtualRegister> { &_memory };
            auto inMemory = std::pmr::vector<std::pair<std::size_t, uint32_t>> { &_memory };
            // Every register the convention does not preserve is clobbered, and a result is a definition
            // fixed to its register, written after the clobber; every register for a call with exception
            // edges (P5b Decision D15).
            operands[shape.layout.clobber()] =
                machine::ClobberOperand { .convention = shape.convention.convention, .scope = _callClobbers };
            for (auto const [position, location]: core::views::enumerate(assignment.results.locations))
            {
                if (auto const* reg = std::get_if<PhysicalRegister>(&location))
                {
                    auto const result = _machine.createVirtualRegister(
                        reg->registerClass,
                        machine::valueWidthOf(shape.results[static_cast<std::size_t>(position)]));
                    auto const slot = resultIndexOf(shape.convention, *reg);
                    Require(slot.has_value() && *slot < shape.layout.results); // one of the row's
                    operands[shape.layout.result(*slot)] = _writer.def(result);
                    results.push_back(result);
                }
                else
                {
                    results.push_back(VirtualRegister {});
                    inMemory.emplace_back(static_cast<std::size_t>(position),
                                          resultArea + std::get<machine::StackOffset>(location).bytes);
                }
            }
            appendTrailing(shape, assignment, operands);
            auto const call = _writer.append(shape.pseudo, operands);
            _machine.addCallSite(call,
                                 std::max(shape.minimumOutgoing,
                                          assignment.arguments.memoryBytes + assignment.results.memoryBytes));
            for (auto const& [position, offset]: inMemory)
            {
                auto const type = shape.results[position];
                auto const result = _machine.createVirtualRegister(machine::registerClassOf(type),
                                                                   machine::valueWidthOf(type));
                _writer.emit(slotLoadOf(machine::registerClassOf(type), machine::valueWidthOf(type)),
                             { _writer.def(result), stackAt(offset) });
                results[position] = result;
            }
            return results;
        }

        /// The outgoing area's slot at @p offset: [sp, #offset] within the scaled reach; past it, [address]
        /// of the slot's address computed into a register of its own (a call past raised DecodeLimits).
        [[nodiscard]] MachineOperand stackAt(uint64_t offset)
        {
            Require(offset % 8 == 0);
            if (offset <= OutgoingReach)
                return pinnedAt(GeneralRegister::StackPointer, offset);
            auto const address = _writer.create(RegisterClass::General);
            emitStackAddress(address, offset);
            return _writer.at(address);
        }

        /// @p reg = sp + @p offset: the high part's add shifted by 12 when there is one, then the low part's;
        /// past StackAddressReach, sp copied and the offset added as a constant.
        void emitStackAddress(VirtualRegister reg, uint64_t offset)
        {
            auto const high = offset >> 12;
            auto const stackPointer =
                physicalOperand(physical(GeneralRegister::StackPointer), machine::OperandRole::Use);
            if (offset > StackAddressReach)
            // uncovered-begin(outgoing-past-16-mib)
            {
                auto const base = _writer.create(RegisterClass::General);
                _writer.emit(Mnemonic::AddImmediateX,
                             { _writer.def(base), stackPointer, immediate(0), immediate(0) });
                auto const constant = _writer.create(RegisterClass::General);
                _writer.emit(Pseudo::MoveConstant,
                             { _writer.def(constant),
                               immediate(static_cast<int64_t>(offset)),
                               immediate(std::to_underlying(OperandWidth::X64)) });
                _writer.emit(Mnemonic::AddX, { _writer.def(reg), _writer.use(base), _writer.use(constant) });
                return;
            }
            // uncovered-end(outgoing-past-16-mib)
            if (high == 0)
            {
                _writer.emit(Mnemonic::AddImmediateX,
                             { _writer.def(reg),
                               stackPointer,
                               immediate(static_cast<int64_t>(offset)),
                               immediate(0) });
                return;
            }
            auto const upper = _writer.create(RegisterClass::General);
            _writer.emit(
                Mnemonic::AddImmediateX,
                { _writer.def(upper), stackPointer, immediate(static_cast<int64_t>(high)), immediate(1) });
            _writer.emit(Mnemonic::AddImmediateX,
                         { _writer.def(reg),
                           _writer.use(upper),
                           immediate(static_cast<int64_t>(offset & 0xFFF)),
                           immediate(0) });
        }

        /// A dispatched call of the row @p row, of function address @p address, then x27 restored (the
        /// callee may have set its own instance's).
        std::pmr::vector<VirtualRegister> callThroughRow(VirtualRegister row,
                                                         std::span<CallValue const> arguments,
                                                         std::span<Type const> results)
        {
            auto const saved = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::OrrX,
                         { _writer.def(saved),
                           zeroRegister(machine::OperandRole::Use),
                           physicalOperand(physical(InstanceContextRegister), machine::OperandRole::Use) });
            auto const lead = std::array { _writer.use(row) };
            auto values = emitCall(CallShape { .pseudo = Pseudo::CallDispatched,
                                               .layout = pseudoRows::DispatchedLayout,
                                               .convention = _internal,
                                               .lead = lead,
                                               .arguments = arguments,
                                               .results = results,
                                               .types = TrailingTypes::Yes,
                                               .minimumOutgoing = stubOutgoingBytes(1, _memory) });
            _writer.emit(Pseudo::RestoreInstanceContext, { _writer.use(saved) });
            return values;
        }

        /// The dispatch row of import @p function: its address from the instance's functions, the row from
        /// the store's.
        [[nodiscard]] VirtualRegister importRow(uint64_t function)
        {
            auto const functions = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdrX,
                         { _writer.def(functions), contextAt(InstanceContextField::Functions) });
            auto const address = _writer.create(RegisterClass::General);
            _writer.emit(
                Mnemonic::LdrW,
                { _writer.def(address),
                  _writer.at(functions, static_cast<int64_t>(function * sizeof(runtime::FuncAddr))) });
            return arm64::dispatchRowOf(_writer, dispatchRows(), address);
        }

        /// A tail call through the row @p row: Pseudo::TailCallDispatched, its signature's types following
        /// for the host path, which calls CallHost from this frame by the address the row holds.
        void emitTailThroughRow(uint32_t index, VirtualRegister row, std::span<CallValue const> arguments)
        {
            auto const pending = pendingReleaseOf(index);
            auto const lead =
                std::array { _writer.use(row), immediate(pending), tailCountdown(index, pending) };
            emitTailCall(CallShape { .pseudo = Pseudo::TailCallDispatched,
                                     .layout = pseudoRows::TailDispatchedLayout,
                                     .convention = _internal,
                                     .lead = lead,
                                     .arguments = arguments,
                                     .results = _resultTypes,
                                     .types = TrailingTypes::Yes,
                                     .minimumOutgoing = stubOutgoingBytes(1, _memory) });
            // Where the module's calls are sites, the host path's call of CallHost is one too: Discarded, a
            // native frame only, whose Wasm frame the tail call already left (P5b Decision D7).
            if (_context.siteTables == machine::SiteTables::Present)
                _machine.addSafepoint(
                    machine::MachineSafepoint { .instruction = _machine.instructionCount() - 1,
                                                .kind = SiteKind::Discarded },
                    {});
        }

        /// The store's dispatch rows, through the execution state: fixed for the store's life.
        [[nodiscard]] VirtualRegister dispatchRows()
        {
            auto const rows = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdrX, { _writer.def(rows), stateAt(ExecutionStateField::DispatchRows) });
            return rows;
        }

        /// The capacity of the store's dispatch rows, through the execution state, where
        /// SpectreGuard::Enabled compares against it; no register (and no load) under SpectreGuard::Disabled.
        [[nodiscard]] VirtualRegister dispatchCapacity()
        {
            if (_context.config.spectre == SpectreGuard::Disabled)
                return VirtualRegister {};
            auto const capacity = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdrW,
                         { _writer.def(capacity), stateAt(ExecutionStateField::DispatchCapacity) });
            return capacity;
        }

        // --- Memories, tables, references and globals (P6 Task 11)
        // ---------------------------------------------------------------------------------------------

        /// The instance context's @p field, a pointer: [x27, #offset].
        [[nodiscard]] VirtualRegister contextPointer(InstanceContextField field)
        {
            auto const pointer = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdrX, { _writer.def(pointer), contextAt(field) });
            return pointer;
        }

        /// Entry @p entry of the array of pointers the instance context's @p field points at: a memory's or a
        /// table's view, a global's cell.
        [[nodiscard]] VirtualRegister pointerAt(InstanceContextField field, uint64_t entry)
        {
            return loadField(_writer, contextPointer(field), entry * sizeof(void*), sizeof(void*));
        }

        /// The view of table @p table: table 0's straight from the context (InstanceContextField::Table0),
        /// any other's through the context's tables.
        [[nodiscard]] VirtualRegister tableViewOf(uint64_t table)
        {
            if (table != 0)
                return pointerAt(InstanceContextField::Tables, table);
            auto const view = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdrX, { _writer.def(view), contextAt(InstanceContextField::Table0) });
            return view;
        }

        /// The bias of memory pointer @p pointer: the size of the checkMemory at the root of its guardAddress
        /// chain, 0 for an inBoundsAddress (Lowering.hpp: an access reaches its address by −bias).
        [[nodiscard]] uint64_t pointerBiasOf(ValueId pointer) const
        {
            auto value = pointer;
            while (true)
            {
                auto const definition = definitionOf(value);
                // GuardedUseTable: an access's pointer comes from its guard, through guardAddress only.
                Require(definition.has_value());
                switch (_function.instruction(*definition).operation)
                {
                    case Operation::CheckMemory:
                    case Operation::CheckMemoryContained:
                        return isIndexClamped(*definition) ? 0 : immediatesOf(*definition)[2];
                    case Operation::InBoundsAddress: return 0;
                    case Operation::GuardAddress: value = operandsOf(*definition)[0]; break;
                    default: Require(false); return 0; // uncovered(unguarded-pointer)
                }
            }
        }

        /// The Spectre guard the lowering of guard @p guard applies: the configuration's, or none where its
        /// pointer needs no select (intermediate::needsNoSelect(): checkMemoryContained, whose every address
        /// the layout's reservation contains).
        [[nodiscard]] SpectreGuard spectreOf(Operation guard) const noexcept
        {
            auto const row = intermediate::guardRowOf(guard);
            return row && intermediate::needsNoSelect(*row) ? SpectreGuard::Disabled
                                                            : _context.config.spectre;
        }

        /// The guard at the root of @p pointer's guardAddress chain: its instruction.
        [[nodiscard]] uint32_t rootGuardIndexOfPointer(ValueId pointer) const noexcept
        {
            auto value = pointer;
            while (true)
            {
                auto const definition = definitionOf(value);
                // GuardedUseTable: a guardAddress's pointer comes from its guard, through guardAddress only.
                ISOLINE_INVARIANT(definition.has_value());
                if (_function.instruction(*definition).operation != Operation::GuardAddress)
                    return *definition;
                value = operandsOf(*definition)[0];
            }
        }

        /// Whether a guardAddress of @p pointer keeps its root's 0: not where the root is an index-clamped
        /// checkMemory (MemoryClamp::Index), whose select leaves the base, never 0, and whose bytes, which
        /// every access its chain moves to lies within (BoundsChecks' rule (b): it covers them), the memory's
        /// declared minimum holds; base + offset is then a byte of that minimum under misspeculation too.
        [[nodiscard]] SpectreGuard guardAddressSpectreOf(ValueId pointer) const noexcept
        {
            auto const root = rootGuardIndexOfPointer(pointer);
            if (_function.instruction(root).operation == Operation::CheckMemory && isIndexClamped(root))
                return SpectreGuard::Disabled;
            return spectreOf(_function.instruction(root).operation);
        }

        /// The start of the access memory pointer @p pointer was checked for, in a register: the pointer less
        /// its bias, by a sub immediate of its own (the bias a constant of the compiler's, never the guest's,
        /// so a pointer its clamp left 0 still reaches below 0). A checked pointer's bias is its check's end,
        /// at least the access's width; an InBoundsAddress's is 0, which starts where it points: its own
        /// register, with no copy.
        [[nodiscard]] VirtualRegister startOf(ValueId pointer)
        {
            auto const bias = pointerBiasOf(pointer);
            if (bias == 0)
                return registerOf(pointer);
            auto const encoded = encodeArithmeticImmediate(static_cast<int64_t>(bias));
            Require(encoded.has_value() && encoded->sign == ImmediateSign::AsIs); // bias <= MaximumCheckSpan
            auto const start = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::SubImmediateX,
                         { _writer.def(start),
                           use(pointer),
                           immediate(encoded->immediate12),
                           immediate(encoded->shift == ImmediateShift::Lsl12 ? 1 : 0) });
            return start;
        }

        /// The atomic access of the instruction at @p index: its start in a register, and its width (its size
        /// immediate). A checkMemory's pointer starts where startOf() says; a guard-page guard's address
        /// (IndexedAddress) at base + uxtw(index) + offset, summed into a register, as an atomic takes [Xn]
        /// alone, and the access may fault there.
        [[nodiscard]] AtomicAccess atomicAccessOf(uint32_t index)
        {
            auto const pointer = operandsOf(index)[0];
            auto const immediates = immediatesOf(index);
            auto const& indexed = _indexed[std::to_underlying(pointer)];
            if (!indexed)
                return AtomicAccess { .address = startOf(pointer), .bytes = immediates[1] };
            auto const sum = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::AddExtendedX,
                         { _writer.def(sum),
                           _writer.use(indexed->base),
                           _writer.use(indexed->index),
                           immediate(UnsignedExtendWord) });
            return AtomicAccess { .address =
                                      indexed->offset == 0 ? sum : addConstant(_writer, sum, indexed->offset),
                                  .bytes = immediates[1],
                                  .faultMode = FaultMode::MayFault,
                                  .memory = static_cast<uint32_t>(immediates[0]) };
        }

        /// The address of the access at @p index as its row's @p address says: [pointer, #−bias], or the
        /// [base, index] of the checkMemory that left it its address (uxtw for a 32-bit memory's index). A
        /// bias past ldur's and stur's reach (a check widened over a window of accesses, up to
        /// MaximumCheckSpan bytes) is subtracted first, by a sub immediate of its own: a constant of the
        /// compiler's, never the guest's, so a pointer its clamp left 0 still reaches below 0.
        [[nodiscard]] MachineOperand accessAddressOf(uint32_t index, AccessAddress address)
        {
            auto const pointer = operandsOf(index)[0];
            if (address == AccessAddress::Unscaled)
            {
                auto const bias = pointerBiasOf(pointer);
                if (bias <= UnscaledReach)
                    return _writer.at(registerOf(pointer), -static_cast<int64_t>(bias));
                return _writer.at(startOf(pointer));
            }
            auto const check = definitionOf(pointer);
            Require(check.has_value() && _coverage[*check] == Coverage::AddressFolded);
            auto const checked = operandsOf(*check);
            return machine::MemoryOperand { .base = _machine.name(registerOf(checked[1])),
                                            .index = _machine.name(registerOf(checked[0])),
                                            .extension = _function.typeOf(checked[0]) == Type::I32
                                                             ? machine::IndexExtension::ZeroExtend32
                                                             : machine::IndexExtension::None };
        }

        /// Gives the result of the guard at @p index the guard-page address @p address, which its accesses
        /// read; no register.
        void indexedResult(uint32_t index, IndexedAddress const& address)
        {
            _indexed[std::to_underlying(_function.operands(_function.instruction(index).results)[0])] =
                address;
        }

        /// The guard-page guard at @p index (clampAddress or unguardedAddress, of a 32-bit memory:
        /// runtime::boundsStrategyFor(), the verifier), its address left to its accesses. checkMemoryIndex is
        /// steps (StepRows.def).
        void emitGuardPageAddress(uint32_t index)
        {
            auto const operands = operandsOf(index);
            auto const immediates = immediatesOf(index);
            auto const operation = _function.instruction(index).operation;
            Require(_function.typeOf(operands[0]) == Type::I32);
            if (operation == Operation::ClampAddress)
            {
                // The dominating guard's selected index (the verifier holds it to one of this memory and
                // index).
                auto const& dominating =
                    _indexed[std::to_underlying(operands[intermediate::DominatingGuardOperand])];
                Require(dominating.has_value());
                indexedResult(index, clampAddress32(*dominating, registerOf(operands[1]), immediates[1]));
                return;
            }
            Require(operation == Operation::UnguardedAddress);
            indexedResult(
                index, unguardedAddress32(registerOf(operands[1]), registerOf(operands[0]), immediates[1]));
        }

        /// The facts of @p named, a row's, that hold of the instruction its steps emit: computed once, before
        /// the row's first step. Each is the function's configuration so far (ComputedFacts, which
        /// StepRows.hpp holds every row's facts to).
        [[nodiscard]] machine::Facts factsOf(machine::Facts named) const noexcept
        {
            auto facts = machine::Facts {};
            if (named.contains(machine::Fact::SpectreGuard)
                && _context.config.spectre == SpectreGuard::Enabled)
                facts = facts.with(machine::Fact::SpectreGuard);
            if (named.contains(machine::Fact::SpeculationBarrier)
                && _context.config.speculationBarrier == SpeculationBarrier::AfterClamp)
                facts = facts.with(machine::Fact::SpeculationBarrier);
            return facts;
        }

        /// The row @p row's steps for the instruction at @p index (StepInterpreter.hpp): its operands'
        /// registers, in operand order, before the first step, then its result, a register or a guarded
        /// address.
        void emitStepRow(StepRowId row, uint32_t index)
        {
            auto const& steps = stepRow(row);
            auto const operands = operandsOf(index);
            auto registers = std::array<VirtualRegister, 4> {};
            Require(operands.size() <= registers.size());
            for (auto const [position, operand]: core::views::enumerate(operands))
                registers[static_cast<std::size_t>(position)] = registerOf(operand);
            auto const bindings =
                emitSteps(_writer,
                          steps.used(),
                          factsOf(steps.named),
                          StepInputs { .operands = std::span { registers }.first(operands.size()),
                                       .immediates = immediatesOf(index),
                                       .resultType = _function.instruction(index).type });
            if (bindings.address.has_value())
            {
                indexedResult(index, *bindings.address);
                return;
            }
            if (auto const& result = bindings.registers[std::to_underlying(machine::Slot::Result)];
                result.has_value())
                define(index, *result);
        }

        /// The load or store at @p index, of its LoadFormTable or StoreFormTable form, at its row's address:
        /// a guard-page address's in the form its offset takes (indexedAccess()).
        void emitAccess(Emission const& emitter, uint32_t index)
        {
            auto const immediates = immediatesOf(index);
            auto const size = static_cast<uint8_t>(immediates[1]);
            auto const& indexed = _indexed[std::to_underlying(operandsOf(index)[0])];
            auto const address = static_cast<AccessAddress>(emitter.parameter);
            Require(indexed.has_value() == (address == AccessAddress::GuardPage));
            auto access = IndexedOperand { .operand = {}, .form = AccessForm::Unscaled };
            if (indexed)
                access = indexedAccess(_writer, *indexed, static_cast<uint32_t>(immediates[0]), size);
            else
                access = IndexedOperand {
                    .operand = std::get<machine::MemoryOperand>(accessAddressOf(index, address)),
                    .form =
                        address == AccessAddress::Unscaled ? AccessForm::Unscaled : AccessForm::RegisterOffset
                };
            if (emitter.kind == EmitterKind::Load)
            {
                auto const& form = loadFormOf(static_cast<Type>(immediates[3]),
                                              size,
                                              static_cast<intermediate::Extension>(immediates[2]));
                _writer.emit(mnemonicOf(form, access.form), { _writer.def(resultOf(index)), access.operand });
                return;
            }
            auto const value = operandsOf(index)[1];
            auto const& form = storeFormOf(_function.typeOf(value), size);
            auto const stored = storesZero(index) ? zeroRegister(machine::OperandRole::Use) : use(value);
            _writer.emit(mnemonicOf(form, access.form), { stored, access.operand });
        }

        /// The cell of global @p global and the value it moves: loaded into a new register of the
        /// loadGlobal's type, or stored from storeGlobal's operand. A value at its own width in word 0, a Ref
        /// in both words (refWordFromCellOf(), refWordToCellOf()).
        void emitGlobal(EmitterKind kind, uint32_t index)
        {
            auto const immediates = immediatesOf(index);
            auto const cell = pointerAt(InstanceContextField::Globals, immediates[0]);
            auto const isLoad = kind == EmitterKind::LoadGlobal;
            auto const type =
                isLoad ? static_cast<Type>(immediates[1]) : _function.typeOf(operandsOf(index)[0]);
            auto const value = isLoad ? resultOf(index) : registerOf(operandsOf(index)[0]);
            if (type != Type::Ref)
            {
                auto const& forms = valueFormOf(type);
                if (isLoad)
                    _writer.emit(forms.load, { _writer.def(value), _writer.at(cell) });
                else
                    _writer.emit(forms.store, { _writer.use(value), _writer.at(cell) });
                return;
            }
            auto const low = _writer.create(RegisterClass::General);
            auto const high = _writer.create(RegisterClass::General);
            auto const reg = [&](RefRegister which, machine::OperandRole role) -> MachineOperand {
                auto const name = std::array { value, low, high }[std::to_underlying(which)];
                return machine::RegisterOperand { .name = _machine.name(name), .role = role };
            };
            auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
                _writer.emit(mnemonic, operands);
            };
            if (isLoad)
                refWordFromCellOf(emit, reg, _writer.at(cell), _writer.at(cell, sizeof(uint64_t)));
            else
                refWordToCellOf(emit, reg, _writer.at(cell), _writer.at(cell, sizeof(uint64_t)));
        }

        /// The address of cell @p cell of ExecutionState::hostScratch, whose address @p cells holds, as a
        /// base and the displacement of the cell's word 0 from it: within every access form's reach of the
        /// cell's two words (ldrh's 8 KiB the shortest), or from a base of its own past it.
        [[nodiscard]] std::pair<VirtualRegister, int64_t> scratchCellOf(VirtualRegister cells, uint64_t cell)
        {
            // Lowering.hpp's CellBytes, unsigned: the offset is compared against an unsigned reach.
            constexpr auto CellSize = static_cast<uint64_t>(CellBytes);
            constexpr auto Reach = uint64_t { 4096 };
            auto const offset = cell * CellSize;
            if (offset + CellSize <= Reach)
                return { cells, static_cast<int64_t>(offset) };
            auto const constant = _writer.create(RegisterClass::General);
            _writer.emit(Pseudo::MoveConstant,
                         { _writer.def(constant),
                           immediate(static_cast<int64_t>(offset)),
                           immediate(std::to_underlying(OperandWidth::X64)) });
            auto const base = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::AddX, { _writer.def(base), _writer.use(cells), _writer.use(constant) });
            return { base, 0 };
        }

        /// ExecutionState::hostScratch's address, in a register of its own.
        [[nodiscard]] VirtualRegister hostScratchCells()
        {
            auto const cells = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::LdrX, { _writer.def(cells), stateAt(ExecutionStateField::HostScratch) });
            return cells;
        }

        /// The value @p value of @p type moved between a host-scratch cell, at @p base + @p displacement,
        /// and its register: as the stubs encode values (runtime::encodeValue()), its bits zero-extended in
        /// word 0 and 0 in word 1; a Ref in both words (refWordFromCellOf(), refWordToCellOf()).
        void transferCell(VirtualRegister value,
                          Type type,
                          VirtualRegister base,
                          int64_t displacement,
                          SaveTransfer transfer)
        {
            if (type == Type::Ref)
            {
                auto const low = _writer.create(RegisterClass::General);
                auto const high = _writer.create(RegisterClass::General);
                auto const reg = [&](RefRegister which, machine::OperandRole role) -> MachineOperand {
                    auto const name = std::array { value, low, high }[std::to_underlying(which)];
                    return machine::RegisterOperand { .name = _machine.name(name), .role = role };
                };
                auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
                    _writer.emit(mnemonic, operands);
                };
                if (transfer == SaveTransfer::Restore)
                    refWordFromCellOf(
                        emit, reg, _writer.at(base, displacement), _writer.at(base, displacement + 8));
                else
                    refWordToCellOf(
                        emit, reg, _writer.at(base, displacement), _writer.at(base, displacement + 8));
                return;
            }
            auto const& forms = valueFormOf(type);
            if (transfer == SaveTransfer::Restore)
            {
                _writer.emit(forms.load, { _writer.def(value), _writer.at(base, displacement) });
                return;
            }
            for (auto const word: { int64_t { 0 }, int64_t { 8 } })
                _writer.emit(
                    Mnemonic::StrX,
                    { zeroRegister(machine::OperandRole::Use), _writer.at(base, displacement + word) });
            _writer.emit(forms.store, { _writer.use(value), _writer.at(base, displacement) });
        }

        /// caughtValue (P5b Decision D15): a landing pad's caught value, from the host-scratch cell its
        /// immediate names, where the unwinder wrote it.
        void emitCaughtValue(uint32_t index)
        {
            auto const immediates = immediatesOf(index);
            auto const cells = hostScratchCells();
            auto const [base, displacement] = scratchCellOf(cells, immediates[0]);
            transferCell(
                resultOf(index), static_cast<Type>(immediates[1]), base, displacement, SaveTransfer::Restore);
        }

        /// throw or throw_ref (P5b Decision D15), a terminator: a throw's payload to the host scratch, one
        /// value a cell, where the Throw stub reads it; then the stub (Throw of the tag, or ThrowReference of
        /// the exnref), its call the safepoint, and Pseudo::ThrowExit on its status. Its exception edges, to
        /// landing pads of this frame, are its block's only edges.
        void emitThrow(EmitterKind kind, uint32_t index)
        {
            auto const operands = ownOperandsOf(index);
            auto arguments = std::pmr::vector<CallValue> { &_memory };
            for (auto const pinned: { ExecutionStateRegister, InstanceContextRegister })
            {
                auto const copy = _writer.create(RegisterClass::General);
                _writer.emit(Mnemonic::OrrX,
                             { _writer.def(copy),
                               zeroRegister(machine::OperandRole::Use),
                               physicalOperand(physical(pinned), machine::OperandRole::Use) });
                arguments.push_back(CallValue { .reg = copy, .type = Type::Pointer });
            }
            auto stub = RuntimeStub::ThrowReference;
            if (kind == EmitterKind::Throw)
            {
                stub = RuntimeStub::Throw;
                if (!operands.empty())
                {
                    auto const cells = hostScratchCells();
                    for (auto const [cell, value]: core::views::enumerate(operands))
                    {
                        auto const [base, displacement] = scratchCellOf(cells, static_cast<uint64_t>(cell));
                        transferCell(registerOf(value),
                                     _function.typeOf(value),
                                     base,
                                     displacement,
                                     SaveTransfer::Save);
                    }
                }
                auto const tag = _writer.create(RegisterClass::General);
                _writer.emit(Pseudo::MoveConstant,
                             { _writer.def(tag),
                               immediate(static_cast<int64_t>(immediatesOf(index)[0])),
                               immediate(std::to_underlying(OperandWidth::X64)) });
                arguments.push_back(CallValue { .reg = tag, .type = Type::I64 });
            }
            else
                arguments.push_back(CallValue { .reg = registerOf(operands[0]), .type = Type::I64 });
            auto const lead = std::array { immediate(static_cast<int64_t>(std::to_underlying(stub))) };
            auto const resultTypes = std::array { Type::I64, Type::I64 };
            auto const results = emitCall(CallShape { .pseudo = Pseudo::CallStub,
                                                      .layout = pseudoRows::StubLayout,
                                                      .convention = pseudoRows::Host,
                                                      .lead = lead,
                                                      .arguments = arguments,
                                                      .results = resultTypes });
            auto edges = std::pmr::vector<machine::EdgeTo> { &_memory };
            auto passed = std::pmr::vector<std::pmr::vector<VirtualRegister>> { &_memory };
            passed.reserve(_function.targets(_function.instruction(index)).size());
            appendExceptionEdges(index, edges, passed);
            _machine.setEdges(_writer.block(), edges);
            _writer.emit(Pseudo::ThrowExit, { _writer.use(results[0]) });
        }

        /// The results of a Return at @p index to the internal result registers and the caller's area, then
        /// Pseudo::Return.
        void emitReturn(uint32_t index)
        {
            auto const values = operandsOf(index);
            auto types = std::pmr::vector<Type> { &_memory };
            for (auto const value: values)
                types.push_back(_function.typeOf(value));
            auto const assignment = machine::assignResults(_internal, types, _memory);
            // Pseudo::Return reads the internal result registers by position: x0, x1, v0, v1.
            auto operands = std::array { immediate(0), immediate(0), immediate(0), immediate(0) };
            auto const positionOf = [&](PhysicalRegister reg) -> std::size_t {
                for (auto const [position, candidate]: core::views::enumerate(_internal.integerResults))
                    if (candidate == reg)
                        return static_cast<std::size_t>(position);
                for (auto const [position, candidate]: core::views::enumerate(_internal.floatResults))
                    if (candidate == reg)
                        return _internal.integerResults.size() + static_cast<std::size_t>(position);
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
                _writer.emit(slotStoreOf(_machine.registerClass(value), _machine.width(value)),
                             { _writer.use(value), _writer.at(*_resultArea, offset) });
            }
            // The internal convention splits its results (SplitAcrossRegisters): no pointer comes back.
            Require(assignment.area != machine::ResultArea::HiddenPointer);
            _machine.setEdges(_writer.block(), {});
            _writer.emit(Pseudo::Return, std::span<MachineOperand const> { operands });
        }

        void emitRow(SelectionRow const& row, uint32_t index);

        // --- Garbage collection (P20b Task 24; LoweringAggregates.cpp)
        // ---------------------------------------------------------------------------------------------

        void emitAggregate(Emission const& emitter, uint32_t index);
        void emitFieldAccess(EmitterKind kind, uint32_t index);
        void emitStubbedAggregate(RuntimeStub stub, uint64_t opcode, uint64_t a, uint64_t b, uint32_t index);
        /// A call of stub @p stub on the execution state, the instance context and @p words, each one 64-bit
        /// word, as CallStub's; a failed status to the trap exit.
        /// @return The stub's value.
        [[nodiscard]] VirtualRegister callStubOf(RuntimeStub stub, std::span<VirtualRegister const> words);
        [[nodiscard]] HeapRegisters const& heapOf(ValueId base);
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

        /// The address of the vector access at @p index, of @p bytes, as a base register alone, which ld1r,
        /// ld1 and st1 of a lane take (and every vector access, for uniformity of a guard-page address):
        /// explicit code's clamped pointer less its bias (accessAddressOf()'s [pointer, #-bias]); a
        /// guard-page address's sum (indexedAccess()), its operand still one that may fault, so that its
        /// fault site is recorded.
        [[nodiscard]] MachineOperand vectorAccessBaseOf(uint32_t index, uint8_t bytes)
        {
            auto const immediates = immediatesOf(index);
            if (auto const& indexed = _indexed[std::to_underlying(operandsOf(index)[0])])
            {
                auto access =
                    indexedAccess(_writer, *indexed, static_cast<uint32_t>(immediates[0]), bytes).operand;
                if (access.index.kind != machine::RegisterKind::None)
                {
                    auto const base = _writer.create(RegisterClass::General);
                    _writer.emit(
                        Mnemonic::AddExtendedX,
                        { _writer.def(base),
                          machine::RegisterOperand { .name = access.base, .role = machine::OperandRole::Use },
                          machine::RegisterOperand { .name = access.index,
                                                     .role = machine::OperandRole::Use },
                          immediate(UnsignedExtendWord) });
                    access.base = _machine.name(base);
                }
                else if (access.displacement != 0)
                    access.base = _machine.name(addConstant(_writer,
                                                            VirtualRegister { access.base.number },
                                                            static_cast<uint64_t>(access.displacement)));
                access.index = {};
                access.displacement = 0;
                access.extension = machine::IndexExtension::None;
                return access;
            }
            auto const address =
                std::get<machine::MemoryOperand>(accessAddressOf(index, AccessAddress::Unscaled));
            if (address.displacement == 0)
                return address;
            auto const base = _writer.create(RegisterClass::General);
            _writer.emit(
                Mnemonic::SubImmediateX,
                { _writer.def(base),
                  machine::RegisterOperand { .name = address.base, .role = machine::OperandRole::Use },
                  immediate(-address.displacement),
                  immediate(0) });
            return _writer.at(base);
        }

        /// The memory operand of the vector access at @p index of @p bytes by an unscaled load (ldur q, s,
        /// d): explicit code's [pointer, #-bias] itself; a guard-page address's base alone
        /// (vectorAccessBaseOf()).
        [[nodiscard]] MachineOperand vectorAccessOperandOf(uint32_t index, uint8_t bytes)
        {
            if (_indexed[std::to_underlying(operandsOf(index)[0])])
                return vectorAccessBaseOf(index, bytes);
            return accessAddressOf(index, AccessAddress::Unscaled);
        }

        /// loadVector at @p index: [memory, size, vector_load] (EmitterKind::VectorLoad).
        void emitVectorLoad(uint32_t index)
        {
            using intermediate::VectorLoad;
            auto const immediates = immediatesOf(index);
            auto const load = static_cast<VectorLoad>(immediates[2]);
            auto const result = resultOf(index);
            /// The extension each extending load's eight bytes take into wider lanes.
            auto const extension = [&]() -> std::optional<Mnemonic> {
                switch (load)
                {
                    case VectorLoad::Extend8x8S: return Mnemonic::SshllEightHalfwords;
                    case VectorLoad::Extend8x8U: return Mnemonic::UshllEightHalfwords;
                    case VectorLoad::Extend16x4S: return Mnemonic::SshllFourWords;
                    case VectorLoad::Extend16x4U: return Mnemonic::UshllFourWords;
                    case VectorLoad::Extend32x2S: return Mnemonic::SshllTwoDoublewords;
                    case VectorLoad::Extend32x2U: return Mnemonic::UshllTwoDoublewords;
                    default: return std::nullopt;
                }
            }();
            if (extension)
            {
                auto const half = _writer.createVector();
                _writer.emit(Mnemonic::LdurD, { _writer.def(half), vectorAccessOperandOf(index, 8) });
                _writer.emit(*extension, { _writer.def(result), _writer.use(half) });
                return;
            }
            switch (load)
            {
                case VectorLoad::Plain:
                    _writer.emit(Mnemonic::LdurQ, { _writer.def(result), vectorAccessOperandOf(index, 16) });
                    return;
                // A scalar load writes the register's other bits 0.
                case VectorLoad::Zero32:
                    _writer.emit(Mnemonic::LdurS, { _writer.def(result), vectorAccessOperandOf(index, 4) });
                    return;
                case VectorLoad::Zero64:
                    _writer.emit(Mnemonic::LdurD, { _writer.def(result), vectorAccessOperandOf(index, 8) });
                    return;
                default: break;
            }
            // Every other VectorLoad is a splat: one element into every lane, ld1r of its address.
            auto const splat = [&] {
                switch (load)
                {
                    case VectorLoad::Splat8: return Mnemonic::Ld1rSixteenBytes;
                    case VectorLoad::Splat16: return Mnemonic::Ld1rEightHalfwords;
                    case VectorLoad::Splat32: return Mnemonic::Ld1rFourWords;
                    default: return Mnemonic::Ld1rTwoDoublewords;
                }
            }();
            _writer.emit(
                splat,
                { _writer.def(result), vectorAccessBaseOf(index, static_cast<uint8_t>(immediates[1])) });
        }

        /// loadLane or storeLane at @p index: [memory, size, lane] (EmitterKind::LaneLoad, LaneStore).
        void emitLaneAccess(EmitterKind kind, uint32_t index)
        {
            auto const immediates = immediatesOf(index);
            auto const size = immediates[1];
            auto const lane = static_cast<int64_t>(immediates[2]);
            auto const at = static_cast<std::size_t>(std::countr_zero(size));
            Require(at < 4); // a lane of 1, 2, 4 or 8 bytes
            auto const vector = registerOf(operandsOf(index)[1]);
            auto const address = vectorAccessBaseOf(index, static_cast<uint8_t>(size));
            if (kind == EmitterKind::LaneStore)
            {
                auto const forms = std::to_array({ Mnemonic::St1LaneByte,
                                                   Mnemonic::St1LaneHalfword,
                                                   Mnemonic::St1LaneWord,
                                                   Mnemonic::St1LaneDoubleword });
                _writer.emit(forms[at], { _writer.use(vector), immediate(lane), address });
                return;
            }
            auto const forms = std::to_array({ Mnemonic::Ld1LaneByte,
                                               Mnemonic::Ld1LaneHalfword,
                                               Mnemonic::Ld1LaneWord,
                                               Mnemonic::Ld1LaneDoubleword });
            auto const result = resultOf(index);
            _writer.emit(Mnemonic::OrrSixteenBytes,
                         { _writer.def(result), _writer.use(vector), _writer.use(vector) });
            _writer.emit(forms[at], { _writer.useDef(result), immediate(lane), address });
        }

        /// extractLane at @p index: [lane, size, extension, type] (EmitterKind::ExtractLane).
        void emitExtractLane(uint32_t index)
        {
            auto const immediates = immediatesOf(index);
            auto const lane = static_cast<int64_t>(immediates[0]);
            auto const size = immediates[1];
            auto const extension = static_cast<intermediate::Extension>(immediates[2]);
            auto const type = static_cast<Type>(immediates[3]);
            auto const vector = use(operandsOf(index)[0]);
            auto const form = [&] {
                switch (type)
                {
                    case Type::F32: return Mnemonic::DupScalarWord;
                    case Type::F64: return Mnemonic::DupScalarDoubleword;
                    case Type::I64: return Mnemonic::UmovDoubleword;
                    default: break;
                }
                auto const isSigned = extension == intermediate::Extension::Sign;
                if (size == 1)
                    return isSigned ? Mnemonic::SmovWByte : Mnemonic::UmovByte;
                if (size == 2)
                    return isSigned ? Mnemonic::SmovWHalfword : Mnemonic::UmovHalfword;
                return Mnemonic::UmovWord;
            }();
            _writer.emit(form, { _writer.def(resultOf(index)), vector, immediate(lane) });
        }

        /// replaceLane at @p index: [lane, size] (EmitterKind::ReplaceLane): the vector copied, then the
        /// scalar's low size bytes into its lane, from a General register or a Float one's lane 0.
        void emitReplaceLane(uint32_t index)
        {
            auto const immediates = immediatesOf(index);
            auto const lane = static_cast<int64_t>(immediates[0]);
            auto const size = immediates[1];
            auto const operands = operandsOf(index);
            auto const result = resultOf(index);
            _writer.emit(Mnemonic::OrrSixteenBytes,
                         { _writer.def(result), use(operands[0]), use(operands[0]) });
            auto const at = static_cast<std::size_t>(std::countr_zero(size));
            Require(at < 4);
            if (_machine.registerClass(registerOf(operands[1])) == RegisterClass::Float)
            {
                auto const forms = std::to_array({ Mnemonic::InsElementByte,
                                                   Mnemonic::InsElementHalfword,
                                                   Mnemonic::InsElementWord,
                                                   Mnemonic::InsElementDoubleword });
                _writer.emit(forms[at],
                             { _writer.useDef(result), immediate(lane), use(operands[1]), immediate(0) });
                return;
            }
            auto const forms = std::to_array({ Mnemonic::InsGeneralByte,
                                               Mnemonic::InsGeneralHalfword,
                                               Mnemonic::InsGeneralWord,
                                               Mnemonic::InsGeneralDoubleword });
            _writer.emit(forms[at], { _writer.useDef(result), immediate(lane), use(operands[1]) });
        }

        /// i8x16.shuffle at @p index, by ShufflePatternTable's cheapest pattern (EmitterKind::Shuffle).
        void emitShuffle(uint32_t index)
        {
            // A folded inner shuffle (ShuffleOfShuffle) is composed into this one: each lane the inner lane
            // it reads, of the inner shuffle's operands.
            auto const inner = innerShuffleOf(index);
            auto const isComposed = inner && _coverage[*inner] == Coverage::Folded;
            auto const lanes = shuffleLanesOf(index, isComposed ? inner : std::nullopt);
            auto const match = selectShuffle(lanes);
            auto const& row = ShufflePatternTable[std::to_underlying(match.pattern)];
            auto const operands = operandsOf(isComposed ? *inner : index);
            auto const first = use(operands[match.first]);
            auto const second = use(operands[match.second]);
            auto const result = resultOf(index);
            // The table's indices, a pool constant: of one operand's bytes, or of both.
            auto const indices = [&](uint8_t less) {
                auto words = std::array<uint64_t, 2> {};
                for (auto const [position, lane]: core::views::enumerate(lanes))
                    words[static_cast<std::size_t>(position) / 8] |=
                        uint64_t { static_cast<uint8_t>(lane - less) }
                        << (8 * (static_cast<std::size_t>(position) % 8));
                auto const reg = _writer.createVector();
                _writer.emit(Pseudo::LoadVectorConstant,
                             { _writer.def(reg),
                               immediate(static_cast<int64_t>(words[0])),
                               immediate(static_cast<int64_t>(words[1])) });
                return reg;
            };
            switch (row.shape)
            {
                case ShuffleShape::Copy:
                    _writer.emit(row.form, { _writer.def(result), first, first });
                    return;
                case ShuffleShape::Dup:
                    _writer.emit(row.form, { _writer.def(result), first, immediate(match.parameter) });
                    return;
                case ShuffleShape::Ext:
                    _writer.emit(row.form,
                                 { _writer.def(result), first, second, immediate(match.parameter) });
                    return;
                case ShuffleShape::Rev16:
                case ShuffleShape::Rev32:
                case ShuffleShape::Rev64: _writer.emit(row.form, { _writer.def(result), first }); return;
                case ShuffleShape::Insert:
                    _writer.emit(Mnemonic::OrrSixteenBytes, { _writer.def(result), first, first });
                    _writer.emit(row.form,
                                 { _writer.useDef(result),
                                   immediate(match.parameter),
                                   second,
                                   immediate(match.sourceLane) });
                    return;
                case ShuffleShape::TableOne: {
                    auto const table = indices(static_cast<uint8_t>(match.first * 16));
                    _writer.emit(row.form, { _writer.def(result), first, _writer.use(table) });
                }
                    return;
                case ShuffleShape::TableTwo: {
                    // The pair v30/v31 by the row's fixed constraints: the first operand fixed to v30, the
                    // second to v31 after the explicit operands (P5b Decision D12).
                    auto const table = indices(0);
                    _writer.emit(
                        row.form,
                        { _writer.def(result), use(operands[0]), _writer.use(table), use(operands[1]) });
                }
                    return;
                default: _writer.emit(row.form, { _writer.def(result), first, second }); return;
            }
        }

        /// The tail call right after the instruction at @p index in its block, if one is: what a leaveFrame
        /// there leaves its release to (Pattern::IntoTailCall). A return_call of a function of the module
        /// leaves it to the callee's tail entry of its kind; one of an import, a return_call_indirect and a
        /// return_call_ref, through a dispatch row, to the callee's Dispatched tail entry where the row has
        /// one (runtime::FunctionDispatch::tailCode), else to the tail call itself.
        [[nodiscard]] std::optional<uint32_t> tailCallTakingTheReleaseAfter(uint32_t index) const noexcept
        {
            auto const instructions = std::span { _function.block(BlockId { _blockOf[index] }).instructions };
            auto const position = _position[index];
            if (position + 1 >= instructions.size())
                return std::nullopt; // uncovered(leave-frame-ends-no-block)
            auto const next = instructions[position + 1];
            if (!intermediate::releasesFrameFirst(_function.instruction(next).operation))
                return std::nullopt;
            return next;
        }

        /// The frame cost a direct tail call at @p index leaves its callee's tail entry to release: the
        /// leaveFrame right before it, where it selected LeaveFrameIntoTailCall; NoPendingRelease else.
        [[nodiscard]] int64_t pendingReleaseOf(uint32_t index) const noexcept
        {
            auto const position = _position[index];
            if (position == 0)
                return NoPendingRelease;
            auto const previous = _function.block(BlockId { _blockOf[index] }).instructions[position - 1];
            if (_function.instruction(previous).operation != Operation::LeaveFrame
                || _table[_rows[previous]].pattern != Pattern::IntoTailCall)
                return NoPendingRelease;
            return static_cast<int64_t>(immediatesOf(previous)[0]);
        }

        /// @p memory's declared minimum in bytes, if the context names it.
        [[nodiscard]] std::optional<uint64_t> memoryMinimumOf(uint64_t memory) const noexcept
        {
            auto const minimums = _context.memoryMinimumBytes;
            if (memory >= minimums.size())
                return std::nullopt;
            return minimums[static_cast<std::size_t>(memory)];
        }

        /// What the clamp of the checkMemory at @p index replaces: intermediate::memoryClampOf() of its
        /// memory's declared minimum, for a 32-bit memory; the pointer for a 64-bit one.
        [[nodiscard]] intermediate::MemoryClamp clampOf(uint32_t index) const noexcept
        {
            if (_function.typeOf(operandsOf(index)[0]) != Type::I32)
                return intermediate::MemoryClamp::Pointer;
            auto const immediates = immediatesOf(index);
            return intermediate::memoryClampOf(immediates[1], immediates[2], memoryMinimumOf(immediates[0]));
        }

        /// Whether the checkMemory at @p index takes checkMemory32()'s index-clamped form (indexClampsOf()),
        /// whose pointer has a bias of 0.
        [[nodiscard]] bool isIndexClamped(uint32_t index) const noexcept
        {
            return indexClampsOf(clampOf(index),
                                 immediatesOf(index)[1],
                                 _coverage[index] == Coverage::AddressFolded ? AddressUse::FoldedIntoUser
                                                                             : AddressUse::Formed);
        }

        /// Notes on each bound the sizes of the index-clamped checks of it (isIndexClamped()), whose limit,
        /// bound − size, its definition then makes once (makeBoundsLess()): every check of it shares the one
        /// register wherever the definition dominates, a loop's body too, rather than making it in each
        /// block.
        void noteBoundSizes()
        {
            for (auto const index: std::views::iota(uint32_t { 0 }, _function.instructionCount()))
            {
                auto const operation = _function.instruction(index).operation;
                if ((operation != Operation::CheckMemory && operation != Operation::CheckMemoryContained)
                    || _coverage[index] == Coverage::Folded
                    || _function.typeOf(operandsOf(index)[0]) != Type::I32 || !isIndexClamped(index))
                    continue;
                auto const size = immediatesOf(index)[2];
                if (std::has_single_bit(size) && std::countr_zero(size) < BoundLessSizes)
                    _boundSizes[std::to_underlying(operandsOf(index)[2])] |=
                        static_cast<uint8_t>(1U << static_cast<unsigned>(std::countr_zero(size)));
            }
        }

        /// Makes bound − size in a register of its own for every size noteBoundSizes() noted on @p value,
        /// just defined: a sub immediate (a size is at most 16 bytes), which the memory's declared minimum
        /// keeps from wrapping (memoryClampOf()).
        void makeBoundsLess(ValueId value)
        {
            auto const sizes = _boundSizes[std::to_underlying(value)];
            for (auto const bit: std::views::iota(uint8_t { 0 }, BoundLessSizes))
            {
                if ((sizes & (1U << bit)) == 0)
                    continue;
                auto const limit = _writer.create(RegisterClass::General);
                _writer.emit(Mnemonic::SubImmediateX,
                             { _writer.def(limit),
                               _writer.use(registerOf(value)),
                               immediate(int64_t { 1 } << bit),
                               immediate(0) });
                _boundsLess[(std::size_t { std::to_underlying(value) } * BoundLessSizes) + bit] =
                    std::to_underlying(limit);
            }
        }

        /// The limit of the index-clamped check at @p index of @p size its bound's definition made
        /// (makeBoundsLess()), if it did.
        [[nodiscard]] std::optional<VirtualRegister> boundLessMade(uint32_t index,
                                                                   uint64_t size) const noexcept
        {
            if (!std::has_single_bit(size) || std::countr_zero(size) >= BoundLessSizes)
                return std::nullopt;
            auto const made =
                _boundsLess[(std::size_t { std::to_underlying(operandsOf(index)[2]) } * BoundLessSizes)
                            + static_cast<std::size_t>(std::countr_zero(size))];
            if (made == intermediate::Unnumbered)
                return std::nullopt; // uncovered(every-noted-limit-is-made)
            return VirtualRegister { made };
        }

        /// @p check with its clamp, and for an index-clamped one its limit: bound − size, made once per
        /// block, bound and size (a `sub` immediate: a check's size is at most MaximumCheckSpan) and shared
        /// by every check of them in the block.
        [[nodiscard]] MemoryCheck clampedFor(uint32_t index, MemoryCheck check)
        {
            check.clamp = clampOf(index);
            if (!isIndexClamped(index))
                return check;
            if (auto const made = boundLessMade(index, check.size))
            {
                check.limit = made;
                return check;
            }
            auto& limit = _boundLess[std::to_underlying(operandsOf(index)[2])];
            if (!limit || limit->block != _blockOf[index] || limit->size != check.size)
            {
                auto const encoded = encodeArithmeticImmediate(static_cast<int64_t>(check.size));
                Require(encoded.has_value() && encoded->sign == ImmediateSign::AsIs);
                auto const reg = _writer.create(RegisterClass::General);
                _writer.emit(Mnemonic::SubImmediateX,
                             { _writer.def(reg),
                               _writer.use(check.bound),
                               immediate(encoded->immediate12),
                               immediate(encoded->shift == ImmediateShift::Lsl12 ? 1 : 0) });
                limit = BoundLess { .block = _blockOf[index], .size = check.size, .reg = reg };
            }
            check.limit = limit->reg;
            return check;
        }

        /// @p check as checkMemory32() takes it: index-clamped with its limit (clampedFor()), and its index
        /// the register a W write defined, or else widened where its checks share it (widenedFor()).
        [[nodiscard]] MemoryCheck clampedOrWidenedFor(uint32_t index, MemoryCheck check)
        {
            // An index a W instruction of its own wrote is zero-extended already: its register is its
            // widening, and no W move is made of it.
            if (isZeroExtendedI32(operandsOf(index)[0]))
                check.widenedIndex = registerOf(operandsOf(index)[0]);
            auto const clamped = clampedFor(index, check);
            return clamped.widenedIndex ? clamped : widenedFor(index, clamped);
        }

        /// @p check of the 32-bit memory check at @p index, given its index's widening where checks share it:
        /// where its index is that of another check and the check reads it widened (index-clamped, or an end
        /// that is an add of it: takesAWidenedIndex()), the index zero-extended once in its block (a W move),
        /// each check of it there reading that.
        [[nodiscard]] MemoryCheck widenedFor(uint32_t index, MemoryCheck check)
        {
            auto const value = operandsOf(index)[0];
            if ((!check.limit && !takesAWidenedIndex(check))
                || _checkedIndexUses[std::to_underlying(value)] < 2)
                return check;
            auto& widened = _widened[std::to_underlying(value)];
            if (!widened || widened->first != _blockOf[index])
            {
                auto const low = _writer.create(RegisterClass::General);
                _writer.emit(Mnemonic::OrrW,
                             { _writer.def(low), zeroRegister(machine::OperandRole::Use), use(value) });
                widened = std::pair { _blockOf[index], low };
            }
            check.widenedIndex = widened->second;
            return check;
        }

        /// v128.const at @p index (EmitterKind::VectorConstant).
        void emitVectorConstant(uint32_t index)
        {
            auto const immediates = immediatesOf(index);
            auto const low = immediates[0];
            auto const high = immediates[1];
            auto const result = resultOf(index);
            if (low == high && encodeVectorModifiedImmediate(low))
            {
                _writer.emit(Mnemonic::VectorModifiedImmediate,
                             { _writer.def(result), immediate(static_cast<int64_t>(low)) });
                return;
            }
            // Every other constant is the module pool's, which adrp and ldr q reach (P5b Decision D11).
            _writer.emit(Pseudo::LoadVectorConstant,
                         { _writer.def(result),
                           immediate(static_cast<int64_t>(low)),
                           immediate(static_cast<int64_t>(high)) });
        }

        /// The vector sequence @p sequence of the instruction at @p index: each step's form of its operands,
        /// each register in the role its encoding row gives it, the temporaries created as a step first names
        /// them (VectorSequences.hpp).
        void emitSequence(VectorSequence sequence, uint32_t index)
        {
            auto const& row = vectorSequenceRow(sequence);
            auto const operands = operandsOf(index);
            // The result and each temporary, created as a step first names it; the operands' own registers.
            auto created = std::pmr::map<SequenceSlot, VirtualRegister> { &_memory };
            auto const registerFor = [&](SequenceSlot slot) -> VirtualRegister {
                switch (slot)
                {
                    case SequenceSlot::Operand0: return registerOf(operands[0]);
                    case SequenceSlot::Operand1: return registerOf(operands[1]);
                    case SequenceSlot::Operand2: return registerOf(operands[2]);
                    default: break;
                }
                if (auto const found = created.find(slot); found != created.end())
                    return found->second;
                auto const reg = [&] {
                    if (slot == SequenceSlot::Result)
                        return resultOf(index);
                    if (slot == SequenceSlot::General0 || slot == SequenceSlot::General1)
                        return _writer.create(RegisterClass::General);
                    return _writer.createVector();
                }();
                created.emplace(slot, reg);
                return reg;
            };
            for (auto const& step: std::span { row.steps.data(), row.count })
            {
                if (step.kind == SequenceStepKind::Constant)
                {
                    _writer.emit(Pseudo::MoveConstant,
                                 { _writer.def(registerFor(step.operands[0].slot)),
                                   immediate(static_cast<int64_t>(step.constant)),
                                   immediate(std::to_underlying(OperandWidth::X64)) });
                    continue;
                }
                auto const& encoding = encodingRow(step.form);
                auto stepOperands = std::array<MachineOperand, MaximumSequenceOperands> {};
                for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
                {
                    auto const& operand = step.operands[position];
                    switch (operand.slot)
                    {
                        case SequenceSlot::Immediate:
                            stepOperands[position] = immediate(operand.value);
                            break;
                        case SequenceSlot::Condition:
                            stepOperands[position] =
                                conditionOperand(static_cast<ConditionCode>(operand.value));
                            break;
                        case SequenceSlot::Zero:
                            stepOperands[position] = zeroRegister(registerRoleOf(encoding, position));
                            break;
                        default:
                            stepOperands[position] =
                                machine::RegisterOperand { .name = _machine.name(registerFor(operand.slot)),
                                                           .role = registerRoleOf(encoding, position) };
                            break;
                    }
                }
                _writer.emit(step.form, std::span<MachineOperand const> { stepOperands.data(), step.count });
            }
        }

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
        /// Per IR block, the block of its one incoming edge; Unnumbered where it has another (the entry
        /// block's from the machine function's entry) or none.
        std::pmr::vector<uint32_t> _onlyPredecessor;
        std::pmr::vector<Type> _resultTypes;           ///< The function's results.
        std::optional<VirtualRegister> _resultArea {}; ///< The caller's result area, when it passes one.
        std::pmr::vector<uint32_t>
            _leaderStamp;                      ///< Per IR block, the terminator that last led an edge to it.
        std::pmr::vector<std::size_t> _leader; ///< Per IR block, that terminator's leading target to it.
        /// Per value, the guard-page address its guard defines (IndexedAddress), which its accesses read;
        /// none for every other value.
        std::pmr::vector<std::optional<IndexedAddress>> _indexed;
        std::pmr::vector<uint32_t> _checkedIndexUses; ///< Per value, the memory checks it is the index of.
        /// Per value, its widening (widenedFor()) and the IR block it was made in; none before it is
        /// made.
        std::pmr::vector<std::optional<std::pair<uint32_t, VirtualRegister>>> _widened;
        /// A block's bound − size register (clampedFor()): the block and size it was made for.
        struct BoundLess
        {
            uint32_t block = 0;     ///< The IR block it was made in.
            uint64_t size = 0;      ///< The size it subtracts.
            VirtualRegister reg {}; ///< It.
        };
        /// Per bound value, its latest bound − size register; none before one is made.
        std::pmr::vector<std::optional<BoundLess>> _boundLess;
        /// Per value, the sizes (bit k for 2^k bytes) of the index-clamped checks it bounds
        /// (noteBoundSizes()).
        std::pmr::vector<uint8_t> _boundSizes;
        /// Per value and size bit, the bound − size register its definition made (makeBoundsLess()), or
        /// Unnumbered.
        std::pmr::vector<uint32_t> _boundsLess;
        /// Per value, whether its register's upper half is known zero (noteUpperHalves()).
        std::pmr::vector<UpperHalf> _upperHalves;
        /// Per IR value, the GC heap's registers its heapBase loaded (P20b): what the accesses of that base
        /// check their objects against. A heapBase's value dominates its uses, so its registers do too.
        std::pmr::vector<std::optional<HeapRegisters>> _heaps { &_memory };
        /// One object an access of this block checked against a heapBase's bound (D12).
        struct CheckedAccess
        {
            ValueId base;          ///< The heapBase the object was checked under.
            ValueId object;        ///< The object's Ref.
            CheckedObject checked; ///< Its offset, pointer and length, and the reach checked so far.
        };
        /// The objects this block and the blocks that dominate it checked, so that a later access of one
        /// under the same heapBase reuses its offset and checks only a further reach (P20b). A heapBase
        /// lives within one stretch between collection sites (the verifier's heap-address rule), so an
        /// object a collection may have moved is never found under it. Each block starts from its immediate
        /// dominator's list as that block's walk left it, so that every reuse is dominated by its check.
        std::pmr::vector<CheckedAccess> _checkedAccesses { &_memory };
        uint32_t _entryInstruction = 0; ///< Pseudo::Entry, in the entry block.
        /// Whether the frame's counts are charged or only checked (intermediate::frameAccountingOf()).
        intermediate::FrameAccounting _frameAccounting;
        std::optional<uint32_t> _entryCountdownLoad {}; ///< entryCountdownLoad(), which emitEntry() binds.
        /// The view load the one before it read by one ldp (viewLoadPairedWith()); none before one.
        std::optional<uint32_t> _pairedViewLoad {};
        /// The countdown the FunctionEntry poll left, copied where no load of it takes it but a direct tail
        /// call hands it over (tailCallsHandTheEntryCountdown()).
        std::optional<VirtualRegister> _entryCountdown {};
        uint64_t _handled = 0;                     ///< The work done, every phase's (poll()).
        uint64_t _nextPoll = CancellationInterval; ///< The work at which poll() next asks.
        /// The clobbers of the call the row being emitted makes: every register where it is a safepoint with
        /// exception edges (P5b Decision D15).
        machine::ClobberScope _callClobbers = machine::ClobberScope::Unpreserved;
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
            case EmitterKind::SameRegister: define(index, registerOf(operands[0])); return;
            case EmitterKind::Constant: {
                // The register holds the constant from here on, which the allocator may emit again rather
                // than spill: a 32-bit one zero-extended, as its w form writes it.
                auto const bits = immediatesOf(index)[0] & maskOf(width);
                auto const result = resultOf(index);
                _machine.noteRegisterConstant(result, bits);
                _writer.emit(Pseudo::MoveConstant,
                             { _writer.def(result),
                               immediate(static_cast<int64_t>(bits)),
                               immediate(std::to_underlying(width)) });
            }
                return;
            case EmitterKind::FloatConstant:
                floatConstant(
                    _writer, floatWidthOf(instruction.type), immediatesOf(index)[0], resultOf(index));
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
            case EmitterKind::ShiftedRegister: emitShiftedRegister(index, emitter, operands, width); return;
            case EmitterKind::MultiplyAccumulate: emitMultiplyAccumulate(index, emitter, operands); return;
            case EmitterKind::Multiply:
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               use(operands[0]),
                               use(operands[1]),
                               zeroRegister(machine::OperandRole::Use) });
                return;
            case EmitterKind::CarryChain: emitCarryChain(index, emitter, operands); return;
            case EmitterKind::WideProduct: {
                // Both factors are read again by the high half's instruction, so the low result's register
                // holds neither.
                auto const halves = std::array { _writer.create(RegisterClass::General),
                                                 _writer.create(RegisterClass::General) };
                _writer.emit(emitter.form,
                             { _writer.def(halves[0]),
                               use(operands[0]),
                               use(operands[1]),
                               zeroRegister(machine::OperandRole::Use) });
                _writer.emit(emitter.alternate,
                             { _writer.def(halves[1]), use(operands[0]), use(operands[1]) });
                defineAll(index, halves);
            }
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
            case EmitterKind::RotateImmediate: emitRotateImmediate(index, emitter, operands, width); return;
            case EmitterKind::VectorShiftImmediate: {
                // Wasm takes the count modulo the lane's bits; sshr and ushr encode 1 … bits, so a count of 0
                // is the alternate, shl #0.
                auto const bits = uint64_t { emitter.parameter };
                auto const count = *constantOf(operands[1]) & (bits - 1);
                _writer.emit(count == 0 ? emitter.alternate : emitter.form,
                             { _writer.def(resultOf(index)),
                               use(operands[0]),
                               immediate(static_cast<int64_t>(count)) });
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
            case EmitterKind::Divide:
            case EmitterKind::Remainder: {
                auto const division =
                    Division { .width = width,
                               .divide = emitter.form,
                               .remainder = emitter.kind == EmitterKind::Remainder
                                                ? std::optional { emitter.alternate }
                                                : std::nullopt,
                               .overflow = static_cast<DivisionOverflow>(emitter.parameter) };
                define(index, divide(_writer, division, registerOf(operands[0]), registerOf(operands[1])));
            }
                return;
            case EmitterKind::DivideByConstant: {
                // RhsNonZeroConstant matched a nonzero divisor, and only I32 roots have the rows.
                auto const plan =
                    machine::unsignedDivision32(static_cast<uint32_t>(*constantOf(operands[1])));
                Require(plan.has_value());
                define(index,
                       divideUnsignedByConstant(_writer,
                                                *plan,
                                                static_cast<DivisionResult>(emitter.parameter),
                                                registerOf(operands[0])));
            }
                return;
            case EmitterKind::TruncateChecked: {
                // Every TruncateChecked row's root has bounds (EveryCheckedTruncationHasBounds).
                auto const bounds = intermediate::truncationBoundsOf(instruction.operation)
                                        .value_or(intermediate::TruncationBoundRow {});
                auto const truncation =
                    CheckedTruncation { .source = floatWidthOf(_function.typeOf(operands[0])),
                                        .convert = emitter.form,
                                        .lowerBits = bounds.lower,
                                        .upperBits = bounds.upper };
                define(index, truncateChecked(_writer, truncation, registerOf(operands[0])));
            }
                return;
            case EmitterKind::CopySign:
                define(index,
                       copySign(_writer,
                                floatWidthOf(instruction.type),
                                registerOf(operands[0]),
                                registerOf(operands[1])));
                return;
            case EmitterKind::CanonicalizeNan:
                define(index,
                       canonicalizeNan(_writer, floatWidthOf(instruction.type), registerOf(operands[0])));
                return;
            case EmitterKind::Select:
                emitCompareWithZero(emitter.form, operands[2]);
                emitSelect(index, ConditionCode::NotEqual);
                return;
            case EmitterKind::CompareSelect: emitSelect(index, emitFlags(foldedAt(index, 2))); return;
            case EmitterKind::LoadContext: emitLoadContext(index); return;
            case EmitterKind::StoreContext: {
                auto const& context = ContextValueTable[immediatesOf(index)[0]];
                Require(context.state.has_value()); // only the countdown is stored
                _writer.emit(Mnemonic::StrX, { use(operands[0]), stateAt(*context.state) });
            }
                return;
            // The countdown the block's trap sites after it store as they trap (Operations.def): each names
            // it, and its trap path stores it, so that no store runs on the path that does not trap.
            case EmitterKind::TrapCountdown: _writer.trapsStore(registerOf(operands[0])); return;
            case EmitterKind::CountdownPastEntry: {
                // subs carries unless it borrows, which only a countdown of 0 does: csel keeps that 0.
                auto const less = _writer.create(RegisterClass::General);
                _writer.emit(Mnemonic::SubsImmediateX,
                             { _writer.def(less), use(operands[0]), immediate(1), immediate(0) });
                _writer.emit(Mnemonic::CselX,
                             { _writer.def(resultOf(index)),
                               _writer.use(less),
                               use(operands[0]),
                               conditionOperand(ConditionCode::CarrySet) });
                return;
            }
            case EmitterKind::InterruptFlagAddress:
                _writer.emit(Mnemonic::LdrX,
                             { _writer.def(resultOf(index)), stateAt(ExecutionStateField::InterruptFlag) });
                return;
            case EmitterKind::Poll:
            case EmitterKind::PollCountdown:
            case EmitterKind::PollStored: emitPoll(index, emitter.kind, operands); return;
            case EmitterKind::EntryPoll: _machine.operands(_entryInstruction)[0] = immediate(1); return;
            case EmitterKind::EnterFrame:
                adjustFrameCounts(immediatesOf(index)[0],
                                  _frameAccounting == intermediate::FrameAccounting::Charged
                                      ? FrameSign::Charge
                                      : FrameSign::Check);
                return;
            case EmitterKind::EntryCharge: {
                auto entry = _machine.operands(_entryInstruction);
                entry[1] = immediate(std::to_underlying(entryFrameOf(_frameAccounting)));
                entry[2] = immediate(static_cast<int64_t>(immediatesOf(index)[0]));
            }
                return;
            case EmitterKind::LeaveFrame:
                // A frame only checked was never charged, and selects LeaveCheckedFrame: nothing to give
                // back.
                Require(_frameAccounting == intermediate::FrameAccounting::Charged);
                adjustFrameCounts(immediatesOf(index)[0], FrameSign::Release);
                return;
            case EmitterKind::Call: {
                auto const function = immediatesOf(index)[0];
                Require(function >= _context.importedFunctions);
                auto const codeIndex = static_cast<int64_t>(function - _context.importedFunctions);
                auto const lead = std::array { immediate(codeIndex) };
                auto const arguments = callArguments(index, 0);
                auto const results = resultTypesOf(index);
                defineAll(index,
                          emitCall(CallShape { .pseudo = Pseudo::CallDirect,
                                               .layout = pseudoRows::DirectLayout,
                                               .convention = _internal,
                                               .lead = lead,
                                               .arguments = arguments,
                                               .results = results,
                                               .stackBytes = TrailingStackBytes::WhereItHasAny }));
            }
                return;
            case EmitterKind::CallImport: {
                auto const calleeRow = importRow(immediatesOf(index)[0]);
                auto const arguments = callArguments(index, 0);
                auto const results = resultTypesOf(index);
                defineAll(index, callThroughRow(calleeRow, arguments, results));
            }
                return;
            case EmitterKind::TailCall: {
                auto const function = immediatesOf(index)[0];
                auto const arguments = callArguments(index, 0);
                if (function < _context.importedFunctions)
                {
                    // An import's row is gone through as return_call_indirect's: a Wasm import's code is
                    // jumped to, a host import's called, then this function returns (D7).
                    emitTailThroughRow(index, importRow(function), arguments);
                    return;
                }
                auto const callee = static_cast<uint32_t>(function - _context.importedFunctions);
                auto const pending = pendingReleaseOf(index);
                auto const lead =
                    std::array { immediate(static_cast<int64_t>(callee)),
                                 immediate(pending),
                                 immediate(static_cast<int64_t>(_context.module.frameCost(callee))),
                                 tailCountdown(index, pending) };
                emitTailCall(CallShape { .pseudo = Pseudo::TailCallDirect,
                                         .layout = pseudoRows::TailDirectLayout,
                                         .convention = _internal,
                                         .lead = lead,
                                         .arguments = arguments,
                                         .results = {},
                                         .stackBytes = TrailingStackBytes::WhereItHasAny });
                return;
            }
            case EmitterKind::TailCallIndirect: {
                // As CallIndirect: the row loadTableRow or checkFunctionReference returned.
                auto const check = definitionOf(operands[0]);
                Require(check.has_value()
                        && intermediate::rootGuardOf(_function.instruction(*check).operation)
                               == Operation::CheckFunctionReference);
                emitTailThroughRow(index, registerOf(operands[0]), callArguments(index, 1));
            }
                return;
            case EmitterKind::CallStub: {
                // The execution state and the instance context, then the operands, each one 64-bit word (an
                // I32's register holds it zero-extended).
                auto arguments = std::pmr::vector<CallValue> { &_memory };
                for (auto const pinned: { ExecutionStateRegister, InstanceContextRegister })
                {
                    auto const copy = _writer.create(RegisterClass::General);
                    _writer.emit(Mnemonic::OrrX,
                                 { _writer.def(copy),
                                   zeroRegister(machine::OperandRole::Use),
                                   physicalOperand(physical(pinned), machine::OperandRole::Use) });
                    arguments.push_back(CallValue { .reg = copy, .type = Type::Pointer });
                }
                for (auto const value: ownOperandsOf(index))
                    arguments.push_back(CallValue { .reg = registerOf(value), .type = Type::I64 });
                auto const lead = std::array { immediate(static_cast<int64_t>(immediatesOf(index)[0])) };
                auto const resultTypes = std::array { Type::I64, Type::I64 };
                auto const results = emitCall(CallShape { .pseudo = Pseudo::CallStub,
                                                          .layout = pseudoRows::StubLayout,
                                                          .convention = pseudoRows::Host,
                                                          .lead = lead,
                                                          .arguments = arguments,
                                                          .results = resultTypes });
                // The status is a uint32_t: its whole W register is tested (P5 amendment I8).
                _writer.emit(Pseudo::TrapIfPending, { _writer.use(results[0]) });
                if (instruction.results.count != 0)
                    define(index, results[1]);
            }
                return;
            case EmitterKind::CaughtValue: emitCaughtValue(index); return;
            case EmitterKind::Throw:
            case EmitterKind::ThrowReference: emitThrow(emitter.kind, index); return;
            case EmitterKind::TrapIf: emitTrapIf(index); return;
            case EmitterKind::CheckMemory: {
                auto const immediates = immediatesOf(index);
                auto const check = MemoryCheck {
                    .index = registerOf(operands[0]),
                    .base = registerOf(operands[1]),
                    .bound = registerOf(operands[2]),
                    .offset = immediates[1],
                    .size = immediates[2],
                    .spectre = spectreOf(_function.instruction(index).operation),
                    .barrier = _context.config.speculationBarrier,
                    .address = _coverage[index] == Coverage::AddressFolded ? AddressUse::FoldedIntoUser
                                                                           : AddressUse::Formed,
                    .indexMaximum = intermediate::knownBitsOf(_function, _definition, operands[0]).maximum
                };
                auto const pointer = _function.typeOf(operands[0]) == Type::I32
                                         ? checkMemory32(_writer, clampedOrWidenedFor(index, check))
                                         : checkMemory64(_writer, check);
                if (pointer)
                    define(index, *pointer);
            }
                return;
            case EmitterKind::GuardAddress:
                // Always of a checkMemory's register: the verifier refuses a guardAddress of a guard-page
                // address (FaultingRoot), so none moves an address of _indexed on.
                // Its root's select is the clamp, and 0 stays 0; a root that needs none has none to keep, nor
                // does an index-clamped one, whose select leaves the base (guardAddressSpectreOf()).
                define(index,
                       guardAddress(_writer,
                                    registerOf(operands[0]),
                                    immediatesOf(index)[0],
                                    guardAddressSpectreOf(operands[0]),
                                    _context.config.speculationBarrier));
                return;
            case EmitterKind::InBoundsAddress:
                define(index, inBoundsAddress(_writer, registerOf(operands[0]), immediatesOf(index)[1]));
                return;
            case EmitterKind::GuardPageAddress: emitGuardPageAddress(index); return;
            case EmitterKind::Load:
            case EmitterKind::Store: emitAccess(emitter, index); return;
            case EmitterKind::MemoryBase:
            case EmitterKind::MemoryBound: {
                auto const field =
                    emitter.kind == EmitterKind::MemoryBase ? MemoryViewField::Base : MemoryViewField::Bytes;
                define(index,
                       loadField(_writer,
                                 pointerAt(InstanceContextField::Memories, immediatesOf(index)[0]),
                                 layoutOf(field).offset,
                                 layoutOf(field).size));
            }
                return;
            case EmitterKind::CheckAlignment: {
                auto const immediates = immediatesOf(index);
                checkAlignment(_writer, registerOf(operands[0]), immediates[1], immediates[2]);
            }
                return;
            case EmitterKind::AtomicLoad: atomicLoad(_writer, atomicAccessOf(index), resultOf(index)); return;
            case EmitterKind::AtomicStore:
                atomicStore(_writer, atomicAccessOf(index), registerOf(operands[1]));
                return;
            case EmitterKind::AtomicReadModifyWrite:
                atomicReadModifyWrite(_writer,
                                      atomicAccessOf(index),
                                      static_cast<binary::AtomicOperation>(immediatesOf(index)[2]),
                                      static_cast<AtomicInstructions>(emitter.parameter),
                                      registerOf(operands[1]),
                                      resultOf(index));
                return;
            case EmitterKind::AtomicCompareExchange:
                atomicCompareExchange(_writer,
                                      atomicAccessOf(index),
                                      static_cast<AtomicInstructions>(emitter.parameter),
                                      registerOf(operands[1]),
                                      registerOf(operands[2]),
                                      resultOf(index));
                return;
            case EmitterKind::Fence: _writer.emit(emitter.form, {}); return;
            case EmitterKind::SharedMemorySize: {
                // A sequentially consistent read of the length the shared memory's view embeds (P21 D4):
                // ldar of its address.
                auto const& bytes = layoutOf(MemoryViewField::Bytes);
                Require(bytes.size == 8);
                auto const view = pointerAt(InstanceContextField::Memories, immediatesOf(index)[0]);
                auto const address = _writer.create(RegisterClass::General);
                _writer.emit(Mnemonic::AddImmediateX,
                             { _writer.def(address),
                               _writer.use(view),
                               immediate(static_cast<int64_t>(bytes.offset)),
                               immediate(0) });
                atomicLoad(_writer, AtomicAccess { .address = address, .bytes = 8 }, resultOf(index));
            }
                return;
            case EmitterKind::CheckTable: emitCheckTable(index); return;
            case EmitterKind::LoadTableElement:
            case EmitterKind::StoreTableElement: {
                auto const immediates = immediatesOf(index);
                auto const offsets = RefSlotOffsets { .word = static_cast<int64_t>(immediates[1]),
                                                      .row = static_cast<int64_t>(immediates[2]) };
                if (emitter.kind == EmitterKind::LoadTableElement)
                    define(index, loadRef(_writer, registerOf(operands[0]), offsets));
                else
                {
                    auto const rows = dispatchRows();
                    storeRef(_writer,
                             RefStore { .pointer = registerOf(operands[0]),
                                        .word = registerOf(operands[1]),
                                        .rows = rows,
                                        .capacity = dispatchCapacity(),
                                        .offsets = offsets,
                                        .spectre = _context.config.spectre,
                                        .barrier = _context.config.speculationBarrier });
                }
            }
                return;
            case EmitterKind::TableSize:
                define(index,
                       loadField(_writer,
                                 tableViewOf(immediatesOf(index)[0]),
                                 layoutOf(TableViewField::Size).offset,
                                 layoutOf(TableViewField::Size).size));
                return;
            case EmitterKind::LoadTableRow: {
                auto const immediates = immediatesOf(index);
                define(index,
                       loadTableRow(_writer,
                                    TableRowLoad { .slot = registerOf(operands[0]),
                                                   .index = registerOf(operands[1]),
                                                   .rowOffset = static_cast<int64_t>(immediates[1]),
                                                   .code = static_cast<runtime::TrapCode>(immediates[2]) }));
            }
                return;
            case EmitterKind::CheckFunctionReference:
                define(
                    index,
                    checkFunctionReference(_writer,
                                           FunctionReferenceCheck {
                                               .reference = registerOf(operands[0]),
                                               .nullness = isKnownNonNull(operands[0], index)
                                                               ? ReferenceNullness::KnownNonNull
                                                               : ReferenceNullness::Unknown,
                                               .rows = dispatchRows(),
                                               .capacity = dispatchCapacity(),
                                               .code = static_cast<runtime::TrapCode>(immediatesOf(index)[0]),
                                               .spectre = _context.config.spectre,
                                               .barrier = _context.config.speculationBarrier }));
                return;
            case EmitterKind::LoadDispatchType:
                define(index,
                       loadField(_writer,
                                 registerOf(operands[0]),
                                 layoutOf(FunctionDispatchField::TypeId).offset,
                                 layoutOf(FunctionDispatchField::TypeId).size));
                return;
            case EmitterKind::TypeId:
                define(index,
                       loadField(_writer,
                                 contextPointer(InstanceContextField::TypeIds),
                                 immediatesOf(index)[0] * sizeof(runtime::TypeId),
                                 sizeof(runtime::TypeId)));
                return;
            case EmitterKind::RefNull:
                _writer.emit(Pseudo::MoveConstant,
                             { _writer.def(resultOf(index)),
                               immediate(static_cast<int64_t>(
                                   uint64_t { std::to_underlying(runtime::RefKind::Null) }
                                   | (immediatesOf(index)[0] << intermediate::RefWordHeapKindShift))),
                               immediate(std::to_underlying(OperandWidth::X64)) });
                return;
            case EmitterKind::RefFunc: {
                auto const address = loadField(_writer,
                                               contextPointer(InstanceContextField::Functions),
                                               immediatesOf(index)[0] * sizeof(runtime::FuncAddr),
                                               sizeof(runtime::FuncAddr));
                auto const kinds = _writer.create(RegisterClass::General);
                _writer.emit(Pseudo::MoveConstant,
                             { _writer.def(kinds),
                               immediate(static_cast<int64_t>(
                                   uint64_t { std::to_underlying(runtime::RefKind::Func) }
                                   | (uint64_t { std::to_underlying(binary::AbstractHeapType::Func) }
                                      << intermediate::RefWordHeapKindShift))),
                               immediate(std::to_underlying(OperandWidth::X64)) });
                _writer.emit(Mnemonic::OrrShiftedX,
                             { _writer.def(resultOf(index)),
                               _writer.use(kinds),
                               _writer.use(address),
                               immediate(0),
                               immediate(intermediate::RefWordAddressShift) });
            }
                return;
            case EmitterKind::RefIsNull: {
                // The kind byte's test, then cset eq: csinc of the zero register on ne.
                emitRefKindTest(operands[0]);
                _writer.emit(Mnemonic::CsincW,
                             { _writer.def(resultOf(index)),
                               zeroRegister(machine::OperandRole::Use),
                               zeroRegister(machine::OperandRole::Use),
                               conditionOperand(ConditionCode::NotEqual) });
            }
                return;
            case EmitterKind::LoadGlobal:
            case EmitterKind::StoreGlobal: emitGlobal(emitter.kind, index); return;
            case EmitterKind::CallIndirect: {
                // Its first operand is loadTableRow's or checkFunctionReference's row (GuardedUseTable),
                // whose host-call path reads the function address from the row.
                auto const check = definitionOf(operands[0]);
                Require(check.has_value()
                        && intermediate::rootGuardOf(_function.instruction(*check).operation)
                               == Operation::CheckFunctionReference);
                auto const arguments = callArguments(index, 1);
                auto const results = resultTypesOf(index);
                defineAll(index, callThroughRow(registerOf(operands[0]), arguments, results));
            }
                return;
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
            case EmitterKind::Switch: {
                auto const labels = edgesOf(index);
                auto switchOperands = std::pmr::vector<MachineOperand> { &_memory };
                switchOperands.reserve(labels.size() + 3);
                switchOperands.push_back(use(operands[0]));
                switchOperands.push_back(immediate(static_cast<int64_t>(labels.size() - 1)));
                // The barrier after the index's clamp, which is a select whatever the guard: none without the
                // guard.
                switchOperands.push_back(immediate(std::to_underlying(
                    _context.config.spectre == SpectreGuard::Disabled ? SpeculationBarrier::None
                                                                      : _context.config.speculationBarrier)));
                for (auto const label: labels)
                    switchOperands.push_back(labelOf(label));
                _writer.emit(Pseudo::Switch, switchOperands);
            }
                return;
            case EmitterKind::Return: emitReturn(index); return;
            case EmitterKind::Trap:
                _machine.setEdges(_writer.block(), {});
                _writer.emitTrap(Pseudo::Trap, { immediate(static_cast<int64_t>(immediatesOf(index)[0])) });
                return;
            case EmitterKind::HighHalf: {
                auto const high = highHalfOf(index);
                Require(high.has_value()); // HighHalfOperand matched it
                auto const widened = _writer.createVector();
                _writer.emit(emitter.form, { _writer.def(widened), use(high->second) });
                _writer.emit(emitter.alternate, { _writer.def(resultOf(index)), _writer.use(widened) });
            }
                return;
            case EmitterKind::ByLaneZero: {
                // The product commutes: the other operand by lane 0 of the splat's scalar, which is its
                // register's lane 0.
                auto const splat = splatOperandOf(index);
                Require(splat.has_value()); // SplatOperand matched it
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)),
                               use(operands[1 - splat->second]),
                               use(operandsOf(splat->first)[0]) });
            }
                return;
            case EmitterKind::SwappedBinary:
                _writer.emit(emitter.form,
                             { _writer.def(resultOf(index)), use(operands[1]), use(operands[0]) });
                return;
            case EmitterKind::VectorSequence:
                emitSequence(static_cast<VectorSequence>(emitter.parameter), index);
                return;
            case EmitterKind::Steps: emitStepRow(static_cast<StepRowId>(emitter.parameter), index); return;
            case EmitterKind::CanonicalizeNanVector:
                emitSequence(static_cast<Type>(immediatesOf(index)[0]) == Type::F32
                                 ? VectorSequence::CanonicalizeNanSingles
                                 : VectorSequence::CanonicalizeNanDoubles,
                             index);
                return;
            case EmitterKind::VectorConstant: emitVectorConstant(index); return;
            case EmitterKind::VectorLoad: emitVectorLoad(index); return;
            case EmitterKind::LaneLoad:
            case EmitterKind::LaneStore: emitLaneAccess(emitter.kind, index); return;
            case EmitterKind::ExtractLane: emitExtractLane(index); return;
            case EmitterKind::ReplaceLane: emitReplaceLane(index); return;
            case EmitterKind::Shuffle: emitShuffle(index); return;
            case EmitterKind::HeapBase:
            case EmitterKind::LoadField:
            case EmitterKind::StoreField:
            case EmitterKind::ArrayLength:
            case EmitterKind::CheckArrayIndex:
            case EmitterKind::TestCast:
            case EmitterKind::AllocateObject:
            case EmitterKind::ReserveObject:
            case EmitterKind::BulkArray:
            case EmitterKind::CopyArrayInline:
            case EmitterKind::RefEq:
            case EmitterKind::RefI31:
            case EmitterKind::I31Get:
            case EmitterKind::ConvertView: emitAggregate(emitter, index); return;
            // uncovered-begin(unlowered-refused-before-emission)
            case EmitterKind::Unlowered:
                // Refused before emitRow(): no row of this kind emits anything.
                Require(false);
                return;
                // uncovered-end(unlowered-refused-before-emission)
        }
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

    CheckedObject& FunctionSelection::checkedArray(ValueId base, ValueId array)
    {
        auto& checked = checkedObject(base, array, garbagecollection::ArrayHeaderBytes);
        std::ignore = checkedArrayLength(_writer, heapOf(base), checked);
        return checked;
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
            {
                auto const [base, displacement] = scratchCellOf(cells, static_cast<uint64_t>(cell));
                transferCell(
                    registerOf(value), _function.typeOf(value), base, displacement, SaveTransfer::Save);
            }
        }
        // The instruction and its two immediates, each one 64-bit word.
        auto words = std::array<VirtualRegister, 3> {};
        for (auto const [position, word]: core::views::enumerate(std::array { opcode, a, b }))
        {
            auto const reg = _writer.create(RegisterClass::General);
            _writer.emit(Pseudo::MoveConstant,
                         { _writer.def(reg),
                           immediate(static_cast<int64_t>(word)),
                           immediate(std::to_underlying(OperandWidth::X64)) });
            words[static_cast<std::size_t>(position)] = reg;
        }
        auto const value = callStubOf(stub, words);
        if (_function.instruction(index).results.count != 0)
            define(index, value);
    }

    VirtualRegister FunctionSelection::callStubOf(RuntimeStub stub, std::span<VirtualRegister const> words)
    {
        // The execution state and the instance context, then the words, as CallStub's.
        auto arguments = std::pmr::vector<CallValue> { &_memory };
        for (auto const pinned: { ExecutionStateRegister, InstanceContextRegister })
        {
            auto const copy = _writer.create(RegisterClass::General);
            _writer.emit(Mnemonic::OrrX,
                         { _writer.def(copy),
                           zeroRegister(machine::OperandRole::Use),
                           physicalOperand(physical(pinned), machine::OperandRole::Use) });
            arguments.push_back(CallValue { .reg = copy, .type = Type::Pointer });
        }
        for (auto const word: words)
            arguments.push_back(CallValue { .reg = word, .type = Type::I64 });
        auto const lead = std::array { immediate(static_cast<int64_t>(std::to_underlying(stub))) };
        auto const resultTypes = std::array { Type::I64, Type::I64 };
        auto const results = emitCall(CallShape { .pseudo = Pseudo::CallStub,
                                                  .layout = pseudoRows::StubLayout,
                                                  .convention = pseudoRows::Host,
                                                  .lead = lead,
                                                  .arguments = arguments,
                                                  .results = resultTypes });
        // The status is a uint32_t: its whole W register is tested (P5 amendment I8).
        _writer.emit(Pseudo::TrapIfPending, { _writer.use(results[0]) });
        return results[1];
    }

    void FunctionSelection::emitFieldAccess(EmitterKind kind, uint32_t index)
    {
        // [address + uxtw(object's offset) + offset]: a struct's field off heapBase, its object checked here;
        // an array's element off checkArrayIndex's address, which checked the element.
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const address = operands[0];
        auto const object = registerOf(operands[1]);
        auto const fieldOffset = immediates[0];
        auto const size = static_cast<uint8_t>(immediates[1]);
        auto const definition = definitionOf(address);
        Require(definition.has_value());
        auto const& defining = _function.instruction(*definition);
        auto pointer = VirtualRegister {};
        if (defining.operation == Operation::CheckArrayIndex)
        {
            // An element's array was checked by its checkArrayIndex, under that check's heapBase: its offset
            // is reused where this block holds it.
            auto const offset =
                elementObjectOffset(_function.operands(defining.operands)[0], operands[1], object);
            pointer = objectPointer(_writer, registerOf(address), offset);
        }
        else
        {
            auto& checked = checkedObject(address, operands[1], fieldOffset + size);
            if (!checked.pointer)
                checked.pointer = objectPointer(_writer, registerOf(address), checked.offset);
            pointer = *checked.pointer;
        }
        auto const field = fieldOperand(_writer, pointer, fieldOffset, size);
        if (kind == EmitterKind::StoreField)
        {
            // A Ref field is its word, stored as an I64's; a vector's 16 bytes by stur q or str q.
            auto const valueType = _function.typeOf(operands[2]);
            auto const& form = storeFormOf(valueType == Type::Ref ? Type::I64 : valueType, size);
            _writer.emit(mnemonicOf(form, field.form), { use(operands[2]), field.operand });
            return;
        }
        auto const loaded = static_cast<Type>(immediates[3]);
        auto const result = resultOf(index);
        if (loaded == Type::V128)
        {
            _writer.emit(field.form == AccessForm::Scaled ? Mnemonic::LdrQ : Mnemonic::LdurQ,
                         { _writer.def(result), field.operand });
            return;
        }
        // A Ref is its word, an I64's; a full-width field, a float's among them, has nothing to extend.
        auto const type = loaded == Type::Ref ? Type::I64 : loaded;
        auto extension = static_cast<intermediate::Extension>(immediates[2]);
        if (size == intermediate::typeRow(type).bytes)
            extension = intermediate::Extension::Zero;
        _writer.emit(mnemonicOf(loadFormOf(type, size, extension), field.form),
                     { _writer.def(result), field.operand });
    }

    void FunctionSelection::emitAggregate(Emission const& emitter, uint32_t index)
    {
        using binary::Opcode;
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const spectre = _context.config.spectre;
        switch (emitter.kind)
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
            case EmitterKind::StoreField: emitFieldAccess(emitter.kind, index); return;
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
                                                      .spectre = spectre,
                                                      .barrier = _context.config.speculationBarrier }));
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
                auto const& module = _context.module.module();
                auto const isFunction =
                    std::holds_alternative<binary::FuncType>(module.types.at(typeIndex).composite);
                auto const target = loadField(_writer,
                                              contextPointer(InstanceContextField::TypeIds),
                                              uint64_t { typeIndex } * sizeof(runtime::TypeId),
                                              sizeof(runtime::TypeId));
                define(
                    index,
                    testDefinedCast(
                        _writer,
                        DefinedCast { .heap = heapOf(operands[0]),
                                      .reference = reference,
                                      .target = target,
                                      .depth = supertypeDepthOf(module, typeIndex),
                                      .referent = isFunction ? CastReferent::Function : CastReferent::Object,
                                      .nullable = nullable,
                                      .rows = isFunction ? dispatchRows() : VirtualRegister {},
                                      .capacity = isFunction ? dispatchCapacity() : VirtualRegister {},
                                      .spectre = spectre,
                                      .barrier = _context.config.speculationBarrier }));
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
                std::ignore = callStubOf(RuntimeStub::CopyElements,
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
} // namespace

std::expected<machine::MachineFunction, CompileError> Selector::select(
    intermediate::Function const& function, machine::SelectionContext const& context)
{
    return FunctionSelection { function, context, _features, *_internal, _table, _ranges, _statistics }.run();
}

} // namespace isoline::compiler::arm64
