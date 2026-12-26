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
#include <isoline/compiler/machine/ConstantDivision.hpp>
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

    /// The internal convention's result registers: rax and rdx, then xmm0 and xmm1, which Pseudo::Return
    /// reads by position (Slot::ResultRegister, #541's L3).
    constexpr auto ReturnRegisterCount = std::size_t { 4 };

    /// No result: what a result register a return passes nothing in takes.
    constexpr auto NoReturnedValue = std::numeric_limits<uint32_t>::max();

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

    /// An operand that an operation reads only as an access's address: a guard's address may fold into it,
    /// [base + index + displacement], without a register of its own (GuardedAddress).
    struct AddressOperand
    {
        Operation operation; ///< The operation.
        uint8_t operand;     ///< Which of its operands.
    };

    /// Every operand read only as an address. guardAddress's moves an index-clamped address on by its delta
    /// (intermediate::MemoryClamp::Index), emitting nothing; clampAddress's dominating guard gives it only
    /// its selected index (StepRows.def's ClampAddress).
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

    /// How a step row's forms are made of the instruction, where the selection row cannot name them: by its
    /// type, size and extension (a load's), or by its value's (a store's).
    enum class FormChoice : uint8_t
    {
        Load,           ///< Its form the LoadFormTable row of the instruction's type, size and extension.
        Store,          ///< Its form the StoreFormTable row of the stored value's type and the size.
        StoreImmediate, ///< That row's immediate form, its constant operand the immediate that form holds.
        /// An atomic store's: the width's xchg, its alternate the copy (mov r64 of 8 bytes, else mov r32).
        AtomicStore,
        /// An atomic read-modify-write's: a loop's the width's load; else the width's xchg or lock xadd, its
        /// alternate the copy, its chosen forms the copy's neg and the width's wrap.
        AtomicReadModifyWrite,
        /// An atomic compare-exchange's: the width's lock cmpxchg, its alternate the width's wrap.
        AtomicCompareExchange,
        AtomicUnused,          ///< The lock form in memory of a register (inMemoryFormOf()).
        AtomicUnusedImmediate, ///< That of an imm8, its constant operand the imm8 (inMemoryImmediateOf()).
        StoredUnused,          ///< The plain form in memory of the folded operation's register operand.
        StoredUnusedImmediate, ///< That of its constant, as an imm8.
        GlobalLoad,            ///< A global's: the load of its type (valueFormOf()).
        GlobalStore,           ///< The store of its value's type.
        FieldLoad,             ///< A field's: a Ref's mov r64, a V128's movdqu, else its LoadFormTable row.
        FieldStore, ///< The StoreFormTable row of its value's type (a Ref's word an I64's) and size.
        /// A select's folded comparison's, of its operand 2 (#541's L9): its cmp, test or ucomis the chosen
        /// form 0, its immediate the constant operand (Fact::FoldedImmediate), or its word in memory
        /// (Fact::FoldedMemory); Fact::FoldedFloat where it is a float ordering.
        FoldedComparison,
        /// A branch's or a trap's folded comparison, of its operand 0 (#541's L1): as FoldedComparison's.
        FoldedComparisonFirst,
        /// A memory.copy's (#541's L7): its constant operand the offset span of its two memories, operands 0
        /// and 1 (copyOffsetSpanOf() of the smaller declared minimum).
        CopySpan,
        FillSpan, ///< A memory.fill's: its constant operand the offset span of its memory, operand 0.
    };

    /// One step row whose forms a FormChoice makes.
    struct FormChoiceRow
    {
        StepRowId row;     ///< The step row.
        FormChoice choice; ///< How its forms are made.
    };

    /// Every step row whose forms the instruction chooses.
    inline constexpr auto FormChoiceTable = std::to_array<FormChoiceRow>({
        { StepRowId::Load, FormChoice::Load },
        { StepRowId::Store, FormChoice::Store },
        { StepRowId::StoreImmediate, FormChoice::StoreImmediate },
        { StepRowId::AtomicStore, FormChoice::AtomicStore },
        { StepRowId::AtomicReadModifyWrite, FormChoice::AtomicReadModifyWrite },
        { StepRowId::AtomicCompareExchange, FormChoice::AtomicCompareExchange },
        { StepRowId::AtomicUnusedReadModifyWrite, FormChoice::AtomicUnused },
        { StepRowId::AtomicUnusedReadModifyWriteImmediate, FormChoice::AtomicUnusedImmediate },
        { StepRowId::StoredReadModifyWrite, FormChoice::StoredUnused },
        { StepRowId::StoredReadModifyWriteImmediate, FormChoice::StoredUnusedImmediate },
        { StepRowId::LoadGlobal, FormChoice::GlobalLoad },
        { StepRowId::StoreGlobal, FormChoice::GlobalStore },
        { StepRowId::LoadField, FormChoice::FieldLoad },
        { StepRowId::StoreField, FormChoice::FieldStore },
        { StepRowId::CompareSelect, FormChoice::FoldedComparison },
        { StepRowId::BranchCompare, FormChoice::FoldedComparisonFirst },
        { StepRowId::TrapIfCompare, FormChoice::FoldedComparisonFirst },
        { StepRowId::CopyMemory, FormChoice::CopySpan },
        { StepRowId::SharedCopyMemory, FormChoice::CopySpan },
        { StepRowId::FillMemory, FormChoice::FillSpan },
        { StepRowId::SharedFillMemory, FormChoice::FillSpan },
    });

    /// Each step row's FormChoice, by its StepRowId, none for a row whose instruction chooses no forms: what
    /// formChoiceOf() reads, made at build time rather than searched for each instruction.
    inline constexpr auto FormChoices = [] {
        auto choices = std::array<std::optional<FormChoice>, StepRowTable.size()> {};
        for (auto const& row: FormChoiceTable)
            choices[std::to_underlying(row.row)] = row.choice;
        return choices;
    }();

    /// The FormChoice of @p row, if the instruction chooses its forms.
    [[nodiscard]] constexpr std::optional<FormChoice> formChoiceOf(StepRowId row) noexcept
    {
        return FormChoices[std::to_underlying(row)];
    }

    /// The step rows the selector emits before a step row, for the same instruction, in order (#541's L9):
    /// the checks of the arrays whose registers the row names through the block's check
    /// (StepProvider::CheckedArray), made where the block has made none.
    struct StepRowPrelude
    {
        StepRowId row;                     ///< The row.
        std::array<StepRowId, 4> preludes; ///< The rows before it; the first `count`.
        std::size_t count = 0;             ///< How many.
    };

    /// Every step row that has rows before it: an array's check, what a call passes on the stack, in memory
    /// and of its caller's (#541's L4), and a throw's payload (#541's L6).
    inline constexpr auto StepRowPreludes = std::to_array<StepRowPrelude>({
        { .row = StepRowId::CheckArrayIndex,
          .preludes = { StepRowId::ArrayCheck, StepRowId::ArrayCheck },
          .count = 1 },
        { .row = StepRowId::ArrayLength,
          .preludes = { StepRowId::ArrayCheck, StepRowId::ArrayCheck },
          .count = 1 },
        { .row = StepRowId::CopyArrayInline,
          .preludes = { StepRowId::ArrayCheck, StepRowId::SourceArrayCheck },
          .count = 2 },
        { .row = StepRowId::Call,
          .preludes = { StepRowId::PassArguments, StepRowId::PassResultArea },
          .count = 2 },
        { .row = StepRowId::CallImport,
          .preludes = { StepRowId::ImportRow,
                        StepRowId::SaveContext,
                        StepRowId::PassArguments,
                        StepRowId::PassResultArea },
          .count = 4 },
        { .row = StepRowId::CallThroughRow,
          .preludes = { StepRowId::SaveContext, StepRowId::PassArguments, StepRowId::PassResultArea },
          .count = 3 },
        { .row = StepRowId::CallStub,
          .preludes = { StepRowId::StubWords, StepRowId::PassResultArea },
          .count = 2 },
        { .row = StepRowId::TailCall, .preludes = { StepRowId::PassArguments }, .count = 1 },
        { .row = StepRowId::Throw, .preludes = { StepRowId::PassPayload }, .count = 1 },
        { .row = StepRowId::TailCallImport,
          .preludes = { StepRowId::ImportRow, StepRowId::PassArguments },
          .count = 2 },
        { .row = StepRowId::TailCallThroughRow, .preludes = { StepRowId::PassArguments }, .count = 1 },
    });

    /// How the instruction chooses a step row other than the one its selection row names (#541's L5): by an
    /// index added to that row's StepRowId.
    enum class StepChoice : uint8_t
    {
        ImportedCallee, ///< The next where its callee (immediate 0) is an import: a return_call's.
    };

    /// One step row the instruction chooses from.
    struct StepChoiceRow
    {
        StepRowId row;     ///< The row its selection row names.
        StepChoice choice; ///< How it chooses from there.
    };

    /// Every step row an instruction may choose another from.
    inline constexpr auto StepChoiceTable = std::to_array<StepChoiceRow>({
        { .row = StepRowId::TailCall, .choice = StepChoice::ImportedCallee },
    });

    static_assert(std::to_underlying(StepRowId::TailCallImport)
                      == std::to_underlying(StepRowId::TailCall) + 1,
                  "a return_call of an import takes the row after TailCall");

    /// The rows the selector emits after a call's row (#541's L4): its results in memory loaded, then after a
    /// dispatched call the caller's instance context restored, after a stub's call its status tested.
    [[nodiscard]] constexpr std::span<StepRowId const> postludesOf(StepRowId row) noexcept
    {
        constexpr static auto AfterDispatched =
            std::to_array({ StepRowId::LoadResults, StepRowId::RestoreContext });
        constexpr static auto AfterStub = std::to_array({ StepRowId::LoadResults, StepRowId::StubStatus });
        // A throw's stub call, L4's rows over its one word, then its status to the throw's exit (#541's L6).
        constexpr static auto AfterThrow = std::to_array({ StepRowId::StubWords,
                                                           StepRowId::PassResultArea,
                                                           StepRowId::CallStub,
                                                           StepRowId::LoadResults,
                                                           StepRowId::ThrowStatus });
        switch (row)
        {
            case StepRowId::Call: return std::span { AfterDispatched }.first(1);
            case StepRowId::CallImport:
            case StepRowId::CallThroughRow: return AfterDispatched;
            case StepRowId::CallStub: return AfterStub;
            case StepRowId::Throw:
            case StepRowId::ThrowReference: return AfterThrow;
            default: return {};
        }
    }

    /// Whether @p row of a call's sequence emits anything for @p call: a row each of whose steps stores,
    /// makes or loads what a call passes on the stack or in memory emits nothing for one that passes nothing
    /// there, and the selector skips it rather than interpret it to no effect (#541's L4: most calls pass all
    /// in registers).
    [[nodiscard]] constexpr bool emitsFor(StepRowId row, CallSpreads const& call) noexcept
    {
        switch (row)
        {
            case StepRowId::PassArguments: return call.stackArguments != 0;
            case StepRowId::PassResultArea: return call.resultAreaOffset.has_value();
            case StepRowId::LoadResults: return call.stackResults != 0;
            case StepRowId::PassPayload: return !call.payload.empty();
            default: return true;
        }
    }

    /// Whether step row @p row is a tail call's (#541's L5).
    [[nodiscard]] constexpr bool isTailCall(StepRowId row) noexcept
    {
        return row == StepRowId::TailCall || row == StepRowId::TailCallImport
               || row == StepRowId::TailCallThroughRow;
    }

    /// Whether step row @p row throws an exception or reads a caught one's value (#541's L6).
    [[nodiscard]] constexpr bool isOfException(StepRowId row) noexcept
    {
        return row == StepRowId::Throw || row == StepRowId::ThrowReference || row == StepRowId::CaughtValue;
    }

    /// Whether step row @p row is a call's, whose lists (CallSpreads) the selector makes for its instruction
    /// (#541's L4), or an exception's (#541's L6).
    [[nodiscard]] constexpr bool readsCallSpreads(StepRowId row) noexcept
    {
        return row == StepRowId::Call || row == StepRowId::CallImport || row == StepRowId::CallThroughRow
               || row == StepRowId::CallStub || isTailCall(row) || isOfException(row);
    }

    /// A step row's entry in PreludeIndices that has no row of StepRowPreludes.
    inline constexpr auto NoPreludes = uint8_t { 0xFF };

    /// Each step row's index in StepRowPreludes, NoPreludes for a row that has none: what preludesOf() reads,
    /// made at build time rather than searched for each instruction (#541's L4, whose calls made the table
    /// longer).
    inline constexpr auto PreludeIndices = [] {
        auto indices = std::array<uint8_t, StepRowTable.size()> {};
        indices.fill(NoPreludes);
        for (auto const [index, prelude]: core::views::enumerate(StepRowPreludes))
            indices[std::to_underlying(prelude.row)] = static_cast<uint8_t>(index);
        return indices;
    }();

    static_assert(StepRowPreludes.size() < NoPreludes, "PreludeIndices holds each row's index in a byte");

    /// The rows the selector emits before @p row (StepRowPreludes); none for most.
    [[nodiscard]] constexpr std::span<StepRowId const> preludesOf(StepRowId row) noexcept
    {
        auto const index = PreludeIndices[std::to_underlying(row)];
        if (index == NoPreludes)
            return {};
        auto const& found = StepRowPreludes[index];
        return std::span<StepRowId const>(found.preludes).first(found.count);
    }

    /// How the instruction chooses its stub row among the rows from the one its selection row names: by an
    /// index added to that row's StubRowId.
    enum class StubChoice : uint8_t
    {
        DefaultWithoutOperands, ///< 1 where it takes no operands (struct.new_default), else 0.
        Immediate0,             ///< Its immediate 0 (a bulk array operation's BulkArrayKind).
        Immediate1,             ///< Its immediate 1 (an array allocation's ArraySource).
    };

    /// One stub row the instruction chooses from.
    struct StubChoiceRow
    {
        StubRowId row;     ///< The first row, which the selection row names.
        StubChoice choice; ///< How the instruction chooses its row from it.
    };

    /// Every stub row whose instruction chooses its row (StubRows.def's GC rows).
    inline constexpr auto StubChoiceTable = std::to_array<StubChoiceRow>({
        { StubRowId::AllocateStructNew, StubChoice::DefaultWithoutOperands },
        { StubRowId::AllocateArrayNewDefault, StubChoice::Immediate1 },
        { StubRowId::BulkArrayFill, StubChoice::Immediate0 },
    });

    /// @return Whether the stub rows from @p first on are those of @p table's opcodes, in its order, each of
    ///         @p stub.
    template <typename Table>
    [[nodiscard]] constexpr bool stubRowsFollow(StubRowId first,
                                                RuntimeStub stub,
                                                Table const& table) noexcept
    {
        for (auto const [offset, entry]: core::views::enumerate(table))
        {
            auto const& row = stubRow(static_cast<StubRowId>(std::to_underlying(first) + offset));
            if (row.stub != stub || row.parameter != std::to_underlying(entry.opcode))
                return false;
        }
        return true;
    }

    static_assert(stubRowsFollow(StubRowId::AllocateArrayNewDefault,
                                 RuntimeStub::AllocateObject,
                                 ArraySourceOpcodeTable),
                  "StubRows.def's array allocations follow ArraySourceOpcodeTable");
    static_assert(stubRowsFollow(StubRowId::BulkArrayFill, RuntimeStub::BulkArray, BulkArrayOpcodeTable),
                  "StubRows.def's bulk array operations follow BulkArrayOpcodeTable");
    static_assert(stubRow(StubRowId::AllocateStructNew).parameter
                          == std::to_underlying(binary::Opcode::StructNew)
                      && stubRow(StubRowId::AllocateStructNewDefault).parameter
                             == std::to_underlying(binary::Opcode::StructNewDefault),
                  "StubRows.def's struct allocations are struct.new's, then struct.new_default's");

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

    /// Whether @p emitter is the steps of StepRows.def's @p row.
    [[nodiscard]] constexpr bool isStepRow(Emission const& emitter, StepRowId row) noexcept
    {
        return emitter.kind == EmitterKind::Steps && emitter.parameter == std::to_underlying(row);
    }

    /// Whether @p operation's baseline row in @p table emits a comparison whose result is one condition,
    /// which CompareIntoBranch, CompareIntoSelect and CompareIntoTrap fold: an integer compare or zero test,
    /// a float ordering (not eq or ne, whose results combine two flags), or ref.is_null's test of the kind
    /// byte.
    [[nodiscard]] constexpr bool isFoldableComparison(std::span<SelectionRow const> table,
                                                      Operation operation) noexcept
    {
        auto const& range = RowsByOperation[static_cast<std::size_t>(operation)];
        auto const& baseline = table[range.end - 1].emitter;
        return isStepRow(baseline, StepRowId::Compare) || isStepRow(baseline, StepRowId::TestZero)
               || isStepRow(baseline, StepRowId::FloatCompare)
               || isStepRow(baseline, StepRowId::FloatCompareSwapped)
               || isStepRow(baseline, StepRowId::RefIsNull);
    }

    /// Whether @p operation's baseline row in @p table is a zero test (i32.eqz, i64.eqz).
    [[nodiscard]] constexpr bool isZeroTest(std::span<SelectionRow const> table, Operation operation) noexcept
    {
        auto const& range = RowsByOperation[static_cast<std::size_t>(operation)];
        return isStepRow(table[range.end - 1].emitter, StepRowId::TestZero);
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

        /// Notes where the function's returns pass its results, by @p results, the internal convention's
        /// assignment of them (#541's L3): which value each result register takes (Slot::ResultRegister), the
        /// row's integer results, then its float ones, by position; and each value past them, its stack
        /// offset in the caller's area and its type's facts (SpreadRule::ReturnedInArea).
        void noteReturnedValues(machine::Assignment const& results)
        {
            // The internal convention splits its results (SplitAcrossRegisters): no pointer to them comes
            // back.
            Require(results.area != machine::ResultArea::HiddenPointer);
            auto const& row = _conventions.internal;
            Require(row.integerResults.size() + row.floatResults.size() == ReturnRegisterCount);
            for (auto const [index, location]: core::views::enumerate(results.locations))
            {
                using machine::Fact;
                if (auto const* const reg = std::get_if<PhysicalRegister>(&location))
                {
                    auto position = std::size_t { 0 };
                    if (auto const general = std::ranges::find(row.integerResults, *reg);
                        general != row.integerResults.end())
                        position = static_cast<std::size_t>(general - row.integerResults.begin());
                    else
                    {
                        auto const vector = std::ranges::find(row.floatResults, *reg);
                        Require(vector != row.floatResults.end()); // a result register is one of the row's
                        position = row.integerResults.size()
                                   + static_cast<std::size_t>(vector - row.floatResults.begin());
                    }
                    _resultRegisterValues[position] = static_cast<uint32_t>(index);
                    continue;
                }
                auto const type = _resultTypes[static_cast<std::size_t>(index)];
                auto facts = machine::Facts { Fact::OnStack };
                if (type == Type::F32 || type == Type::F64)
                    facts = facts.with(Fact::IsFloat);
                if (type == Type::V128)
                    facts = facts.with(Fact::IsVector);
                if (type == Type::Ref)
                    facts = facts.with(Fact::IsReference);
                _returnedInArea.push_back(ReturnedValue {
                    .value = static_cast<uint32_t>(index),
                    .offset = static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes),
                    .facts = facts });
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
            noteReturnedValues(assignment.results);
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
            if (isStepRow(baseline, StepRowId::TestZero))
            {
                folded.right = folded.left;
                return folded;
            }
            // A float ordering's operands, in order or exchanged (FloatCompareSwapped).
            if (isStepRow(baseline, StepRowId::FloatCompare)
                || isStepRow(baseline, StepRowId::FloatCompareSwapped))
            {
                auto const swapped = isStepRow(baseline, StepRowId::FloatCompareSwapped);
                folded.left = operandOf(operands[swapped ? 1 : 0]);
                folded.right = operandOf(operands[swapped ? 0 : 1]);
                return folded;
            }
            if (isStepRow(baseline, StepRowId::RefIsNull))
            {
                // A null Ref's kind byte is 0 (RefIsNull's row): test of the low byte, true on Equal.
                folded.form = Mnemonic::Test8RR;
                folded.condition = ConditionCode::Equal;
                folded.right = folded.left;
                return folded;
            }
            Require(isStepRow(baseline, StepRowId::Compare));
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
            Require(isStepRow(immediateRow, StepRowId::CompareImmediate));
            auto const value = immediateOperand(operands[1], type);
            folded.form = fitsByte(value) ? immediateRow.alternate : immediateRow.form;
            folded.right = immediate(value);
            return folded;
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

        /// An operation one of whose immediates is an access's static offset, which the offset facts read.
        struct OffsetOperation
        {
            Operation operation; ///< The operation.
            uint8_t offset;      ///< Which of its immediates the offset is.
        };

        /// Every operation the offset facts read an offset of.
        static constexpr auto OffsetOperations = std::to_array<OffsetOperation>({
            { .operation = Operation::CheckMemory, .offset = 1 },
            { .operation = Operation::CheckMemoryContained, .offset = 1 },
            { .operation = Operation::CheckMemoryIndex, .offset = 1 },
            { .operation = Operation::InBoundsAddress, .offset = 1 },
            { .operation = Operation::UnguardedAddress, .offset = 1 },
            { .operation = Operation::GuardAddress, .offset = 0 },
        });

        /// The operations whose operand 0 may be a guarded address folded into its accesses (an index-clamped
        /// guard's), which AddressFolded reads: such an operand has no register of its own to read.
        static constexpr auto AddressOperations = std::to_array<Operation>({
            Operation::GuardAddress,
        });

        /// A fact that holds of an operation's instruction where a predicate of its immediates does.
        struct ImmediateFact
        {
            Operation operation;                      ///< The operation.
            machine::Fact fact;                       ///< The fact.
            bool (*holds)(std::span<uint64_t const>); ///< Whether it holds, of the instruction's immediates.
        };

        /// Whether trap code @p code names its guard's index as the trap's subject (Pseudo::TrapIfSubject).
        [[nodiscard]] static constexpr bool namesSubject(uint64_t code) noexcept
        {
            using runtime::TrapCode;
            return code == std::to_underlying(TrapCode::UndefinedElement)
                   || code == std::to_underlying(TrapCode::UninitializedElement);
        }

        /// Every fact of an operation's immediates its row's steps test.
        static constexpr auto ImmediateFacts = std::to_array<ImmediateFact>({
            { .operation = Operation::LoadGlobal,
              .fact = machine::Fact::ReferenceValue,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return static_cast<Type>(immediates[1]) == Type::Ref;
                  } },
            { .operation = Operation::I31Get,
              .fact = machine::Fact::SignExtends,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return static_cast<intermediate::Extension>(immediates[0])
                             == intermediate::Extension::Sign;
                  } },
            { .operation = Operation::AtomicReadModifyWrite,
              .fact = machine::Fact::AtomicLoops,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return atomicReadModifyWriteRowOf(static_cast<binary::AtomicOperation>(immediates[2]))
                                 .lowering
                             == AtomicLowering::CompareExchangeLoop;
                  } },
            { .operation = Operation::AtomicReadModifyWrite,
              .fact = machine::Fact::OperandNegated,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return atomicReadModifyWriteRowOf(static_cast<binary::AtomicOperation>(immediates[2]))
                                 .lowering
                             == AtomicLowering::NegatedExchangeAdd;
                  } },
            { .operation = Operation::AtomicReadModifyWrite,
              .fact = machine::Fact::AccessIsNarrow,
              .holds = [](std::span<uint64_t const> immediates) { return immediates[1] < 4; } },
            { .operation = Operation::CheckTable,
              .fact = machine::Fact::TrapNamesSubject,
              .holds = [](std::span<uint64_t const> immediates) { return namesSubject(immediates[1]); } },
            { .operation = Operation::LoadTableRow,
              .fact = machine::Fact::TrapNamesSubject,
              .holds = [](std::span<uint64_t const> immediates) { return namesSubject(immediates[2]); } },
            { .operation = Operation::CheckFunctionReference,
              .fact = machine::Fact::ReferenceTypedNonNull,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return immediates[1] == std::to_underlying(intermediate::Nullness::NonNull);
                  } },
            { .operation = Operation::CheckArrayIndex,
              .fact = machine::Fact::WideElement,
              .holds = [](std::span<uint64_t const> immediates) { return immediates[0] == 16; } },
            { .operation = Operation::Shuffle,
              .fact = machine::Fact::ShuffleStartsSecond,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return shuffleStartOf(shuffleLanesOf(immediates)) == 1;
                  } },
            { .operation = Operation::CheckTable,
              .fact = machine::Fact::TableIsZero,
              .holds = [](std::span<uint64_t const> immediates) { return immediates[0] == 0; } },
            { .operation = Operation::TableSize,
              .fact = machine::Fact::TableIsZero,
              .holds = [](std::span<uint64_t const> immediates) { return immediates[0] == 0; } },
            { .operation = Operation::F32Const,
              .fact = machine::Fact::ImmediateIsZero,
              .holds = [](std::span<uint64_t const> immediates) { return immediates[0] == 0; } },
            { .operation = Operation::F64Const,
              .fact = machine::Fact::ImmediateIsZero,
              .holds = [](std::span<uint64_t const> immediates) { return immediates[0] == 0; } },
            { .operation = Operation::CanonicalizeNanVector,
              .fact = machine::Fact::LaneIsWord,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return static_cast<Type>(immediates[0]) == Type::F32;
                  } },
            { .operation = Operation::TestCast,
              .fact = machine::Fact::CastToConcreteType,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return static_cast<binary::AbstractHeapType>(immediates[0])
                             == binary::AbstractHeapType::Concrete;
                  } },
            { .operation = Operation::TestCast,
              .fact = machine::Fact::CastAcceptsNull,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return static_cast<binary::Nullable>(immediates[2]) == binary::Nullable::Yes;
                  } },
            { .operation = Operation::CheckAlignment,
              .fact = machine::Fact::SpanIsOne,
              .holds = [](std::span<uint64_t const> immediates) { return immediates[2] == 1; } },
            { .operation = Operation::CheckAlignment,
              .fact = machine::Fact::OffsetAlignedToSpan,
              .holds =
                  [](std::span<uint64_t const> immediates) {
                      return immediates[2] != 0 && (immediates[1] & (immediates[2] - 1)) == 0;
                  } },
        });

        /// A fact that holds of an operation's instruction where a predicate of the module's type section
        /// does, of the type its immediates name (#540).
        struct TypeFact
        {
            Operation operation; ///< The operation.
            machine::Fact fact;  ///< The fact.
            /// Whether it holds, of the module and the instruction's immediates.
            bool (*holds)(binary::Module const&, std::span<uint64_t const>);
        };

        /// Whether the type @p module's immediate 0 names is an array's.
        [[nodiscard]] static bool namesArrayType(binary::Module const& module,
                                                 std::span<uint64_t const> immediates)
        {
            return std::holds_alternative<binary::ArrayType>(module.types.at(immediates[0]).composite);
        }

        /// Whether a cast's target (immediate 1, where immediate 0 names a defined type) is a function type.
        [[nodiscard]] static bool castsToFunction(binary::Module const& module,
                                                  std::span<uint64_t const> immediates)
        {
            return static_cast<binary::AbstractHeapType>(immediates[0]) == binary::AbstractHeapType::Concrete
                   && std::holds_alternative<binary::FuncType>(module.types.at(immediates[1]).composite);
        }

        /// Whether the elements of the array type immediate 0 names are 16 bytes wide (array.copy's, #541).
        [[nodiscard]] static bool hasWideElements(binary::Module const& module,
                                                  std::span<uint64_t const> immediates)
        {
            return garbagecollection::layoutOf(module.types.at(immediates[0]).composite).elementBytes == 16;
        }

        /// Whether the elements of the array type immediate 0 names are 1 byte wide (array.copy's, #541).
        [[nodiscard]] static bool hasByteElements(binary::Module const& module,
                                                  std::span<uint64_t const> immediates)
        {
            return garbagecollection::layoutOf(module.types.at(immediates[0]).composite).elementBytes == 1;
        }

        /// Every fact of the module's types an operation's row's steps test.
        static constexpr auto TypeFacts = std::to_array<TypeFact>({
            { .operation = Operation::ReserveObject,
              .fact = machine::Fact::TypeIsArray,
              .holds = namesArrayType },
            { .operation = Operation::ReserveArray,
              .fact = machine::Fact::TypeIsArray,
              .holds = namesArrayType },
            { .operation = Operation::TestCast,
              .fact = machine::Fact::CastToFunction,
              .holds = castsToFunction },
            { .operation = Operation::CopyArrayInline,
              .fact = machine::Fact::WideElement,
              .holds = hasWideElements },
            { .operation = Operation::CopyArrayInline,
              .fact = machine::Fact::ElementIsByte,
              .holds = hasByteElements },
        });

        static_assert(
            std::ranges::all_of(ImmediateFacts,
                                [](ImmediateFact const& row) { return ComputedFacts.contains(row.fact); })
                && std::ranges::all_of(TypeFacts,
                                       [](TypeFact const& row) { return ComputedFacts.contains(row.fact); }),
            "every fact the fact tables compute is in StepInterpreter.hpp's ComputedFacts");

        /// What the module's type section says of the type an operation's immediates name, which its row
        /// reads as ImmediateTransform::TypeValue (StepInputs::typeValue), where it says something.
        struct TypeValue
        {
            Operation operation; ///< The operation.
            /// The value, of the module and the instruction's immediates; none where they name no such type.
            std::optional<uint64_t> (*of)(binary::Module const&, std::span<uint64_t const>);
        };

        /// The bytes of an element of the array type immediate 0 names (array.copy's, #541).
        [[nodiscard]] static std::optional<uint64_t> elementBytesOf(binary::Module const& module,
                                                                    std::span<uint64_t const> immediates)
        {
            return garbagecollection::layoutOf(module.types.at(immediates[0]).composite).elementBytes;
        }

        /// A cast's target's supertype depth (D11), where it is a defined type.
        [[nodiscard]] static std::optional<uint64_t> castDepthOf(binary::Module const& module,
                                                                 std::span<uint64_t const> immediates)
        {
            if (static_cast<binary::AbstractHeapType>(immediates[0]) != binary::AbstractHeapType::Concrete)
                return std::nullopt;
            return supertypeDepthOf(module, static_cast<uint32_t>(immediates[1]));
        }

        /// Every fact of ImmediateFacts, and of TypeFacts: factsOf() reads a table only for a row that names
        /// one of its facts.
        static constexpr auto ImmediateFactsNamed = [] {
            auto facts = machine::Facts {};
            for (auto const& row: ImmediateFacts)
                facts = facts.with(row.fact);
            return facts;
        }();
        static constexpr auto TypeFactsNamed = [] {
            auto facts = machine::Facts {};
            for (auto const& row: TypeFacts)
                facts = facts.with(row.fact);
            return facts;
        }();

        /// Every value of the module's types an operation's row's steps read.
        static constexpr auto TypeValues = std::to_array<TypeValue>({
            { .operation = Operation::TestCast, .of = castDepthOf },
            { .operation = Operation::CopyArrayInline, .of = elementBytesOf },
        });

        /// The TypeValues value of the instruction at @p index, if its operation has one.
        [[nodiscard]] std::optional<uint64_t> typeValueOf(uint32_t index) const
        {
            auto const found =
                std::ranges::find(TypeValues, _function.instruction(index).operation, &TypeValue::operation);
            if (found == TypeValues.end())
                return std::nullopt;
            return found->of(_context.module.module(), immediatesOf(index));
        }

        static_assert(intermediate::DominatingGuardOperand == 2,
                      "StepRows.def's ClampAddress reads the dominating guard's address as operand 2");

        /// Whether the instruction at @p index's operand 0 is a guarded address folded into its accesses,
        /// which its row reads as an address rather than a register (Fact::AddressFolded).
        [[nodiscard]] bool isAddressFolded(uint32_t index) const
        {
            return std::ranges::contains(AddressOperations, _function.instruction(index).operation)
                   && guardedAddressOf(operandsOf(index)[0]).has_value();
        }

        /// What holds of the call being emitted (FactSource::Call, #541's L4): whether it passes a result
        /// area's address, whether the module reloads its instance context after every call, and whether a
        /// throw passes values (#541's L6).
        [[nodiscard]] machine::Facts callFactsOf() const
        {
            auto facts = machine::Facts {};
            if (_call && _call->resultAreaOffset)
                facts = facts.with(machine::Fact::PassesResultArea);
            if (_call && !_call->payload.empty())
                facts = facts.with(machine::Fact::HasPayload);
            if (_machine.contextReload() == machine::ContextReload::AfterEveryCall)
                facts = facts.with(machine::Fact::ContextReloaded);
            return facts;
        }

        /// What holds of the frame enter_frame or leave_frame at @p index accounts for (FactSource::Frame,
        /// #541's L3): the function's accounting, and whether its cost fits an 8-bit or a 32-bit immediate.
        [[nodiscard]] machine::Facts frameFactsOf(uint32_t index) const
        {
            using machine::Fact;
            auto facts = machine::Facts {};
            if (_frameAccounting == intermediate::FrameAccounting::Charged)
                facts = facts.with(Fact::FrameCharged);
            auto const cost = immediatesOf(index)[0];
            if (cost <= static_cast<uint64_t>(std::numeric_limits<int8_t>::max()))
                facts = facts.with(Fact::FrameCostFitsByte);
            if (cost <= Int32Maximum)
                facts = facts.with(Fact::FrameCostFitsWord);
            return facts;
        }

        /// The facts of the checks of its object so far in the block (the CheckedObject memo) that the field
        /// access at @p index has, of those @p named holds; none of any other instruction (factsOf()).
        [[nodiscard]] machine::Facts fieldFactsOf(uint32_t index, machine::Facts named) const
        {
            using machine::Fact;
            auto facts = machine::Facts {};
            auto const operation = _function.instruction(index).operation;
            if ((operation != Operation::LoadField && operation != Operation::StoreField)
                || !named.intersects(
                    machine::Facts { Fact::ElementAccess, Fact::ObjectChecked, Fact::ReachGrows }))
                return facts;
            auto const access = fieldAccessOf(index);
            if (access.kind == FieldKind::ArrayElement)
                facts = facts.with(Fact::ElementAccess);
            auto const* const checked = checkedAccessOf(access);
            if (checked != nullptr)
                facts = facts.with(Fact::ObjectChecked);
            if (access.kind == FieldKind::StructField
                && (checked == nullptr || access.reach > checked->checked.reach))
                facts = facts.with(Fact::ReachGrows);
            return facts;
        }

        /// The facts of the static offset of the access or memory check at @p index, of those @p named holds;
        /// none of any other instruction (factsOf()).
        [[nodiscard]] machine::Facts offsetFactsOf(uint32_t index, machine::Facts named) const
        {
            using machine::Fact;
            using machine::Facts;
            auto facts = Facts {};
            if (!named.intersects(Facts { Fact::OffsetIsZero,
                                          Fact::OffsetFitsDisplacement,
                                          Fact::EndFitsDisplacement,
                                          Fact::IndexClamp }))
                return facts;
            auto const operation = _function.instruction(index).operation;
            auto const offsetOperation =
                std::ranges::find(OffsetOperations, operation, &OffsetOperation::operation);
            if (offsetOperation == OffsetOperations.end())
                return facts;
            auto const immediates = immediatesOf(index);
            auto const offset = immediates[offsetOperation->offset];
            if (offset == 0)
                facts = facts.with(Fact::OffsetIsZero);
            if (offset <= Int32Maximum)
                facts = facts.with(Fact::OffsetFitsDisplacement);
            if (!std::ranges::contains(MemoryCheckOperations, operation))
                return facts;
            auto const span = immediates[2];
            if (!intermediate::staticEndOverflows(offset, span) && offset + span <= Int32Maximum)
                facts = facts.with(Fact::EndFitsDisplacement);
            if (intermediate::memoryClampOf(offset, span, memoryMinimumOf(immediates[0]))
                == intermediate::MemoryClamp::Index)
                facts = facts.with(Fact::IndexClamp);
            return facts;
        }

        /// What holds of the instruction at @p index of @p named, its row's facts, its operands in
        /// @p registers of which its row reads @p read (bit k for operand k; an operand it does not read has
        /// no register), as its row's steps test it: read once, before the first step, so that a step's write
        /// does not change what a later one tests. Each fact is computed only where the row names it (or one
        /// computed with it): a row's steps test no other, and most rows name few (#541).
        [[nodiscard]] machine::Facts factsOf(uint32_t index,
                                             machine::Facts named,
                                             uint8_t read,
                                             std::span<VirtualRegister const> registers) const
        {
            using machine::Fact;
            using machine::Facts;
            auto const& instruction = _function.instruction(index);
            auto facts = Facts {};
            // The instruction's GuardTable row, looked up only for a row that names a fact of it.
            auto const guard = named.intersects(Facts { Fact::SpectreGuard, Fact::Index64 })
                                   ? intermediate::guardRowOf(instruction.operation)
                                   : std::nullopt;
            // A guard that needs no select (checkMemoryContained's) emits none, as on arm64; x86-64's stores
            // never tear, so translation emits none for it today.
            if (named.contains(Fact::SpectreGuard) && _context.config.spectre == SpectreGuard::Enabled
                && !(guard && intermediate::needsNoSelect(*guard)))
                facts = facts.with(Fact::SpectreGuard);
            auto const operands = operandsOf(index);
            if (named.intersects(Facts { Fact::AddressFolded, Fact::HighHalfZero }))
            {
                if (isAddressFolded(index))
                    facts = facts.with(Fact::AddressFolded);
                else if (!registers.empty()
                         && machine::registerClassOf(_function.typeOf(operands[0])) == RegisterClass::General
                         && operandHighHalfIsZero(_writer, read, registers))
                    facts = facts.with(Fact::HighHalfZero);
            }
            if (instruction.type == Type::F32 || instruction.type == Type::F64)
                facts = facts.with(Fact::ResultIsFloat);
            if (instruction.type == Type::V128)
                facts = facts.with(Fact::ResultIsVector);
            if (instruction.type == Type::I64 || instruction.type == Type::F64
                || instruction.type == Type::Ref || instruction.type == Type::Pointer)
                facts = facts.with(Fact::ResultIsWide);
            if (named.contains(Fact::VexEncoding) && vectorEncodingFor(_features) != VectorEncoding::Legacy)
                facts = facts.with(Fact::VexEncoding);
            // A context load's field, and the block's memo of memory 0's view (#541's L2).
            if (instruction.operation == Operation::LoadContext)
            {
                auto const field =
                    static_cast<intermediate::ContextValue>(_function.immediates(instruction.immediates)[0]);
                if (field == intermediate::ContextValue::StepCountdown)
                    facts = facts.with(Fact::ContextCountdown);
                if (field == intermediate::ContextValue::Memory0Bound)
                    facts = facts.with(Fact::ContextMemoryBound);
                if (_memory0View)
                    facts = facts.with(Fact::MemoryViewKnown);
            }
            // A guard's index, by its GuardTable row: an i64 of a 64-bit memory or table.
            if (named.contains(Fact::Index64) && guard && guard->indexOperand != intermediate::NoIndexOperand
                && _function.typeOf(operands[guard->indexOperand]) == Type::I64)
                facts = facts.with(Fact::Index64);
            if (named.intersects(ImmediateFactsNamed))
                for (auto const& row: ImmediateFacts)
                    if (named.contains(row.fact) && row.operation == instruction.operation
                        && row.holds(immediatesOf(index)))
                        facts = facts.with(row.fact);
            if (named.intersects(TypeFactsNamed))
                for (auto const& row: TypeFacts)
                    if (named.contains(row.fact) && row.operation == instruction.operation
                        && row.holds(_context.module.module(), immediatesOf(index)))
                        facts = facts.with(row.fact);
            facts = facts.unitedWith(fieldFactsOf(index, named));
            // A switch's index its own computation keeps within its targets (SwitchGuard::Bounded).
            if (instruction.operation == Operation::Switch && named.contains(Fact::SwitchIndexBounded)
                && upperBoundOf(operands[0]) <= _function.targets(instruction).size() - 1)
                facts = facts.with(Fact::SwitchIndexBounded);
            // A global.set's value is its operand, whose type no immediate names.
            if (instruction.operation == Operation::StoreGlobal && _function.typeOf(operands[0]) == Type::Ref)
                facts = facts.with(Fact::ReferenceValue);
            return facts.unitedWith(offsetFactsOf(index, named));
        }

        /// What holds of an unsigned 32-bit division by @p divisor (machine::unsignedDivision32()), as its
        /// row's steps test it.
        [[nodiscard]] static machine::Facts divisionFactsOf(uint32_t divisor)
        {
            using machine::Fact;
            auto const plan = machine::unsignedDivision32(divisor);
            Require(plan.has_value()); // RhsNonZeroConst matched a nonzero divisor
            auto facts = machine::Facts {};
            if (plan->kind == machine::UnsignedDivisionKind::Shift)
                facts = facts.with(Fact::DivisionByShift);
            if (plan->kind == machine::UnsignedDivisionKind::MultiplyAdd)
                facts = facts.with(Fact::DivisionAddsBack);
            if (plan->divisor == 1)
                facts = facts.with(Fact::DivisorIsOne);
            if (plan->multiplier <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max()))
                facts = facts.with(Fact::MultiplierFitsImmediate);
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
                case Pattern::HighRhsConst8: return 3;
                default: return std::nullopt;
            }
        }

        /// Emits the selection row @p row, whose emitter is steps(), for the instruction at @p index: its
        /// forms the selection row's, or those its step row's FormChoice makes of the instruction.
        void emitStepRow(SelectionRow const& row, uint32_t index)
        {
            auto const operands = operandsOf(index);
            auto emitter = row.emitter;
            auto constant = constantOperandOf(row.pattern).transform([&](std::size_t position) {
                return immediateOperand(operands[position], _function.typeOf(operands[0]));
            });
            auto const stepRow = chosenStepRowOf(static_cast<StepRowId>(row.emitter.parameter), index);
            auto chosen = std::array<Mnemonic, ChosenFormCount> { Mnemonic::Ud2, Mnemonic::Ud2 };
            auto chosenFacts = machine::Facts {};
            if (auto const choice = formChoiceOf(stepRow))
                chooseForms(*choice, index, emitter, constant, chosen, chosenFacts);
            // A call's lists, made once for its sequence of rows, its arguments' registers first (#541's L4).
            auto const isCall = readsCallSpreads(stepRow);
            if (isCall)
                _call.emplace(isOfException(stepRow) ? exceptionSpreadsOf(stepRow, index)
                                                     : callSpreadsOf(stepRow, index));
            for (auto const prelude: preludesOf(stepRow))
                if (!isCall || emitsFor(prelude, *_call))
                    keepBindings(prelude, index, emitStepRow(prelude, index));
            auto const bindings = emitStepRow(stepRow,
                                              index,
                                              emitter,
                                              constant,
                                              patternOperandsOf(row.pattern, index),
                                              chosen,
                                              chosenFacts);
            keepBindings(stepRow, index, bindings);
            if (!isCall)
                return;
            for (auto const postlude: postludesOf(stepRow))
                if (emitsFor(postlude, *_call))
                    keepBindings(postlude, index, emitStepRow(postlude, index));
            // The results the call defined or LoadResults loaded; a stub's value, past its status; a landing
            // pad's caught value, which its row loaded.
            auto const call = std::exchange(_call, std::nullopt);
            if (stepRow == StepRowId::CaughtValue)
            {
                define(index, *call->payload[0].reg);
                return;
            }
            auto const results = std::span { call->results }.subspan(stepRow == StepRowId::CallStub ? 1 : 0);
            for (auto const [value, result]:
                 std::views::zip(_function.operands(_function.instruction(index).results), results))
                bind(value, *result.reg);
        }

        /// The step row the instruction at @p index takes of @p row (StepChoiceTable): @p row itself, or the
        /// one its choice adds to it.
        [[nodiscard]] StepRowId chosenStepRowOf(StepRowId row, uint32_t index) const
        {
            auto const found = std::ranges::find(StepChoiceTable, row, &StepChoiceRow::row);
            if (found == StepChoiceTable.end())
                return row;
            auto const offset = [&] {
                switch (found->choice)
                {
                    case StepChoice::ImportedCallee:
                        return immediatesOf(index)[0] < _context.importedFunctions ? 1 : 0;
                }
                return 0; // uncovered(exhaustive-switch)
            }();
            return static_cast<StepRowId>(std::to_underlying(row) + offset);
        }

        /// The element of a call's list of a value of @p type in @p reg, passed at @p location (#541's L4):
        /// its position among the layout's by @p positionOf where that is a register, else its stack offset
        /// past @p stackBase; its facts those of its place and of @p factsType, the value's own.
        template <typename PositionOf>
        [[nodiscard]] static SpreadElement elementAt(std::optional<VirtualRegister> reg,
                                                     Type type,
                                                     Type factsType,
                                                     machine::ValueLocation const& location,
                                                     uint32_t stackBase,
                                                     PositionOf const& positionOf)
        {
            using machine::Fact;
            auto element = SpreadElement { .reg = reg, .facts = typeFactsOf(factsType), .type = type };
            if (auto const* const passed = std::get_if<PhysicalRegister>(&location))
            {
                element.position = positionOf(*passed);
                element.facts = element.facts.with(Fact::InRegister);
                return element;
            }
            element.location = stackBase + std::get<machine::StackOffset>(location).bytes;
            element.facts = element.facts.with(Fact::OnStack);
            return element;
        }

        /// The iteration facts of a value of @p type: a v128's, a scalar float's, a 32-bit one's, a Ref's.
        [[nodiscard]] static machine::Facts typeFactsOf(Type type) noexcept
        {
            using machine::Fact;
            auto facts = machine::Facts {};
            if (type == Type::V128)
                facts = facts.with(Fact::IsVector);
            else if (machine::registerClassOf(type) == RegisterClass::Float)
                facts = facts.with(Fact::IsFloat);
            if (type == Type::I32 || type == Type::F32)
                facts = facts.with(Fact::IsNarrow);
            if (type == Type::Ref)
                facts = facts.with(Fact::IsReference);
            return facts;
        }

        /// One word of a stub call: its register, where it has one yet, and the type whose facts it has.
        struct StubWordValue
        {
            std::optional<VirtualRegister> reg; ///< Its register; none of a word a step names (StubWord).
            Type type = Type::I64;              ///< Its facts' type: an I32's is zero-extended to a word.
        };

        /// The lists of a call of runtime stub @p stub of @p words under the host convention (#541's L4, L6):
        /// its execution state and instance context first, each word a 64-bit word, its status and value its
        /// results, and its result area's place where it returns the value in memory.
        [[nodiscard]] CallSpreads stubSpreadsOf(RuntimeStub stub, std::span<StubWordValue const> words)
        {
            auto spreads = CallSpreads { .arguments = std::pmr::vector<SpreadElement> { &_memory },
                                         .results = std::pmr::vector<SpreadElement> { &_memory },
                                         .clobbers = _writer.callClobbers(),
                                         .host = _conventions.host.convention,
                                         .payload = std::pmr::vector<SpreadElement> { &_memory },
                                         .stub = stub };
            auto const& convention = _conventions.host;
            constexpr auto Pointers = std::size_t { 2 };
            auto types = std::pmr::vector<Type>(Pointers + words.size(), Type::I64, &_memory);
            std::ranges::fill(std::span { types }.first(Pointers), Type::Pointer);
            constexpr auto ResultTypes = std::array { Type::I64, Type::I64 };
            auto const assignment = machine::assignCall(convention, types, ResultTypes, _memory);
            auto const argumentPositionOf = [&](PhysicalRegister reg) {
                return argumentIndexOf(convention, reg);
            };
            auto const resultPositionOf = [&](PhysicalRegister reg) {
                auto const position = resultIndexOf(convention, reg);
                Require(position.has_value()); // a result register is one of the row's
                return *position;
            };
            // The result area's pointer, which comes first, passed in a register.
            auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
            auto const resultArea = assignment.arguments.memoryBytes;
            if (assignment.resultPointer)
            {
                auto const* const passed = std::get_if<PhysicalRegister>(&*assignment.resultPointer);
                Require(passed != nullptr);
                spreads.pointerPosition = argumentPositionOf(*passed);
                spreads.resultAreaOffset = resultArea;
            }
            auto const passed = std::span { assignment.arguments.locations }.subspan(hidden);
            for (auto const position: std::views::iota(std::size_t { 0 }, Pointers))
                spreads.pointers[position] = elementAt(
                    std::nullopt, Type::Pointer, Type::Pointer, passed[position], 0, argumentPositionOf);
            for (auto const [word, location]: std::views::zip(words, passed.subspan(Pointers)))
            {
                spreads.arguments.push_back(
                    elementAt(word.reg, Type::I64, word.type, location, 0, argumentPositionOf));
                if (!spreads.arguments.back().position)
                    ++spreads.stackArguments;
            }
            for (auto const [type, location]: std::views::zip(ResultTypes, assignment.results.locations))
            {
                spreads.results.push_back(
                    elementAt(std::nullopt, type, type, location, resultArea, resultPositionOf));
                if (!spreads.results.back().position)
                    ++spreads.stackResults;
            }
            spreads.argumentPositions = convention.integerArguments.size();
            spreads.resultPositions = convention.integerResults.size();
            spreads.outgoingBytes = resultArea + assignment.results.memoryBytes;
            return spreads;
        }

        /// The elements of @p values passed through the host scratch's cells (SpreadRule::Payload, #541's
        /// L6): each value's register, type and facts, its cell's offset its location.
        [[nodiscard]] std::pmr::vector<SpreadElement> payloadOf(std::span<ValueId const> values)
        {
            constexpr auto CellBytes = static_cast<int64_t>(sizeof(runtime::RawValue));
            auto payload = std::pmr::vector<SpreadElement> { &_memory };
            for (auto const [cell, value]: core::views::enumerate(values))
            {
                auto const type = _function.typeOf(value);
                payload.push_back(SpreadElement { .reg = registerOf(value),
                                                  .location = static_cast<int64_t>(cell) * CellBytes,
                                                  .facts = typeFactsOf(type),
                                                  .type = type });
            }
            return payload;
        }

        /// Calls runtime stub @p stub of @p words, each a 64-bit word, for the instruction at @p index, by
        /// L4's stub call rows (#541's L6): CallStub's preludes, CallStub, its postludes.
        /// @return The stub's value.
        [[nodiscard]] VirtualRegister callStubOf(RuntimeStub stub,
                                                 std::span<VirtualRegister const> words,
                                                 uint32_t index)
        {
            Require(!_call.has_value()); // a stub row or a StubCall step, within no call's rows
            auto values = std::pmr::vector<StubWordValue> { &_memory };
            for (auto const word: words)
                values.push_back(StubWordValue { .reg = word });
            _call.emplace(stubSpreadsOf(stub, values));
            for (auto const prelude: preludesOf(StepRowId::CallStub))
                if (emitsFor(prelude, *_call))
                    keepBindings(prelude, index, emitStepRow(prelude, index));
            std::ignore = emitStepRow(StepRowId::CallStub, index);
            for (auto const postlude: postludesOf(StepRowId::CallStub))
                if (emitsFor(postlude, *_call))
                    std::ignore = emitStepRow(postlude, index);
            return *std::exchange(_call, std::nullopt)->results[1].reg;
        }

        /// The values @p values of the instruction at @p index passed through the host scratch's cells, one
        /// cell each, by PassPayload's steps (#541's L6): a stub that roots its operands reads them there.
        void passPayload(std::span<ValueId const> values, uint32_t index)
        {
            Require(!_call.has_value()); // a stub row, within no call's rows
            _call.emplace(CallSpreads { .arguments = std::pmr::vector<SpreadElement> { &_memory },
                                        .results = std::pmr::vector<SpreadElement> { &_memory },
                                        .payload = payloadOf(values) });
            std::ignore = emitStepRow(StepRowId::PassPayload, index);
            _call.reset();
        }

        /// The lists of the throw or caught value at @p index, of row @p row (#541's L6): the values it
        /// passes through the host scratch's cells, one cell each, and of a throw its stub's call of one
        /// word, which its row names with the stub (StepProvider::StubWord).
        [[nodiscard]] CallSpreads exceptionSpreadsOf(StepRowId row, uint32_t index)
        {
            constexpr auto CellBytes = static_cast<int64_t>(sizeof(runtime::RawValue));
            auto payload = std::pmr::vector<SpreadElement> { &_memory };
            if (row == StepRowId::CaughtValue)
            {
                auto const immediates = immediatesOf(index); // its cell and type
                auto const type = static_cast<Type>(immediates[1]);
                payload.push_back(SpreadElement { .location = static_cast<int64_t>(immediates[0]) * CellBytes,
                                                  .facts = typeFactsOf(type),
                                                  .type = type });
                return CallSpreads { .arguments = std::pmr::vector<SpreadElement> { &_memory },
                                     .results = std::pmr::vector<SpreadElement> { &_memory },
                                     .payload = std::move(payload) };
            }
            if (row == StepRowId::Throw)
                payload = payloadOf(ownOperandsOf(index));
            // Its stub is the one its row's StubWord step names.
            auto const word = std::array { StubWordValue {} };
            auto spreads = stubSpreadsOf(RuntimeStub::Throw, word);
            spreads.payload = std::move(payload);
            return spreads;
        }

        /// The lists of the call at @p index, whose sequence's row is @p row (#541's L4): each argument's
        /// register and place by its convention's assignment (a stub's words', each a 64-bit word, after its
        /// two pointers), each result's place, the result area's, and what the call's pseudo-instruction
        /// names of its callee.
        [[nodiscard]] CallSpreads callSpreadsOf(StepRowId row, uint32_t index)
        {
            // call_stub [stub]: its operands its words, each zero-extended to a word where it is an I32.
            if (row == StepRowId::CallStub)
            {
                auto words = std::pmr::vector<StubWordValue> { &_memory };
                for (auto const value: ownOperandsOf(index))
                    words.push_back(
                        StubWordValue { .reg = registerOf(value), .type = _function.typeOf(value) });
                return stubSpreadsOf(static_cast<RuntimeStub>(immediatesOf(index)[0]), words);
            }
            auto spreads = CallSpreads { .arguments = std::pmr::vector<SpreadElement> { &_memory },
                                         .results = std::pmr::vector<SpreadElement> { &_memory },
                                         .clobbers = _writer.callClobbers(),
                                         .host = _conventions.host.convention };
            auto const isTail = isTailCall(row);
            auto const& convention = _conventions.internal;
            // A call through a row a check gave (GuardedUseTable): its first operand is that row's.
            auto const isThroughRow =
                row == StepRowId::CallThroughRow || row == StepRowId::TailCallThroughRow;
            if (isThroughRow)
                Require(definitionOf(operandsOf(index)[0]).has_value());
            auto const values = ownOperandsOf(index).subspan(isThroughRow ? 1 : 0);
            auto types = std::pmr::vector<Type> { &_memory };
            for (auto const value: values)
                types.push_back(_function.typeOf(value));
            // A tail call's callee returns the function's own results, to its caller.
            auto const resultTypes =
                isTail ? std::pmr::vector<Type>(_resultTypes, &_memory) : resultTypesOf(index);
            auto const assignment = machine::assignCall(convention, types, resultTypes, _memory);
            auto const argumentPositionOf = [&](PhysicalRegister reg) {
                return argumentIndexOf(convention, reg);
            };
            auto const resultPositionOf = [&](PhysicalRegister reg) {
                auto const position = resultIndexOf(convention, reg);
                Require(position.has_value()); // a result register is one of the row's
                return *position;
            };
            // The result area's pointer, which comes first, passed in a register.
            auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
            auto const resultArea = assignment.arguments.memoryBytes;
            if (assignment.resultPointer)
            {
                auto const* const passed = std::get_if<PhysicalRegister>(&*assignment.resultPointer);
                Require(passed != nullptr);
                spreads.pointerPosition = argumentPositionOf(*passed);
                // A tail call forwards the area its function was given: the callee's results are its own.
                if (isTail)
                {
                    Require(_resultArea.has_value());
                    spreads.resultArea = _resultArea;
                }
                else
                    spreads.resultAreaOffset = resultArea;
            }
            auto const passed = std::span { assignment.arguments.locations }.subspan(hidden);
            for (auto const [value, location]: std::views::zip(values, passed))
            {
                auto const type = _function.typeOf(value);
                spreads.arguments.push_back(
                    elementAt(registerOf(value), type, type, location, 0, argumentPositionOf));
                if (!spreads.arguments.back().position)
                    ++spreads.stackArguments;
            }
            for (auto const [type, location]: std::views::zip(resultTypes, assignment.results.locations))
            {
                spreads.results.push_back(
                    elementAt(std::nullopt, type, type, location, resultArea, resultPositionOf));
                if (!spreads.results.back().position)
                    ++spreads.stackResults;
            }
            spreads.argumentPositions = convention.integerArguments.size() + convention.floatArguments.size();
            spreads.resultPositions = convention.integerResults.size() + convention.floatResults.size();
            // A dispatched call's host-call path calls CallHost under the host convention from the same frame
            // bottom.
            auto const isDispatched =
                isThroughRow || row == StepRowId::CallImport || row == StepRowId::TailCallImport;
            auto const hostBytes =
                isDispatched ? stubOutgoingBytes(_conventions.host, 1, _memory) : uint32_t { 0 };
            spreads.outgoingBytes = std::max(hostBytes, resultArea + assignment.results.memoryBytes);
            if (isTail)
            {
                // Twice the callee's area, so that a grown area's moved frame link never lands on an argument
                // not yet moved; a host path keeps the forwarded result pointer past its stub's outgoing
                // area.
                spreads.outgoingBytes =
                    std::max(isDispatched ? hostBytes + 8 : uint32_t { 0 }, 2 * resultArea);
                spreads.tailAreas = { _incomingBytes, resultArea };
            }
            if (row == StepRowId::TailCall)
            {
                // A call of the function itself jumps to its entry through r11: a jmp rel32 inside its own
                // range would not read as an epilogue (P5b Decision D7).
                spreads.codeIndex =
                    static_cast<uint32_t>(immediatesOf(index)[0] - _context.importedFunctions);
                spreads.tailJump =
                    spreads.codeIndex == _context.codeIndex ? TailJump::Register : TailJump::Relative;
            }
            if (row == StepRowId::Call)
            {
                auto const function = immediatesOf(index)[0];
                Require(function >= _context.importedFunctions); // an import's call is a CallImport
                spreads.codeIndex = static_cast<uint32_t>(function - _context.importedFunctions);
                // Unknown (no per-function table) is MayDiffer: the call reloads.
                spreads.onReturn = spreads.codeIndex < _context.contextOnReturn.size()
                                       ? _context.contextOnReturn[spreads.codeIndex]
                                       : machine::ContextOnReturn::MayDiffer;
                spreads.poppedBytes =
                    convention.stackArgumentCleanup == machine::StackArgumentCleanup::Caller ? 0 : resultArea;
            }
            return spreads;
        }

        /// The form an atomic read-modify-write of @p width that @p lowering lowers emits: a compare-exchange
        /// loop's load, an exchange, or an exchange-add (a negated one's too).
        [[nodiscard]] static Mnemonic atomicFormOf(AtomicWidthRow const& width,
                                                   AtomicLowering lowering) noexcept
        {
            switch (lowering)
            {
                case AtomicLowering::CompareExchangeLoop: return width.load;
                case AtomicLowering::Exchange: return width.exchange;
                case AtomicLowering::ExchangeAdd:
                case AtomicLowering::NegatedExchangeAdd: break;
            }
            return width.exchangeAdd;
        }

        /// Sets @p emitter's forms, @p chosen's, and @p constant where the forms take one, as @p choice makes
        /// them of the instruction at @p index, and @p facts to what the choice found of it.
        void chooseForms(FormChoice choice,
                         uint32_t index,
                         Emission& emitter,
                         std::optional<int64_t>& constant,
                         std::array<Mnemonic, ChosenFormCount>& chosen,
                         machine::Facts& facts)
        {
            auto const operands = operandsOf(index);
            if (choice == FormChoice::FoldedComparison || choice == FormChoice::FoldedComparisonFirst)
            {
                // The comparison folded into operand 2 (a select's) or 0: its form, and its immediate or word
                // in memory.
                auto const compare = definitionOf(operands[choice == FormChoice::FoldedComparison ? 2 : 0]);
                Require(compare.has_value()); // the row's pattern folded it
                auto const folded = foldedComparisonOf(*compare);
                chosen[0] = folded.form;
                if (folded.operands == RegisterClass::Float)
                    facts = facts.with(machine::Fact::FoldedFloat);
                if (auto const* const value = std::get_if<machine::Immediate>(&folded.right))
                {
                    constant = value->value;
                    facts = facts.with(machine::Fact::FoldedImmediate);
                }
                else if (std::holds_alternative<machine::MemoryOperand>(folded.right))
                    facts = facts.with(machine::Fact::FoldedMemory);
                return;
            }
            if (choice == FormChoice::CopySpan || choice == FormChoice::FillSpan)
            {
                // A bulk memory operation's offset span, of its memories (#541's L7).
                auto const destination = *constantOf(operands[0]);
                constant = copySpanOf(
                    destination, choice == FormChoice::CopySpan ? *constantOf(operands[1]) : destination);
                return;
            }
            auto const immediates = immediatesOf(index);
            // The access's bytes; a global's store has the global alone, and reads neither this nor copy.
            auto const size = immediates.size() > 1 ? immediates[1] : uint64_t { 0 };
            // A copy at the width the access's operation writes its register at: 64 bits for 8, else 32.
            auto const copy = size == 8 ? Mnemonic::Mov64RR : Mnemonic::Mov32RR;
            switch (choice)
            {
                case FormChoice::Load: {
                    auto const extension = static_cast<intermediate::Extension>(immediates[2]);
                    auto const loaded = static_cast<Type>(immediates[3]);
                    auto const form = std::ranges::find_if(LoadFormTable, [&](LoadForm const& candidate) {
                        return candidate.type == loaded && candidate.size == static_cast<uint8_t>(size)
                               && (candidate.extension == extension || candidate.type == Type::F32
                                   || candidate.type == Type::F64);
                    });
                    Require(form != LoadFormTable.end());
                    emitter.form = form->form;
                }
                    return;
                case FormChoice::Store:
                    emitter.form =
                        storeFormOf(_function.typeOf(operands[1]), static_cast<uint8_t>(immediates[1])).form;
                    return;
                case FormChoice::StoreImmediate: {
                    auto const& form =
                        storeFormOf(_function.typeOf(operands[1]), static_cast<uint8_t>(immediates[1]));
                    constant = storedImmediateOf(form, *constantOf(operands[1]));
                    Require(constant.has_value()); // StoredConst matched it
                    emitter.form = form.immediateForm;
                }
                    return;
                case FormChoice::AtomicStore:
                    emitter.form = atomicWidthOf(size).exchange;
                    emitter.alternate = copy;
                    return;
                case FormChoice::AtomicReadModifyWrite: {
                    auto const& width = atomicWidthOf(size);
                    auto const lowering =
                        atomicReadModifyWriteRowOf(static_cast<binary::AtomicOperation>(immediates[2]))
                            .lowering;
                    emitter.form = atomicFormOf(width, lowering);
                    emitter.alternate = copy;
                    chosen = { size == 8 ? Mnemonic::Neg64R : Mnemonic::Neg32R, width.wrap };
                }
                    return;
                case FormChoice::AtomicCompareExchange:
                    emitter.form = atomicWidthOf(size).compareExchange;
                    emitter.alternate = atomicWidthOf(size).wrap;
                    return;
                case FormChoice::AtomicUnused:
                case FormChoice::AtomicUnusedImmediate: {
                    auto const operation = static_cast<binary::AtomicOperation>(immediates[2]);
                    auto const isImmediate = choice == FormChoice::AtomicUnusedImmediate;
                    emitter.form =
                        inMemoryFormOf(operation,
                                       Locking::Locked,
                                       isImmediate ? InMemoryOperand::Immediate : InMemoryOperand::Register,
                                       size);
                    Require(emitter.form != Mnemonic::Ud2);
                    if (isImmediate)
                    {
                        constant = inMemoryImmediateOf(*constantOf(operands[1]), size);
                        Require(constant.has_value()); // UnusedResultConst matched it
                    }
                }
                    return;
                case FormChoice::StoredUnused:
                case FormChoice::StoredUnusedImmediate: {
                    auto const stored = storedReadModifyWriteOf(index);
                    Require(stored.has_value()); // StoredReadModifyWrite matched it
                    auto const isImmediate = choice == FormChoice::StoredUnusedImmediate;
                    emitter.form =
                        inMemoryFormOf(stored->readModifyWrite,
                                       Locking::Plain,
                                       isImmediate ? InMemoryOperand::Immediate : InMemoryOperand::Register,
                                       size);
                    Require(emitter.form != Mnemonic::Ud2);
                    if (isImmediate)
                    {
                        constant = inMemoryImmediateOf(*constantOf(stored->operand), size);
                        Require(constant.has_value()); // StoredReadModifyWriteConst matched it
                    }
                }
                    return;
                case FormChoice::GlobalLoad:
                    emitter.form = valueFormOf(static_cast<Type>(immediates[1])).load;
                    return;
                case FormChoice::FieldLoad: {
                    auto const extension = static_cast<intermediate::Extension>(immediates[2]);
                    auto const loaded = static_cast<Type>(immediates[3]);
                    if (loaded == Type::Ref || loaded == Type::V128)
                    {
                        emitter.form = loaded == Type::Ref ? Mnemonic::Mov64RM : Mnemonic::MovdquRM;
                        return;
                    }
                    auto const found = std::ranges::find_if(LoadFormTable, [&](LoadForm const& candidate) {
                        return candidate.type == loaded && candidate.size == size
                               && (candidate.extension == extension || candidate.type == Type::F32
                                   || candidate.type == Type::F64);
                    });
                    Require(found != LoadFormTable.end());
                    emitter.form = found->form;
                }
                    return;
                case FormChoice::FieldStore: {
                    // A Ref field is its word, stored as an I64's.
                    auto const valueType = _function.typeOf(operands[2]);
                    emitter.form = storeFormOf(valueType == Type::Ref ? Type::I64 : valueType,
                                               static_cast<uint8_t>(size))
                                       .form;
                }
                    return;
                case FormChoice::GlobalStore:
                    emitter.form = valueFormOf(_function.typeOf(operands[0])).store;
                    return;
                // A select's, which has no immediates: chosen before the switch.
                case FormChoice::FoldedComparison:
                case FormChoice::FoldedComparisonFirst:
                case FormChoice::CopySpan:
                case FormChoice::FillSpan: break; // uncovered(exhaustive-switch)
            }
            Require(false); // uncovered(exhaustive-switch)
        }

        /// The operands a row's steps read in place of the instruction's, where its pattern folds an
        /// operand's definition: the lea's base and index, and its scale.
        struct PatternOperands
        {
            std::array<ValueId, StepOperandSlots> values {}; ///< Operand0 on.
            std::size_t count = 0;                           ///< How many.
            uint8_t scale = 1;                               ///< A Memory operand's PatternScale.
        };

        /// The operands the steps of a row of @p pattern read for the instruction at @p index, if its pattern
        /// folds a definition: AddOfAddConst's inner add's two (and the constant), ScaledIndexAdd's other
        /// operand and the shl's index (and its scale), AndOfNot's complemented operand and the other.
        [[nodiscard]] std::optional<PatternOperands> patternOperandsOf(Pattern pattern, uint32_t index) const
        {
            auto const operands = operandsOf(index);
            switch (pattern)
            {
                case Pattern::AddOfAddConst: {
                    auto const folded = addOfAddOf(index);
                    Require(folded.has_value()); // AddOfAddConst matched it
                    return PatternOperands { .values = { folded->base, folded->index, operands[1] },
                                             .count = 3 };
                }
                case Pattern::ScaledIndexAdd: {
                    auto const scaled = scaledIndexOf(index);
                    Require(scaled.has_value()); // ScaledIndexAdd matched it
                    return PatternOperands { .values = { operands[1 - scaled->position], scaled->index },
                                             .count = 2,
                                             .scale = scaled->scale };
                }
                case Pattern::StoredReadModifyWrite:
                case Pattern::StoredReadModifyWriteConst: {
                    auto const stored = storedReadModifyWriteOf(index);
                    Require(stored.has_value()); // the pattern matched it
                    return PatternOperands { .values = { operands[0], stored->operand }, .count = 2 };
                }
                case Pattern::AndOfNot: {
                    auto const folded = foldedNotOf(index);
                    Require(folded.has_value()); // AndOfNot matched it
                    return PatternOperands { .values = { folded->operand, operands[1 - folded->position] },
                                             .count = 2 };
                }
                default: return std::nullopt;
            }
        }

        /// The loads and comparisons folded into the instruction at an index, as its row's steps reach them.
        class FoldedOperands final: public IStepSelection
        {
          public:
            FoldedOperands(FunctionSelection& selection, uint32_t index) noexcept:
                _selection { selection }, _index { index }
            {
            }

            [[nodiscard]] MachineOperand foldedLoadAt(std::size_t position) override
            {
                return _selection.foldedLoadAt(_index, position);
            }

            [[nodiscard]] FoldedComparisonRegisters foldedComparisonAt(std::size_t position) override
            {
                auto const compare = _selection.definitionOf(_selection.operandsOf(_index)[position]);
                Require(compare.has_value()); // the row's pattern folded it
                auto const folded = _selection.foldedComparisonOf(*compare);
                auto const registerIn = [](MachineOperand const& operand) -> std::optional<VirtualRegister> {
                    if (auto const* const reg = std::get_if<machine::RegisterOperand>(&operand))
                        return reg->name.virtualRegister();
                    if (auto const* const memory = std::get_if<machine::MemoryOperand>(&operand))
                        return memory->base.virtualRegister();
                    return std::nullopt;
                };
                auto const left = registerIn(folded.left);
                Require(left.has_value());
                return FoldedComparisonRegisters { .left = *left,
                                                   .right = registerIn(folded.right),
                                                   .condition = folded.condition };
            }

            [[nodiscard]] MachineOperand floatConstantAt(std::size_t position) override
            {
                auto const constant = _selection.floatConstantOf(_selection.operandsOf(_index)[position]);
                Require(constant.has_value()); // its pattern (RhsFloatConst, LhsFloatConst) matched it
                return _selection._machine.addConstant(*constant);
            }

            [[nodiscard]] HeapRegisters heapOf() override
            {
                return _selection.heapOf(_selection.operandsOf(_index)[0]);
            }

            [[nodiscard]] CheckedObject checkedObjectOf() override
            {
                auto const* const checked = _selection.checkedAccessOf(_selection.fieldAccessOf(_index));
                Require(checked != nullptr); // Fact::ObjectChecked holds
                return checked->checked;
            }

            [[nodiscard]] MachineOperand accessAt(std::size_t position) override
            {
                return _selection.accessAt(_selection.operandsOf(_index)[position],
                                           _selection.immediatesOf(_index)[0]);
            }

            [[nodiscard]] CheckedArrayRegisters checkedArrayOf(std::size_t position) override
            {
                auto const* const checked = _selection.checkedArrayAt(_index, position);
                Require(checked != nullptr); // Fact::ArrayChecked, or an ArrayCheck row before
                return CheckedArrayRegisters { .offset = checked->checked.offset,
                                               .relative = checked->checked.relative,
                                               .length = checked->checked.length };
            }

            void keepCheckedArray(std::size_t position, CheckedArrayRegisters const& array) override
            {
                auto const operands = _selection.operandsOf(_index);
                auto const found =
                    std::ranges::find_if(_selection._checkedAccesses, [&](CheckedAccess const& checked) {
                        return checked.base == operands[0] && checked.object == operands[position];
                    });
                // A check the block made of the array's first bytes, extended to its header, its length read.
                if (found != _selection._checkedAccesses.end())
                {
                    found->checked.reach =
                        std::max(found->checked.reach, uint64_t { garbagecollection::ArrayHeaderBytes });
                    found->checked.length = array.length;
                    return;
                }
                _selection._checkedAccesses.push_back(
                    CheckedAccess { .base = operands[0],
                                    .object = operands[position],
                                    .checked = CheckedObject { .offset = array.offset,
                                                               .relative = array.relative,
                                                               .reach = garbagecollection::ArrayHeaderBytes,
                                                               .length = array.length } });
            }

            [[nodiscard]] VirtualRegister operandRegisterOf(std::size_t position) override
            {
                return _selection.registerOf(_selection.operandsOf(_index)[position]);
            }

            [[nodiscard]] VirtualRegister callStub(RuntimeStub stub,
                                                   std::span<VirtualRegister const> words) override
            {
                return _selection.callStubOf(stub, words, _index);
            }

            void setEntryOperand(std::size_t position, MachineOperand const& operand) override
            {
                _selection._machine.operands(_selection._entryInstruction)[position] = operand;
            }

            [[nodiscard]] VirtualRegister memoryView() override
            {
                Require(_selection._memory0View.has_value()); // Fact::MemoryViewKnown
                return *_selection._memory0View;
            }

            void trapsStore(VirtualRegister countdown) override { _selection._writer.trapsStore(countdown); }

            [[nodiscard]] VirtualRegister narrowedRegisterOf(std::size_t position) override
            {
                auto const narrowed = _selection.narrowOf(_selection.operandsOf(_index)[position]);
                Require(narrowed.has_value()); // the row's pattern (Narrow*) matched it
                return _selection.registerOf(*narrowed);
            }

            [[nodiscard]] int64_t operandConstantOf(std::size_t position) override
            {
                auto const constant = _selection.constantOf(_selection.operandsOf(_index)[position]);
                Require(constant.has_value()); // the row's pattern matched it
                return static_cast<int64_t>(*constant);
            }

            [[nodiscard]] machine::Convention hostConvention() override
            {
                return _selection._conventions.host.convention;
            }

            void addPollCallSite() override
            {
                auto& machine = _selection._machine;
                Require(machine.instructionCount() != 0);
                machine.addCallSite(machine.instructionCount() - 1,
                                    stubOutgoingBytes(_selection._conventions.host, 1, _selection._memory));
            }

            void addCallSite(uint32_t outgoingBytes) override
            {
                auto& machine = _selection._machine;
                Require(machine.instructionCount() != 0);
                machine.addCallSite(machine.instructionCount() - 1, outgoingBytes);
            }

            void addDiscardedSite() override { _selection.recordDiscardedSite(); }

            void setExceptionEdges() override
            {
                auto& memory = _selection._memory;
                auto const& function = _selection._function;
                auto edges = std::pmr::vector<machine::EdgeTo> { &memory };
                auto passed = std::pmr::vector<std::pmr::vector<VirtualRegister>> { &memory };
                passed.reserve(function.targets(function.instruction(_index)).size());
                _selection.appendExceptionEdges(_index, edges, passed);
                _selection._machine.setEdges(_selection._writer.block(), edges);
            }

            [[nodiscard]] std::size_t spreadSizeOf(machine::SpreadRule rule) override
            {
                Require(rule
                        == machine::SpreadRule::ReturnedInArea); // the one list a ForEach of x86-64's takes
                return _selection._returnedInArea.size();
            }

            [[nodiscard]] SpreadElement spreadElementOf(machine::SpreadRule rule,
                                                        std::size_t element) override
            {
                Require(rule == machine::SpreadRule::ReturnedInArea);
                auto const& returned = _selection._returnedInArea[element];
                return SpreadElement { .reg = _selection.registerOf(
                                           _selection.operandsOf(_index)[returned.value]),
                                       .location = returned.offset,
                                       .facts = returned.facts };
            }

            [[nodiscard]] MachineOperand resultRegisterOperand(std::size_t position) override
            {
                auto const value = _selection._resultRegisterValues[position];
                if (value == NoReturnedValue)
                    return immediate(0);
                return _selection._writer.use(_selection.registerOf(_selection.operandsOf(_index)[value]));
            }

            [[nodiscard]] uint32_t poppedBytes() override { return _selection._incomingBytes; }

            [[nodiscard]] VirtualRegister resultArea() override
            {
                Require(_selection._resultArea.has_value()); // the caller passed its area
                return *_selection._resultArea;
            }

          private:
            FunctionSelection& _selection;
            uint32_t _index;
        };

        /// The class of the register of a result of @p type.
        [[nodiscard]] static constexpr ResultClass resultClassOf(Type type) noexcept
        {
            if (type == Type::V128)
                return ResultClass::Wide;
            if (type == Type::F32 || type == Type::F64)
                return ResultClass::Float;
            return ResultClass::General;
        }

        /// The facts of the block's memos that @p row's providers name registers of, for the instruction at
        /// @p index (#541's L9), its operands in @p registers of which its row reads @p read, and @p
        /// sharedLimit the bound - size its bound's definition made: computed only where the row names them,
        /// before its first step.
        [[nodiscard]] machine::Facts memoFactsOf(StepRowId row,
                                                 uint32_t index,
                                                 uint8_t read,
                                                 std::span<VirtualRegister const> registers,
                                                 std::optional<VirtualRegister> sharedLimit) const
        {
            using machine::Fact;
            auto const named = StepRowTable[std::to_underlying(row)].named;
            auto facts = machine::Facts {};
            // Operand 0 zero-extended already: its high half known zero, or the block's copy of it.
            if (named.contains(Fact::ZeroExtensionKnown)
                && (operandHighHalfIsZero(_writer, read, registers)
                    || ((read & 1U) != 0 && !registers.empty() && _writer.zeroExtensionOf(registers[0]))))
                facts = facts.with(Fact::ZeroExtensionKnown);
            // An index-clamped check's bound - size: its bound's definition's, or the block's.
            if (named.contains(Fact::LimitKnown)
                && (sharedLimit
                    || ((read & 4U) != 0 && _writer.boundLessOf(registers[2], immediatesOf(index)[2]))))
                facts = facts.with(Fact::LimitKnown);
            // The array the row checks: operand 1's (ArrayCheck), or operand 3's (SourceArrayCheck).
            if (named.contains(Fact::ArrayChecked))
            {
                auto const* const checked = checkedObjectAt(
                    index, row == StepRowId::SourceArrayCheck ? std::size_t { 3 } : std::size_t { 1 });
                if (checked == nullptr)
                    facts = facts.with(Fact::ArrayReachGrows);
                else
                {
                    facts = facts.with(Fact::ArrayChecked);
                    if (checked->length)
                        facts = facts.with(Fact::ArrayLengthRead);
                    if (checked->reach < garbagecollection::ArrayHeaderBytes)
                        facts = facts.with(Fact::ArrayReachGrows);
                }
            }
            return facts;
        }

        /// The block's check of the array the instruction at @p index's operand @p position is, if it made
        /// one.
        [[nodiscard]] CheckedObject const* checkedObjectAt(uint32_t index, std::size_t position) const
        {
            auto const* const checked = checkedArrayAt(index, position);
            return checked == nullptr ? nullptr : &checked->checked;
        }

        /// Emits StepRows.def's @p row for the instruction at @p index, its selection row's forms and
        /// condition those of @p emitter and its constant operand @p constant, and defines its result: the
        /// register the steps bound to it, or the guarded address a Bind step made it; @p chosenFacts what
        /// its FormChoice found of it.
        StepBindings emitStepRow(StepRowId row,
                                 uint32_t index,
                                 Emission const& emitter = {},
                                 std::optional<int64_t> constant = std::nullopt,
                                 std::optional<PatternOperands> const& pattern = std::nullopt,
                                 std::array<Mnemonic, ChosenFormCount> const& chosen = { Mnemonic::Ud2,
                                                                                         Mnemonic::Ud2 },
                                 machine::Facts chosenFacts = {})
        {
            auto const operands =
                pattern ? std::span<ValueId const>(pattern->values).first(pattern->count) : operandsOf(index);
            // The operands the four operand slots name; one past them the row reads through a provider
            // (OperandRegister), as array.copy's six (#541).
            auto const slotted = std::min(operands.size(), StepOperandSlots);
            // A register of each operand the steps read, in operand order; none of an operand read as an
            // immediate, which is then not materialized.
            // An operand folded as a guarded address (AddressFolded) is read as its address, not a register.
            auto const& stepRow = StepRowTable[std::to_underlying(row)];
            auto const read = (stepRow.operandsRead & 1U) != 0 && isAddressFolded(index)
                                  ? stepRow.operandsRead & ~1U
                                  : stepRow.operandsRead;
            auto registers = std::array<VirtualRegister, StepOperandSlots> {};
            auto addresses = std::array<std::optional<GuardedAddress>, StepOperandSlots> {};
            for (auto const position: std::views::iota(std::size_t { 0 }, slotted))
            {
                if ((read & (1U << position)) != 0)
                    registers[position] = registerOf(operands[position]);
                if (stepRow.readsAddresses)
                    addresses[position] = guardedAddressOf(operands[position]);
            }
            auto const used = std::span<VirtualRegister const>(registers).first(slotted);
            auto const immediates = immediatesOf(index);
            // A memory check's bound - span, where the bound's definition made it (BoundLess).
            auto const isMemoryCheck =
                std::ranges::contains(MemoryCheckOperations, _function.instruction(index).operation);
            // The facts a row's steps test, computed only for a row that names one (most name none): the
            // instruction's, or a frame's alone (#541's L3).
            auto facts = machine::Facts {};
            switch (StepRowTable[std::to_underlying(row)].factSource)
            {
                case FactSource::None: break;
                case FactSource::Instruction:
                    facts = factsOf(
                        index, StepRowTable[std::to_underlying(row)].named, static_cast<uint8_t>(read), used);
                    break;
                case FactSource::Frame: facts = frameFactsOf(index); break;
                case FactSource::Call: facts = callFactsOf(); break;
            }
            if (constant && fitsByte(*constant))
                facts = facts.with(machine::Fact::ImmediateEncodes);
            if (constant && (row == StepRowId::DivUnsignedConst || row == StepRowId::RemUnsignedConst))
                facts = facts.unitedWith(divisionFactsOf(static_cast<uint32_t>(*constant)));
            facts = facts.unitedWith(chosenFacts);
            auto const sharedLimit = isMemoryCheck ? boundLessOf(operands[2], immediates[2]) : std::nullopt;
            facts = facts.unitedWith(memoFactsOf(row, index, static_cast<uint8_t>(read), used, sharedLimit));
            auto const isI32 = !operands.empty() && _function.typeOf(operands[0]) == Type::I32;
            auto folded = FoldedOperands { *this, index };
            // A terminator's edges, where its row names them: made after its operands' registers and its
            // facts, as the C++ the rows replaced made them (#541's E14).
            auto const edges = StepRowTable[std::to_underlying(row)].namesEdges
                                   ? edgesOf(index)
                                   : std::pmr::vector<machine::BlockId> { &_memory };
            auto const inputs =
                StepInputs { .facts = facts,
                             .operands = used,
                             .immediates = immediates,
                             .addresses = std::span<std::optional<GuardedAddress> const>(addresses).first(
                                 stepRow.readsAddresses ? slotted : 0),
                             .sharedLimit = sharedLimit,
                             .form = emitter.form,
                             .alternate = emitter.alternate,
                             .condition = emitter.condition,
                             .chosen = chosen,
                             .constant = constant,
                             .typeValue = typeValueOf(index),
                             .edges = edges,
                             .width = isI32 ? IntegerWidth::Bits32 : IntegerWidth::Bits64,
                             .scale = pattern ? pattern->scale : uint8_t { 1 },
                             .result = resultClassOf(_function.instruction(index).type),
                             .selection = &folded,
                             .call = _call ? &*_call : nullptr };
            auto const bindings = x86_64::emitStepRow(_writer, row, inputs);
            if (StepRowTable[std::to_underlying(row)].result == machine::RowResult::None)
                return bindings;
            auto const& second = bindings.registers[std::to_underlying(machine::Slot::Result1)];
            if (bindings.address)
                defineAddress(index, *bindings.address);
            else if (second)
                defineAll(
                    index,
                    std::array { *bindings.registers[std::to_underlying(machine::Slot::Result)], *second });
            else
                define(index, *bindings.registers[std::to_underlying(machine::Slot::Result)]);
            return bindings;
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
        [[nodiscard]] HeapRegisters const& heapOf(ValueId base);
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
        /// The stub call of StubRows.def's @p row for the instruction at @p index (#528's E6): its words in
        /// order (machine::stubWordRegisters()), callStubOf(), and the instruction's result the stub's value
        /// where the row says.
        void emitStubCall(StubRowId row, uint32_t index);
        /// The stub row the instruction at @p index chooses from @p row on (StubChoiceTable): @p row itself
        /// where none is chosen.
        [[nodiscard]] StubRowId chosenStubRow(StubRowId row, uint32_t index) const;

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
        /// A result a return of the function passes past its result registers (noteReturnedValues()).
        struct ReturnedValue
        {
            uint32_t value;       ///< Its position among the return's values.
            int64_t offset;       ///< Its offset in the caller's area.
            machine::Facts facts; ///< OnStack, and its type's IsFloat, IsVector, IsReference.
        };
        std::pmr::vector<ReturnedValue> _returnedInArea { &_memory }; ///< Each, in order.
        /// The result each of the internal convention's result registers takes, NoReturnedValue for none.
        std::array<uint32_t, ReturnRegisterCount> _resultRegisterValues {
            NoReturnedValue, NoReturnedValue, NoReturnedValue, NoReturnedValue
        };
        /// Memory 0's view, loaded by the context load just emitted: the loads of one loadContext run (the
        /// IR's loadContext() emits memory 0's base and bound in a row) share it. Kept only from one
        /// LoadContext row to the next: any other row forgets it, a block's terminator among them, so that
        /// every reader is dominated by its load.
        std::optional<VirtualRegister> _memory0View {};
        std::optional<CallSpreads> _call {}; ///< The lists of the call being emitted (#541's L4).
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
        /// What reaches a field access's object.
        enum class FieldKind : uint8_t
        {
            StructField,  ///< A struct's field: the object checked here, or its check extended.
            ArrayElement, ///< An array element's: its checkArrayIndex checked it, under that check's
                          ///< heapBase.
        };
        /// What a field access reaches (fieldAccessOf()).
        struct FieldAccess
        {
            ValueId base;   ///< The heapBase the block's check of the object is kept by.
            ValueId object; ///< The object's Ref.
            FieldKind kind; ///< A struct's field or an array element's.
            uint64_t reach; ///< The bytes past the object's start a struct's field reaches.
        };
        /// What a field access (struct.get, struct.set, an array element's) at @p index reaches: the object
        /// and heapBase the block's checks are kept by, and how far a struct's field reaches.
        [[nodiscard]] FieldAccess fieldAccessOf(uint32_t index) const;
        /// The block's check of @p access's object under its heapBase, if it made one.
        [[nodiscard]] CheckedAccess const* checkedAccessOf(FieldAccess const& access) const;
        /// The block's check of the array the instruction at @p index's operand @p position is, under the
        /// heapBase of its operand 0, if it made one (StepProvider::CheckedArray).
        [[nodiscard]] CheckedAccess const* checkedArrayAt(uint32_t index, std::size_t position) const;
        /// Keeps what a row's steps made that later rows reach: heapBase's registers (HeapRegisters) and a
        /// struct field's check of its object (the block's CheckedObject memo).
        void keepBindings(StepRowId row, uint32_t index, StepBindings const& bindings);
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
        // The emitters by group, each a switch of its own: values, then memory and tables.
        auto const kind = row.emitter.kind;
        // Memory 0's view is kept across a run of context loads alone (LoadContext's MemoryView).
        if (!isStepRow(row.emitter, StepRowId::LoadContext))
            _memory0View.reset();
        if (endsTrapCountdown(index))
            _writer.trapsStore(std::nullopt);
        if (kind == EmitterKind::Steps)
            emitStepRow(row, index);
        else if (kind == EmitterKind::StubCall)
            emitStubCall(chosenStubRow(static_cast<StubRowId>(row.emitter.parameter), index), index);
        else if (kind <= EmitterKind::VectorSequence)
            emitArithmetic(row, index);
        else
            emitMemory(row, index);
    }

    FunctionSelection::FieldAccess FunctionSelection::fieldAccessOf(uint32_t index) const
    {
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const definition = definitionOf(operands[0]);
        Require(definition.has_value());
        auto const& defining = _function.instruction(*definition);
        // An element's array was checked by its checkArrayIndex, under that check's heapBase.
        if (defining.operation == Operation::CheckArrayIndex)
            return FieldAccess { .base = _function.operands(defining.operands)[0],
                                 .object = operands[1],
                                 .kind = FieldKind::ArrayElement,
                                 .reach = 0 };
        return FieldAccess { .base = operands[0],
                             .object = operands[1],
                             .kind = FieldKind::StructField,
                             .reach = immediates[0] + immediates[1] };
    }

    FunctionSelection::CheckedAccess const* FunctionSelection::checkedAccessOf(
        FieldAccess const& access) const
    {
        auto const found = std::ranges::find_if(_checkedAccesses, [&](CheckedAccess const& checked) {
            return checked.base == access.base && checked.object == access.object;
        });
        return found == _checkedAccesses.end() ? nullptr : &*found;
    }

    FunctionSelection::CheckedAccess const* FunctionSelection::checkedArrayAt(uint32_t index,
                                                                              std::size_t position) const
    {
        auto const operands = operandsOf(index);
        return checkedAccessOf(FieldAccess { .base = operands[0],
                                             .object = operands[position],
                                             .kind = FieldKind::ArrayElement,
                                             .reach = garbagecollection::ArrayHeaderBytes });
    }

    void FunctionSelection::keepBindings(StepRowId row, uint32_t index, StepBindings const& bindings)
    {
        auto const registerAt = [&bindings](machine::Slot slot) {
            return *bindings.registers[std::to_underlying(slot)];
        };
        switch (row)
        {
            case StepRowId::HeapBase: {
                auto const result = _function.operands(_function.instruction(index).results)[0];
                if (_heaps.empty())
                    _heaps.resize(_function.valueCount());
                _heaps[static_cast<std::size_t>(std::to_underlying(result))] =
                    HeapRegisters { .view = registerAt(machine::Slot::General0),
                                    .base = registerAt(machine::Slot::Result),
                                    .start = registerAt(machine::Slot::General1),
                                    .bound = registerAt(machine::Slot::General2) };
            }
                return;
            // What a call's row keeps for a later row of its sequence (#541's L4).
            case StepRowId::ImportRow: _call->row = registerAt(machine::Slot::General4); return;
            case StepRowId::SaveContext: _call->context = registerAt(machine::Slot::General0); return;
            case StepRowId::PassResultArea:
                _call->resultArea = bindings.registers[std::to_underlying(machine::Slot::General0)];
                return;
            case StepRowId::LoadContext:
                // Memory 0's view, which the block's later loads of its base or bound reuse (MemoryView).
                if (auto const& view = bindings.registers[std::to_underlying(machine::Slot::General0)])
                    _memory0View = view;
                return;
            case StepRowId::LoadField:
            case StepRowId::StoreField: {
                auto const access = fieldAccessOf(index);
                if (access.kind == FieldKind::ArrayElement)
                    return;
                auto const found = std::ranges::find_if(_checkedAccesses, [&](CheckedAccess const& checked) {
                    return checked.base == access.base && checked.object == access.object;
                });
                if (found != _checkedAccesses.end())
                {
                    found->checked.reach = std::max(found->checked.reach, access.reach);
                    return;
                }
                _checkedAccesses.push_back(CheckedAccess {
                    .base = access.base,
                    .object = access.object,
                    .checked = CheckedObject { .offset = registerAt(machine::Slot::General0),
                                               .relative = registerAt(machine::Slot::General1),
                                               .reach = access.reach,
                                               .length = std::nullopt } });
            }
                return;
            default: return;
        }
    }

    HeapRegisters const& FunctionSelection::heapOf(ValueId base)
    {
        auto const position = static_cast<std::size_t>(std::to_underlying(base));
        Require(position < _heaps.size() && _heaps[position].has_value()); // the verifier's heap-address rule
        return *_heaps[position];
    }

    void FunctionSelection::emitArithmetic(SelectionRow const& row, uint32_t index)
    {
        auto const& emitter = row.emitter;
        switch (row.emitter.kind)
        {
            case EmitterKind::Nothing: return;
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
            default: Require(false); // uncovered(kind-of-another-group)
        }
    }

    void FunctionSelection::emitMemory(SelectionRow const& row, uint32_t index)
    {
        switch (row.emitter.kind)
        {
            case EmitterKind::VectorChoice: emitVectorChoice(row, index); return;
            case EmitterKind::Shuffle: emitShuffle(index); return;
            default: Require(false); // uncovered(kind-of-another-group)
        }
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
    /// i8x16.shuffle at @p index (EmitterKind::Shuffle, shufflePattern()): ShufflePatternTable's cheapest row
    /// the target's features run, emitted as its shape's ShuffleShapeTable row says: its sequence template
    /// made concrete by the match (shuffleSequenceOf()), in the function's encoding, or SSE2's fallback by
    /// the steps of StepRows.def's ShuffleWords.
    void FunctionSelection::emitShuffle(uint32_t index)
    {
        // Index the lanes by their own extent, not the immediates': GCC's release optimizer cannot bound
        // the immediates' count and reports the store as a stringop-overflow (-Werror=stringop-overflow=).
        auto const immediates = immediatesOf(index);
        Require(immediates.size()
                == std::tuple_size_v<ShuffleLanes>); // i8x16.shuffle has sixteen lane immediates
        auto const lanes = shuffleLanesOf(immediates);
        auto const match = selectShuffle(lanes, _features);
        auto const& shape = shuffleShapeRow(ShufflePatternTable[std::to_underlying(match.pattern)].shape);
        if (shape.stepRow)
        {
            emitStepRow(*shape.stepRow, index);
            return;
        }
        auto const sequence = shuffleSequenceOf(shape, lanes, match);
        Require(isWellFormed(sequence));
        emitVectorSequence(sequence, vectorEncodingFor(_features), index, {});
    }

    StubRowId FunctionSelection::chosenStubRow(StubRowId row, uint32_t index) const
    {
        auto const found = std::ranges::find(StubChoiceTable, row, &StubChoiceRow::row);
        if (found == StubChoiceTable.end())
            return row;
        auto const offset = [&]() -> uint64_t {
            switch (found->choice)
            {
                case StubChoice::DefaultWithoutOperands: return ownOperandsOf(index).empty() ? 1 : 0;
                case StubChoice::Immediate0: return immediatesOf(index)[0];
                case StubChoice::Immediate1: return immediatesOf(index)[1];
            }
            return 0; // uncovered(exhaustive-switch)
        }();
        return static_cast<StubRowId>(std::to_underlying(row) + offset);
    }

    void FunctionSelection::emitStubCall(StubRowId row, uint32_t index)
    {
        auto const& stub = stubRow(row);
        auto const operands = operandsOf(index);
        auto const immediates = immediatesOf(index);
        auto const own = ownOperandsOf(index);
        // The operands cross the host scratch, one value per cell, for a stub that roots them (D18).
        if (machine::passesOperandsInScratch(stub.stub) && !own.empty())
            passPayload(own, index);
        // Each float operand a word passes as bits (OperandBits) moved to a General register first, in the
        // order the words first name them (movd or movq).
        auto bits = std::array<std::optional<VirtualRegister>, StubRowOperands> {};
        for (auto const& word: stub.used())
            if (word.kind == machine::StubWordKind::OperandBits && !bits[word.index])
            {
                auto const value = operands[word.index];
                bits[word.index] = _writer.general();
                _writer.emit(_function.typeOf(value) == Type::F32 ? Mnemonic::MovdRX : Mnemonic::MovqRX,
                             { _writer.def(*bits[word.index]), _writer.use(registerOf(value)) });
            }
        auto const operandRegister = [&](uint8_t operand) {
            return bits[operand] ? *bits[operand] : registerOf(operands[operand]);
        };
        auto const materialize = [&](uint64_t value) {
            return materializeInteger(_writer, IntegerWidth::Bits64, value);
        };
        if (stub.result != machine::StubResult::Halves)
        {
            auto const words = machine::stubWordRegisters<VirtualRegister>(
                stub, immediates, operandRegister, materialize, own.size());
            auto const value =
                callStubOf(stub.stub, std::span<VirtualRegister const>(words).first(stub.count), index);
            if (stub.result == machine::StubResult::Value)
                define(index, value);
            if (stub.result == machine::StubResult::Bits)
            {
                // The result's bits moved into a Float register of its type (movd or movq).
                auto const result = _writer.vector();
                _writer.emit(_function.instruction(index).type == Type::F32 ? Mnemonic::MovdXR
                                                                            : Mnemonic::MovqXR,
                             { _writer.def(result), _writer.use(value) });
                define(index, result);
            }
            return;
        }
        // Each v128 operand a word names split into its halves, in the order the words first name them; then
        // a call per half, and its two values joined.
        auto halves = std::array<std::array<VirtualRegister, 2>, StubRowOperands> {};
        auto split = std::array<bool, StubRowOperands> {};
        for (auto const& word: stub.used())
            if (machine::isHalfWord(word.kind) && !std::exchange(split[word.index], true))
                halves[word.index] = vectorHalvesOf(_writer, operandRegister(word.index));
        auto results = std::array<VirtualRegister, 2> {};
        for (auto const half: { uint8_t { 0 }, uint8_t { 1 } })
        {
            auto const words = machine::stubWordRegistersOf<VirtualRegister>(
                stub,
                half,
                immediates,
                operandRegister,
                [&](uint8_t operand, uint8_t which) { return halves[operand][which]; },
                materialize);
            results[half] =
                callStubOf(stub.stub, std::span<VirtualRegister const>(words).first(stub.count), index);
        }
        define(index, joinedHalves(_writer, vectorEncodingFor(_features), results));
    }
} // namespace

std::expected<machine::MachineFunction, CompileError> Selector::select(
    intermediate::Function const& function, machine::SelectionContext const& context)
{
    return FunctionSelection { function, context, _features, _conventions, _table, _statistics }.run();
}

} // namespace isoline::compiler::x86_64
