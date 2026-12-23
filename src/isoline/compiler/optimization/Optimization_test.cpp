// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/Printer.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/intermediate/testing/GuardEdges.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/optimization/FoldingTable.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/optimization/Rewrite.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/reference/Numerics.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::binary::FuncType;
using isoline::binary::Opcode;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::ModuleBuilder;
using isoline::compiler::CancellationInterruption;
using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::intermediate::BlockId;
using isoline::compiler::intermediate::BranchTo;
using isoline::compiler::intermediate::Builder;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationTable;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::ValueId;
using isoline::compiler::intermediate::verify;
using isoline::compiler::machine::TargetDescription;
using isoline::compiler::optimization::foldingRowOf;
using isoline::compiler::optimization::FoldingTable;
using isoline::compiler::optimization::isFoldable;
using isoline::compiler::optimization::isWideFoldable;
using isoline::compiler::optimization::Pass;
using isoline::compiler::optimization::PassContext;
using isoline::compiler::optimization::PassOutcome;
using isoline::compiler::optimization::PassRow;
using isoline::compiler::optimization::PassStatistic;
using isoline::compiler::optimization::PassStatistics;
using isoline::compiler::optimization::PassStatisticTable;
using isoline::compiler::optimization::PassTable;
using isoline::compiler::optimization::runPasses;
using isoline::compiler::optimization::Verification;
using isoline::compiler::optimization::wideFoldingRowOf;
using isoline::compiler::translation::testing::oneFunction;
using isoline::compiler::translation::testing::Options;
using isoline::compiler::translation::testing::translateOf;
using isoline::runtime::ExecutionMode;
using isoline::runtime::PollSite;
using isoline::runtime::TrapCode;
using isoline::validate::ValidatedModule;

namespace code = isoline::binary::testing;
namespace intermediate = isoline::compiler::intermediate;
namespace optimization = isoline::compiler::optimization;

namespace
{

constexpr auto WasmI32 = isoline::binary::I32;

/// A validated module for the passes' context when the function under test is built by hand.
std::shared_ptr<ValidatedModule const> const& anyModule()
{
    static auto const module = [] {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).function(0, {}, Bytes {});
        auto loaded = ValidatedModule::load(
            builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(loaded.has_value());
        return std::shared_ptr<ValidatedModule const> { std::move(*loaded) };
    }();
    return module;
}

/// What the passes read, for one test.
struct Passes
{
    std::shared_ptr<ValidatedModule const> module = anyModule();
    CompileConfig config { TargetDescription {}, ExecutionMode::Production };
    CompileCancellation cancellation {};
    /// How the passes ask cancellation; it points at cancellation, so a Passes is neither copied nor moved.
    CancellationInterruption interruption { cancellation };

    Passes() = default;
    Passes(Passes const&) = delete;
    Passes(Passes&&) = delete;
    Passes& operator=(Passes const&) = delete;
    Passes& operator=(Passes&&) = delete;
    ~Passes() = default;

    /// The context of a run over a function allocating from @p memory.
    PassContext contextFor(std::pmr::memory_resource& memory,
                           Verification verification = Verification::AfterEachPass)
    {
        return PassContext { .module = *module,
                             .config = config,
                             .interruption = interruption,
                             .memory = memory,
                             .verification = verification,
                             .codeIndex = 0,
                             .loopRegisterBudget = loopRegisterBudget };
    }

    /// What every run's HoistLoopConstants may keep live in a loop (PassContext::loopRegisterBudget).
    uint32_t loopRegisterBudget = 0;

    /// Runs @p rows over @p function, verifying after each against @p memoryMinimumBytes; the run must
    /// succeed.
    /// @return What the passes counted.
    PassStatistics run(Function& function,
                       std::span<PassRow const> rows = PassTable,
                       std::span<uint64_t const> memoryMinimumBytes = {})
    {
        auto context = contextFor(function.memory());
        context.memoryMinimumBytes = memoryMinimumBytes;
        auto const ran = runPasses(function, context, rows);
        INFO((ran ? std::string {} : isoline::compiler::describe(ran.error())));
        REQUIRE(ran.has_value());
        return context.statistics;
    }
};

/// The PassTable row of @p pass, alone.
std::array<PassRow, 1> rowOf(Pass pass)
{
    auto const found = std::ranges::find(PassTable, pass, &PassRow::pass);
    REQUIRE(found != PassTable.end());
    return { *found };
}

/// The instructions of @p function's blocks that are @p operation, removed ones excepted.
std::vector<uint32_t> listed(Function const& function, Operation operation)
{
    auto found = std::vector<uint32_t> {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.block(BlockId { block }).instructions)
            if (function.instruction(index).operation == operation)
                found.push_back(index);
    return found;
}

/// How many of @p function's listed instructions are @p operation.
std::size_t countOf(Function const& function, Operation operation)
{
    return listed(function, operation).size();
}

/// How many listed polls @p function has at @p site (defined with the poll tests).
std::size_t pollsAt(Function const& function, PollSite site);

/// How many listed instructions @p function has, of any operation but Removed.
std::size_t instructionsOf(Function const& function)
{
    auto count = std::size_t { 0 };
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.block(BlockId { block }).instructions)
            if (function.instruction(index).operation != Operation::Removed)
                ++count;
    return count;
}

/// A resource that counts the bytes allocated through it, from the heap.
class CountingResource final: public std::pmr::memory_resource
{
  public:
    /// A counting resource over the heap.
    CountingResource() noexcept = default;

    /// A counting resource over @p upstream, which must outlive it.
    explicit CountingResource(std::pmr::memory_resource& upstream) noexcept: _upstream { &upstream } {}

    /// How many bytes were allocated through it so far, freed ones included.
    [[nodiscard]] uint64_t allocated() const noexcept { return _allocated; }

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        _allocated += bytes;
        return _upstream->allocate(bytes, alignment);
    }

    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
    {
        _upstream->deallocate(pointer, bytes, alignment);
    }

    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

    std::pmr::memory_resource* _upstream = std::pmr::new_delete_resource();
    uint64_t _allocated = 0;
};

/// A function built by hand: an entry block that is the builder's current one. Its arena counts what it
/// allocates.
struct Fixture
{
    CountingResource memory {};
    Function function { memory };
    Builder builder { function };
    BlockId entry = builder.createBlock();

    Fixture() { builder.switchTo(entry); }

    /// A fixture whose function allocates from @p upstream, which must outlive it.
    explicit Fixture(std::pmr::memory_resource& upstream): memory { upstream } { builder.switchTo(entry); }

    /// A constant of @p type with the bits @p bits.
    ValueId constant(Type type, uint64_t bits)
    {
        auto const operation = std::array {
            Operation::I32Const, Operation::I64Const, Operation::F32Const, Operation::F64Const
        }[std::to_underlying(type)];
        return builder.emit(operation, std::array { type }, {}, std::array { bits })[0];
    }

    /// One instruction of @p operation over @p operands, of one result of @p type.
    ValueId emit(Operation operation, Type type, std::span<ValueId const> operands)
    {
        return builder.emit(operation, std::array { type }, operands)[0];
    }
};

/// The type of each operand of @p row, which isFoldable() admits: Float as @p floatType.
std::vector<Type> operandTypesOf(intermediate::OperationRow const& row, Type floatType = Type::F32)
{
    auto types = std::vector<Type> {};
    for (auto const type: intermediate::operandSignatureRow(row.operands).fixed())
        switch (type)
        {
            case intermediate::OperandType::I32: types.push_back(Type::I32); break;
            case intermediate::OperandType::I64: types.push_back(Type::I64); break;
            case intermediate::OperandType::F32: types.push_back(Type::F32); break;
            case intermediate::OperandType::F64: types.push_back(Type::F64); break;
            default: types.push_back(floatType); break;
        }
    return types;
}

/// The result type of @p row for operands of @p operandTypes.
Type resultTypeOf(intermediate::OperationRow const& row, std::span<Type const> operandTypes)
{
    if (auto const fixed = intermediate::fixedTypeOf(row.result))
        return *fixed;
    return operandTypes.front();
}

/// The edge values of each numeric type: signs, widths, shift counts past the width, the extremes of every
/// truncation's range, zeros, infinities, subnormals, and NaNs canonical, signalling, negative and with
/// payloads.
std::vector<uint64_t> const& samplesOf(Type type)
{
    static auto const i32 = std::vector<uint64_t> {
        0,           1,           2,           7,           31,          32,          33,
        63,          64,          0x7F,        0x80,        0xFF,        0x7FFF,      0x8000,
        0x7FFF'FFFF, 0x8000'0000, 0x8000'0001, 0xFFFF'FFFF, 0xFFFF'FFFE, 0x1234'5678, 0xF0F0'0F0F,
    };
    static auto const i64 = std::vector<uint64_t> {
        0,
        1,
        2,
        31,
        32,
        63,
        64,
        65,
        0x7FFF'FFFF,
        0x8000'0000,
        0xFFFF'FFFF,
        0x1'0000'0000,
        0x7FFF'FFFF'FFFF'FFFF,
        0x8000'0000'0000'0000,
        0x8000'0000'0000'0001,
        0xFFFF'FFFF'FFFF'FFFF,
        0xFFFF'FFFF'FFFF'FFFE,
        0x0123'4567'89AB'CDEF,
        0xFFFF'FFFF'8000'0000,
    };
    static auto const f32 = std::vector<uint64_t> {
        0x0000'0000, 0x8000'0000, 0x3F80'0000, 0xBF80'0000, 0x3F00'0000, 0x3FC0'0000, 0x4020'0000,
        0xC020'0000, 0x7F7F'FFFF, 0x0000'0001, 0x0080'0000, 0x7F80'0000, 0xFF80'0000, 0x7FC0'0000,
        0xFFC0'0000, 0x7FA0'0001, 0x7F80'0001, 0x4EFF'FFFF, 0x4F00'0000, 0xCF00'0000, 0xCF00'0001,
        0x4F80'0000, 0x5F00'0000, 0xDF00'0000, 0x5F80'0000, 0xBF7F'FFFF, 0x4B00'0001,
    };
    static auto const f64 = std::vector<uint64_t> {
        0x0000'0000'0000'0000, 0x8000'0000'0000'0000, 0x3FF0'0000'0000'0000, 0xBFF0'0000'0000'0000,
        0x3FE0'0000'0000'0000, 0x3FF8'0000'0000'0000, 0x4004'0000'0000'0000, 0xC004'0000'0000'0000,
        0x7FEF'FFFF'FFFF'FFFF, 0x0000'0000'0000'0001, 0x7FF0'0000'0000'0000, 0xFFF0'0000'0000'0000,
        0x7FF8'0000'0000'0000, 0xFFF8'0000'0000'0000, 0x7FF4'0000'0000'0001, 0x7FF0'0000'0000'0001,
        0x41DF'FFFF'FFE0'0000, 0x41DF'FFFF'FFFF'FFFF, 0x41E0'0000'0000'0000, 0xC1E0'0000'0000'0000,
        0xC1E0'0000'0020'0000, 0x41EF'FFFF'FFFF'FFFF, 0x41F0'0000'0000'0000, 0x43E0'0000'0000'0000,
        0xC3E0'0000'0000'0000, 0x43F0'0000'0000'0000, 0xBFEF'FFFF'FFFF'FFFF, 0x47EF'FFFF'E000'0000,
        0x3690'0000'0000'0000,
    };
    switch (type)
    {
        case Type::I32: return i32;
        case Type::I64: return i64;
        case Type::F32: return f32;
        default: return f64;
    }
}

/// The opcode of the WebAssembly instruction @p operation is named after.
std::optional<Opcode> opcodeOf(Operation operation)
{
    for (auto const& row: isoline::binary::OpcodeTable)
        if (row.text == intermediate::nameOf(operation))
            return row.opcode;
    return std::nullopt;
}

/// @p bits as a runtime::Value of @p type.
isoline::runtime::Value valueOf(Type type, uint64_t bits)
{
    switch (type)
    {
        case Type::I32: return isoline::runtime::I32 { static_cast<uint32_t>(bits) };
        case Type::I64: return isoline::runtime::I64 { bits };
        case Type::F32: return isoline::runtime::F32 { static_cast<uint32_t>(bits) };
        default: return isoline::runtime::F64 { bits };
    }
}

/// The bits of a numeric runtime::Value, zero-extended.
uint64_t bitsOf(isoline::runtime::Value const& value)
{
    return std::visit(
        [](auto const& alternative) -> uint64_t {
            using Alternative = std::decay_t<decltype(alternative)>;
            if constexpr (std::is_same_v<Alternative, isoline::runtime::I32>
                          || std::is_same_v<Alternative, isoline::runtime::I64>
                          || std::is_same_v<Alternative, isoline::runtime::F32>
                          || std::is_same_v<Alternative, isoline::runtime::F64>)
                return uint64_t { alternative.bits };
            else
            {
                FAIL("not a numeric value");
                return 0;
            }
        },
        value);
}

/// What the reference interpreter computes for @p opcode on @p operands of @p types.
optimization::FoldResult referenceOf(Opcode opcode,
                                     std::span<Type const> types,
                                     std::span<uint64_t const> operands)
{
    using isoline::reference::NumericShape;
    auto const fromValue = [](std::expected<isoline::runtime::Value, isoline::runtime::Trap> const& result)
        -> optimization::FoldResult {
        if (!result)
            return std::unexpected { result.error().code };
        return bitsOf(*result);
    };
    switch (isoline::reference::numericShape(opcode))
    {
        case NumericShape::Unary:
            return fromValue(isoline::reference::applyUnary(opcode, valueOf(types[0], operands[0])));
        case NumericShape::Binary:
            return fromValue(isoline::reference::applyBinary(
                opcode, valueOf(types[0], operands[0]), valueOf(types[1], operands[1])));
        case NumericShape::Test:
            return uint64_t { isoline::reference::applyTest(opcode, valueOf(types[0], operands[0])).bits };
        case NumericShape::Compare:
            return uint64_t { isoline::reference::applyCompare(
                                  opcode, valueOf(types[0], operands[0]), valueOf(types[1], operands[1]))
                                  .bits };
        default: FAIL("not a numeric instruction the folder covers"); return 0;
    }
}

/// The text of @p result, for messages.
std::string textOf(optimization::FoldResult const& result)
{
    if (!result)
        return "trap " + std::to_string(std::to_underlying(result.error()));
    return std::to_string(*result);
}

} // namespace

TEST_CASE("Optimization.passTableOrder")
{
    // The plan's Decisions: trivial parameters, folding, control flow, bounds checks, stored values, heap
    // bases (P20b), dead code, control flow; then loop constants, over the final blocks.
    auto const order = std::to_array({ Pass::RemoveTrivialParameters,
                                       Pass::FoldConstants,
                                       Pass::SimplifyControlFlow,
                                       Pass::EliminateBoundsChecks,
                                       Pass::ForwardStoredValues,
                                       Pass::ShareHeapBases,
                                       Pass::EliminateDeadCode,
                                       Pass::SimplifyControlFlow,
                                       Pass::HoistLoopConstants });
    REQUIRE(PassTable.size() == order.size());
    for (auto const [position, pass]: core::views::enumerate(order))
    {
        INFO("row " << position);
        CHECK(PassTable[position].pass == pass);
    }
    // One name per pass, distinct between passes.
    auto names = std::map<std::string_view, Pass> {};
    for (auto const& row: PassTable)
    {
        auto const [entry, inserted] = names.emplace(row.name, row.pass);
        CHECK(entry->second == row.pass);
        CHECK_FALSE(row.name.empty());
        CHECK(row.run != nullptr);
    }
    CHECK(names.size() == std::to_underlying(optimization::LastPass) + 1U);
}

TEST_CASE("Optimization.foldingTableCoversEveryFoldableRow")
{
    // Every WebAssembly numeric instruction has its operation folded, and every folded operation is one of
    // them or canonicalizeNan; the differential test below exercises each row. Wide arithmetic's two results
    // are WideFoldingTable's, which WideArithmetic.foldsMatchNumerics exercises.
    auto numeric = std::size_t { 0 };
    for (auto const& row: OperationTable)
    {
        INFO(intermediate::nameOf(row.operation));
        auto const opcode = opcodeOf(row.operation);
        auto const shape =
            opcode ? isoline::reference::numericShape(*opcode) : isoline::reference::NumericShape::None;
        auto const isWide = shape == isoline::reference::NumericShape::Wide;
        auto const isNumeric = shape != isoline::reference::NumericShape::None && !isWide
                               && row.operands != intermediate::OperandSignature::None;
        if (isNumeric)
            ++numeric;
        CHECK(isFoldable(row) == foldingRowOf(row.operation).has_value());
        CHECK(foldingRowOf(row.operation).has_value()
              == (isNumeric || row.operation == Operation::CanonicalizeNan));
        CHECK(isWideFoldable(row) == wideFoldingRowOf(row.operation).has_value());
        CHECK(wideFoldingRowOf(row.operation).has_value() == isWide);
    }
    CHECK(FoldingTable.size() == numeric + 1);
    // Not folded: select (of any type), the guards, the memory and context operations, the traps.
    for (auto const operation: { Operation::Select,
                                 Operation::CheckMemory,
                                 Operation::GuardAddress,
                                 Operation::Load,
                                 Operation::TrapIf,
                                 Operation::Poll,
                                 Operation::LoadContext,
                                 Operation::RefIsNull })
        CHECK_FALSE(foldingRowOf(operation).has_value());
}

TEST_CASE("Optimization.foldsWithReferenceSemantics")
{
    SECTION("every row agrees with the reference interpreter on every edge value")
    {
        // A differential test: each kernel against reference::apply* on the same opcode, every sample of
        // each operand's type, pairs for binary rows. Bits and trap codes must be equal.
        auto exercised = std::size_t { 0 };
        for (auto const& row: FoldingTable)
        {
            if (row.operation == Operation::CanonicalizeNan)
                continue;
            auto const& operation = intermediate::operationRow(row.operation);
            auto const types = operandTypesOf(operation);
            auto const opcode = opcodeOf(row.operation);
            REQUIRE(opcode.has_value());
            auto const result = resultTypeOf(operation, types);
            auto disagreements = std::size_t { 0 };
            auto const check = [&](std::span<uint64_t const> operands) {
                auto const folded = row.kernel(operands, result);
                auto const reference = referenceOf(*opcode, types, operands);
                if (folded == reference)
                    return;
                ++disagreements;
                UNSCOPED_INFO(intermediate::nameOf(row.operation)
                              << "(" << operands[0]
                              << (operands.size() > 1 ? ", " + std::to_string(operands[1]) : "")
                              << "): folded " << textOf(folded) << ", reference " << textOf(reference));
            };
            for (auto const lhs: samplesOf(types[0]))
            {
                if (types.size() == 1)
                {
                    check(std::array { lhs });
                    continue;
                }
                for (auto const rhs: samplesOf(types[1]))
                    check(std::array { lhs, rhs });
            }
            CHECK(disagreements == 0);
            ++exercised;
        }
        CHECK(exercised + 1 == FoldingTable.size());
    }
    SECTION("the pass folds each row's first sample into the constant of the result's type")
    {
        // Through foldConstants: the folded instruction becomes the constant of the reference's bits, or the
        // block ends with the reference's trap.
        auto passes = Passes {};
        for (auto const& row: FoldingTable)
        {
            if (row.operation == Operation::CanonicalizeNan)
                continue;
            INFO(intermediate::nameOf(row.operation));
            auto const& operation = intermediate::operationRow(row.operation);
            auto const types = operandTypesOf(operation);
            auto const result = resultTypeOf(operation, types);
            auto fixture = Fixture {};
            auto operands = std::vector<ValueId> {};
            auto bits = std::vector<uint64_t> {};
            for (auto const type: types)
            {
                bits.push_back(samplesOf(type)[3]);
                operands.push_back(fixture.constant(type, bits.back()));
            }
            auto const value = fixture.emit(row.operation, result, operands);
            fixture.builder.ret(std::array { value });
            passes.run(fixture.function, rowOf(Pass::FoldConstants));
            auto const reference = referenceOf(*opcodeOf(row.operation), types, bits);
            auto const& function = fixture.function;
            if (!reference)
            {
                REQUIRE(countOf(function, Operation::Trap) == 1);
                auto const& trap = function.instruction(listed(function, Operation::Trap)[0]);
                CHECK(function.immediates(trap.immediates)[0] == std::to_underlying(reference.error()));
                CHECK(countOf(function, Operation::Return) == 0);
                continue;
            }
            auto const& returned = function.instruction(listed(function, Operation::Return)[0]);
            auto const returnedValue = function.operands(returned.operands)[0];
            auto const constants = listed(function,
                                          std::array { Operation::I32Const,
                                                       Operation::I64Const,
                                                       Operation::F32Const,
                                                       Operation::F64Const }[std::to_underlying(result)]);
            auto const defining = std::ranges::find_if(constants, [&](uint32_t index) {
                return function.operands(function.instruction(index).results)[0] == returnedValue;
            });
            REQUIRE(defining != constants.end());
            CHECK(function.immediates(function.instruction(*defining).immediates)[0] == *reference);
            CHECK(countOf(function, row.operation) == 0);
        }
    }
    SECTION("the plan's samples, and integer traps and shifts")
    {
        struct Sample
        {
            Operation operation;
            Type type;
            uint64_t lhs;
            uint64_t rhs;
            optimization::FoldResult expected;
        };
        auto const samples = std::to_array<Sample>({
            { Operation::F32Div, Type::F32, 0, 0, uint64_t { 0x7FC0'0000 } },
            { Operation::F32Div, Type::F32, 0x8000'0000, 0, uint64_t { 0x7FC0'0000 } },
            { Operation::F64Div, Type::F64, 0, 0, uint64_t { 0x7FF8'0000'0000'0000 } },
            { Operation::F32Add, Type::F32, 0x7FA0'0001, 0x3F80'0000, uint64_t { 0x7FC0'0000 } },
            { Operation::F32Min, Type::F32, 0x8000'0000, 0, uint64_t { 0x8000'0000 } },
            { Operation::F32Max, Type::F32, 0x8000'0000, 0, uint64_t { 0 } },
            { Operation::I32DivS, Type::I32, 1, 0, std::unexpected { TrapCode::IntegerDivideByZero } },
            { Operation::I32DivS,
              Type::I32,
              0x8000'0000,
              0xFFFF'FFFF,
              std::unexpected { TrapCode::IntegerOverflow } },
            { Operation::I32RemS, Type::I32, 0x8000'0000, 0xFFFF'FFFF, uint64_t { 0 } },
            { Operation::I32RemS, Type::I32, 1, 0, std::unexpected { TrapCode::IntegerDivideByZero } },
            { Operation::I32DivU, Type::I32, 7, 0, std::unexpected { TrapCode::IntegerDivideByZero } },
            { Operation::I32RemU, Type::I32, 7, 0, std::unexpected { TrapCode::IntegerDivideByZero } },
            { Operation::I64DivS,
              Type::I64,
              0x8000'0000'0000'0000,
              0xFFFF'FFFF'FFFF'FFFF,
              std::unexpected { TrapCode::IntegerOverflow } },
            { Operation::I64RemS, Type::I64, 0x8000'0000'0000'0000, 0xFFFF'FFFF'FFFF'FFFF, uint64_t { 0 } },
            { Operation::I64DivS, Type::I64, 1, 0, std::unexpected { TrapCode::IntegerDivideByZero } },
            { Operation::I32DivS, Type::I32, 0xFFFF'FFF9, 2, uint64_t { 0xFFFF'FFFD } },
            { Operation::I32RemS, Type::I32, 0xFFFF'FFF9, 2, uint64_t { 0xFFFF'FFFF } },
            { Operation::I32Shl, Type::I32, 1, 33, uint64_t { 2 } },
            { Operation::I32ShrS, Type::I32, 0xFFFF'FFF8, 33, uint64_t { 0xFFFF'FFFC } },
            { Operation::I32ShrU, Type::I32, 0xFFFF'FFF8, 32, uint64_t { 0xFFFF'FFF8 } },
            { Operation::I32Rotl, Type::I32, 0x8000'0001, 33, uint64_t { 3 } },
            { Operation::I64Shl, Type::I64, 1, 65, uint64_t { 2 } },
            { Operation::I64ShrS, Type::I64, 0xFFFF'FFFF'FFFF'FFF8, 65, uint64_t { 0xFFFF'FFFF'FFFF'FFFC } },
            { Operation::I64Rotr, Type::I64, 1, 64, uint64_t { 1 } },
        });
        for (auto const& sample: samples)
        {
            INFO(intermediate::nameOf(sample.operation) << "(" << sample.lhs << ", " << sample.rhs << ")");
            auto const row = foldingRowOf(sample.operation);
            REQUIRE(row.has_value());
            auto const result =
                intermediate::fixedTypeOf(intermediate::operationRow(sample.operation).result);
            CHECK(row->kernel(std::array { sample.lhs, sample.rhs }, result.value_or(sample.type))
                  == sample.expected);
        }
        // Unary traps: a NaN before an out-of-range value, as the reference checks.
        auto const truncate = foldingRowOf(Operation::I32TruncF32S);
        REQUIRE(truncate.has_value());
        CHECK(truncate->kernel(std::array { uint64_t { 0x7FC0'0000 } }, Type::I32)
              == std::unexpected { TrapCode::InvalidConversionToInteger });
        CHECK(truncate->kernel(std::array { uint64_t { 0x4F00'0000 } }, Type::I32)
              == std::unexpected { TrapCode::IntegerOverflow });
        CHECK(truncate->kernel(std::array { uint64_t { 0xCF00'0000 } }, Type::I32)
              == uint64_t { 0x8000'0000 });
    }
    SECTION("canonicalizeNan folds a NaN to the canonical NaN of its type, and keeps any other value")
    {
        auto const row = foldingRowOf(Operation::CanonicalizeNan);
        REQUIRE(row.has_value());
        CHECK(row->kernel(std::array { uint64_t { 0xFFA0'0001 } }, Type::F32) == uint64_t { 0x7FC0'0000 });
        CHECK(row->kernel(std::array { uint64_t { 0xFF80'0000 } }, Type::F32) == uint64_t { 0xFF80'0000 });
        CHECK(row->kernel(std::array { uint64_t { 0xFFF0'0000'0000'0001 } }, Type::F64)
              == uint64_t { 0x7FF8'0000'0000'0000 });
        CHECK(row->kernel(std::array { uint64_t { 0x8000'0000'0000'0000 } }, Type::F64)
              == uint64_t { 0x8000'0000'0000'0000 });
        // Translated in Deterministic mode, f32.div(0, 0) and its canonicalization fold to one constant.
        auto const translated = translateOf(
            oneFunction(
                FuncType { .params = {}, .results = { isoline::binary::F32 } },
                {},
                Bytes { 0x43, 0, 0, 0, 0, 0x43, 0, 0, 0, 0, 0x95 }), // f32.const 0; f32.const 0; f32.div
            Options { .mode = ExecutionMode::Deterministic });
        auto& function = *translated->function;
        REQUIRE(countOf(function, Operation::CanonicalizeNan) == 1);
        Passes {}.run(function);
        CHECK(countOf(function, Operation::CanonicalizeNan) == 0);
        CHECK(countOf(function, Operation::F32Div) == 0);
        auto const constants = listed(function, Operation::F32Const);
        REQUIRE(constants.size() == 1);
        CHECK(function.immediates(function.instruction(constants[0]).immediates)[0] == 0x7FC0'0000);
    }
    SECTION("in a loop, i32.div_s(1, 0) folds to a trap right after the store of the polled countdown")
    {
        // (loop (br_if 0 (local.get 0)) (drop (i32.div_s (i32.const 1) (i32.const 0)))): the division runs on
        // a path a back edge's poll reaches, so the countdown it traps with is stored first; folding keeps
        // that store, which verify() checks (CountdownNotStored), right before the trap.
        auto const translated = translateOf(oneFunction(FuncType { .params = { WasmI32 }, .results = {} },
                                                        {},
                                                        code::loop(code::code({ code::localGet(0),
                                                                                code::brIf(0),
                                                                                code::i32Const(1),
                                                                                code::i32Const(0),
                                                                                Bytes { 0x6D },
                                                                                code::drop() }))));
        auto& function = *translated->function;
        Passes {}.run(function);
        REQUIRE(countOf(function, Operation::Trap) == 1);
        auto const trap = listed(function, Operation::Trap)[0];
        CHECK(function.immediates(function.instruction(trap).immediates)[0]
              == std::to_underlying(TrapCode::IntegerDivideByZero));
        auto const holder = std::ranges::find_if(
            std::views::iota(uint32_t { 0 }, function.blockCount()), [&](uint32_t block) {
                return std::ranges::contains(function.block(BlockId { block }).instructions, trap);
            });
        auto const& instructions = function.block(BlockId { *holder }).instructions;
        REQUIRE(instructions.size() >= 2);
        CHECK(function.instruction(instructions[instructions.size() - 2]).operation
              == Operation::TrapCountdown);
        CHECK(pollsAt(function, PollSite::LoopBackEdge) == 1);
    }
    SECTION("i32.div_s(1, 0) translated folds to a trap of IntegerDivideByZero")
    {
        auto const translated =
            translateOf(oneFunction(FuncType { .params = {}, .results = { WasmI32 } },
                                    {},
                                    code::code({ code::i32Const(1), code::i32Const(0), Bytes { 0x6D } })));
        auto& function = *translated->function;
        Passes {}.run(function);
        CHECK(countOf(function, Operation::I32DivS) == 0);
        CHECK(countOf(function, Operation::TrapIf) == 0);
        REQUIRE(countOf(function, Operation::Trap) == 1);
        auto const& trap = function.instruction(listed(function, Operation::Trap)[0]);
        CHECK(function.immediates(trap.immediates)[0] == std::to_underlying(TrapCode::IntegerDivideByZero));
        CHECK(countOf(function, Operation::Return) == 0);
    }
}

namespace
{

/// The values @p function returns, each the immediate of the listed i64.const that defines it (REQUIREd).
std::vector<uint64_t> returnedConstantsOf(Function const& function)
{
    auto const returns = listed(function, Operation::Return);
    REQUIRE(returns.size() == 1);
    auto const constants = listed(function, Operation::I64Const);
    auto values = std::vector<uint64_t> {};
    for (auto const value: function.operands(function.instruction(returns[0]).operands))
    {
        auto const defining = std::ranges::find_if(constants, [&](uint32_t index) {
            return function.operands(function.instruction(index).results)[0] == value;
        });
        REQUIRE(defining != constants.end());
        values.push_back(function.immediates(function.instruction(*defining).immediates)[0]);
    }
    return values;
}

} // namespace

TEST_CASE("WideArithmetic.foldsMatchNumerics")
{
    // Wide arithmetic of constant operands folds, through numerics::add128, sub128, mulWideS and mulWideU,
    // into two i64 constants: the reference's halves, for every tuple of operands drawn from the edges of an
    // i64.
    REQUIRE(isoline::compiler::moduleFeatures().has(isoline::Feature::WideArithmetic));
    constexpr auto WasmI64 = isoline::binary::I64;
    constexpr auto Edges = std::to_array<uint64_t>(
        { 0, 1, 0x7FFF'FFFF'FFFF'FFFF, 0x8000'0000'0000'0000, 0xFFFF'FFFF'FFFF'FFFF });
    /// The constants @p operands, then @p opcode.
    auto const bodyOf = [](Opcode opcode, std::span<uint64_t const> operands) {
        auto body = Bytes {};
        for (auto const operand: operands)
            body = code::code({ body, code::i64Const(static_cast<int64_t>(operand)) });
        return code::code({ body, isoline::compiler::translation::testing::opcodeBytes(opcode) });
    };
    SECTION("every tuple of edges, each instruction folded to the reference's halves")
    {
        auto passes = Passes {};
        for (auto const opcode:
             { Opcode::I64Add128, Opcode::I64Sub128, Opcode::I64MulWideS, Opcode::I64MulWideU })
        {
            auto const& info = isoline::binary::opcodeInfo(opcode);
            INFO(info.text);
            auto const arity = isoline::binary::signatureInfo(info.signature).paramKinds().size();
            auto tuples = std::size_t { 1 };
            for ([[maybe_unused]] auto const position: std::views::iota(std::size_t { 0 }, arity))
                tuples *= Edges.size();
            for (auto const tuple: std::views::iota(std::size_t { 0 }, tuples))
            {
                auto operands = std::vector<uint64_t> {};
                auto rest = tuple;
                for ([[maybe_unused]] auto const position: std::views::iota(std::size_t { 0 }, arity))
                {
                    operands.push_back(Edges[rest % Edges.size()]);
                    rest /= Edges.size();
                }
                CAPTURE(operands);
                auto const translated =
                    translateOf(oneFunction(FuncType { .params = {}, .results = { WasmI64, WasmI64 } },
                                            {},
                                            bodyOf(opcode, operands)));
                REQUIRE(translated->function.has_value());
                auto& function = *translated->function;
                passes.run(function);
                auto const expected = isoline::reference::applyWide(opcode, operands);
                CHECK(returnedConstantsOf(function) == std::vector<uint64_t> { expected[0], expected[1] });
            }
        }
    }
    SECTION("a fold's halves fold on in its block, before the branch that ends it")
    {
        // (2^64 - 1) + 1 carries: {0, 1}. i64.add of the halves reads both folds in the same block, so the
        // high half's constant must be listed before it; their sum (1) is not zero, so the else arm's 9 is
        // returned.
        auto const carry = std::array<uint64_t, 4> { 0xFFFF'FFFF'FFFF'FFFF, 0, 1, 0 };
        auto const body = code::code({ bodyOf(Opcode::I64Add128, carry),
                                       Bytes { 0x7C, 0x50 }, // i64.add; i64.eqz
                                       Bytes { 0x04, 0x7E }, // if (result i64)
                                       code::i64Const(7),    //   i64.const 7
                                       Bytes { 0x05 },       // else
                                       code::i64Const(9),    //   i64.const 9
                                       Bytes { 0x0B } });    // end
        auto const translated =
            translateOf(oneFunction(FuncType { .params = {}, .results = { WasmI64 } }, {}, body));
        REQUIRE(translated->function.has_value());
        auto& function = *translated->function;
        Passes {}.run(function);
        CHECK(returnedConstantsOf(function) == std::vector<uint64_t> { 9 });
    }
    SECTION("folds of one block list each high half before its surviving uses, and lose no instruction")
    {
        // Three folds in one block, the high half of each read by an i64.add of the parameter, which does not
        // fold, the last one's after a use of its low half: listSplits() lists each high half's constant
        // right after its fold, so every use comes after its definition, and FoldConstants' verification
        // (after the pass) holds.
        auto const carry = std::array<uint64_t, 4> { 0xFFFF'FFFF'FFFF'FFFF, 0, 1, 0 }; // {0, 1}
        auto const borrow = std::array<uint64_t, 4> { 0, 0, 1, 0 };                    // {2^64 - 1, 2^64 - 1}
        auto const product = std::array<uint64_t, 2> { 0xFFFF'FFFF'FFFF'FFFF, 2 };     // {2^64 - 2, 1}
        auto const add = Bytes { 0x7C };                                               // i64.add
        auto const body = code::code({ bodyOf(Opcode::I64Add128, carry),
                                       code::localGet(0),
                                       add,
                                       code::localSet(1),
                                       code::drop(),
                                       bodyOf(Opcode::I64Sub128, borrow),
                                       code::localGet(0),
                                       add,
                                       code::localSet(2),
                                       code::drop(),
                                       bodyOf(Opcode::I64MulWideU, product),
                                       code::localSet(3),
                                       code::localGet(0),
                                       add,
                                       code::localGet(3),
                                       code::localGet(0),
                                       add,
                                       code::localGet(1),
                                       code::localGet(2) });
        auto const translated = translateOf(
            oneFunction(FuncType { .params = { WasmI64 }, .results = { WasmI64, WasmI64, WasmI64, WasmI64 } },
                        { WasmI64, WasmI64, WasmI64 },
                        body));
        REQUIRE(translated->function.has_value());
        auto& function = *translated->function;
        auto const before = instructionsOf(function);
        Passes {}.run(function, rowOf(Pass::FoldConstants));
        for (auto const operation: { Operation::I64Add128, Operation::I64Sub128, Operation::I64MulWideU })
            CHECK(countOf(function, operation) == 0);
        CHECK(instructionsOf(function) == before + 3); // each fold's high half, a constant of its own
        // Walking each block in its order, every operand is a block parameter or defined above its use.
        auto usedBeforeDefined = std::vector<uint32_t> {};
        auto constantsAdded = std::vector<uint64_t> {};
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        {
            auto const& listing = function.block(BlockId { block });
            auto defined = std::vector<ValueId> {};
            std::ranges::copy(function.operands(listing.parameters), std::back_inserter(defined));
            for (auto const index: listing.instructions)
            {
                auto const& instruction = function.instruction(index);
                for (auto const operand: function.operands(instruction.operands))
                {
                    if (!std::ranges::contains(defined, operand))
                        usedBeforeDefined.push_back(index);
                    auto const constant = std::ranges::find_if(listing.instructions, [&](uint32_t other) {
                        auto const& definer = function.instruction(other);
                        return definer.operation == Operation::I64Const
                               && function.operands(definer.results)[0] == operand;
                    });
                    if (instruction.operation == Operation::I64Add && constant != listing.instructions.end())
                        constantsAdded.push_back(
                            function.immediates(function.instruction(*constant).immediates)[0]);
                }
                std::ranges::copy(function.operands(instruction.results), std::back_inserter(defined));
            }
        }
        CHECK(usedBeforeDefined.empty());
        // The four i64.adds, in order, each add a constant: the high halves 1 and 2^64 - 1, the product's low
        // half, then its high half.
        CHECK(constantsAdded == std::vector<uint64_t> { 1, 0xFFFF'FFFF'FFFF'FFFF, 0xFFFF'FFFF'FFFF'FFFE, 1 });
    }
}

TEST_CASE("Optimization.foldsConstantBranches")
{
    auto passes = Passes {};
    SECTION("a branch on a constant jumps to the target it takes, with that target's arguments")
    {
        for (auto const condition: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 0xFFFF'FFFF } })
        {
            INFO("condition " << condition);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const parameter = builder.addParameter(fixture.entry, Type::I32);
            auto const ifNonZero = builder.createBlock();
            auto const ifZero = builder.createBlock();
            auto const nonZeroValue = builder.addParameter(ifNonZero, Type::I32);
            auto const zeroValue = builder.addParameter(ifZero, Type::I32);
            auto const seven = fixture.constant(Type::I32, 7);
            builder.branch(fixture.constant(Type::I32, condition),
                           ifNonZero,
                           std::array { seven },
                           ifZero,
                           std::array { parameter });
            builder.switchTo(ifNonZero);
            builder.ret(std::array { nonZeroValue });
            builder.switchTo(ifZero);
            builder.ret(std::array { zeroValue });
            passes.run(fixture.function, rowOf(Pass::FoldConstants));
            auto const& function = fixture.function;
            CHECK(countOf(function, Operation::Branch) == 0);
            CHECK(function.blockCount() == 2);
            REQUIRE(countOf(function, Operation::Jump) == 1);
            auto const& jump = function.instruction(listed(function, Operation::Jump)[0]);
            REQUIRE(jump.operands.count == 1);
            auto const passed = function.operands(jump.operands)[0];
            auto const entryParameter = function.operands(function.block(BlockId { 0 }).parameters)[0];
            CHECK((passed == entryParameter) == (condition == 0));
        }
    }
    SECTION("a switch on a constant takes its case, or the fallback past the cases")
    {
        for (auto const index: { uint64_t { 0 }, uint64_t { 2 }, uint64_t { 3 }, uint64_t { 0xFFFF'FFFF } })
        {
            INFO("index " << index);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto targets = std::vector<BlockId> {};
            for ([[maybe_unused]] auto const target: std::views::iota(0, 4))
                targets.push_back(builder.createBlock());
            auto arguments = std::vector<std::array<ValueId, 1>> {};
            for (auto const target: targets)
            {
                std::ignore = builder.addParameter(target, Type::I32);
                arguments.push_back(
                    std::array { fixture.constant(Type::I32, uint64_t { std::to_underlying(target) } * 10) });
            }
            auto const cases = std::to_array<BranchTo>(
                { { targets[0], arguments[0] }, { targets[1], arguments[1] }, { targets[2], arguments[2] } });
            builder.switchOn(
                fixture.constant(Type::I32, index), cases, BranchTo { targets[3], arguments[3] });
            for (auto const target: targets)
            {
                builder.switchTo(target);
                builder.ret(fixture.function.operands(fixture.function.block(target).parameters));
            }
            passes.run(fixture.function, rowOf(Pass::FoldConstants));
            auto const& function = fixture.function;
            CHECK(countOf(function, Operation::Switch) == 0);
            CHECK(function.blockCount() == 2);
            REQUIRE(countOf(function, Operation::Jump) == 1);
            auto const& jump = function.instruction(listed(function, Operation::Jump)[0]);
            auto const taken = index < 3 ? index + 1 : 4;
            auto const passed = function.operands(jump.operands)[0];
            auto const constants = listed(function, Operation::I32Const);
            auto const& defining =
                function.instruction(*std::ranges::find_if(constants, [&](uint32_t constant) {
                    return function.operands(function.instruction(constant).results)[0] == passed;
                }));
            CHECK(function.immediates(defining.immediates)[0] == taken * 10);
        }
    }
    SECTION("a trapIf on zero goes, on another constant it ends the block with its trap")
    {
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const never = fixture.constant(Type::I32, 0);
        std::ignore =
            builder.emit(Operation::TrapIf, {}, std::array { never }, std::array { uint64_t { 3 } });
        auto const always = fixture.constant(Type::I32, 5);
        std::ignore = builder.emit(Operation::TrapIf,
                                   {},
                                   std::array { always },
                                   std::array { uint64_t { std::to_underlying(TrapCode::Unreachable) } });
        auto const after = builder.createBlock();
        builder.jump(after, {});
        builder.switchTo(after);
        builder.ret({});
        passes.run(fixture.function, rowOf(Pass::FoldConstants));
        auto const& function = fixture.function;
        CHECK(countOf(function, Operation::TrapIf) == 0);
        CHECK(function.blockCount() == 1);
        REQUIRE(countOf(function, Operation::Trap) == 1);
        auto const& trap = function.instruction(listed(function, Operation::Trap)[0]);
        CHECK(function.immediates(trap.immediates)[0] == std::to_underlying(TrapCode::Unreachable));
    }
    SECTION("translated: br_if, if and br_table on constants leave no conditional branch")
    {
        // block (br_if 0 (i32.const 1)) end; if (i32.const 0) unreachable end; block block (br_table 0 1
        // (i32.const 1))
        auto const translated = translateOf(
            oneFunction(FuncType {},
                        {},
                        code::code({ code::block(code::code({ code::i32Const(1), code::brIf(0) })),
                                     code::i32Const(0),
                                     Bytes { 0x04, 0x40 },
                                     code::unreachable(),
                                     Bytes { 0x0B },
                                     code::block(code::block(code::code(
                                         { code::i32Const(1), Bytes { 0x0E, 0x01, 0x00, 0x01 } }))) })));
        auto& function = *translated->function;
        REQUIRE(countOf(function, Operation::Branch) + countOf(function, Operation::Switch) >= 3);
        passes.run(function);
        CHECK(countOf(function, Operation::Branch) == 0);
        CHECK(countOf(function, Operation::Switch) == 0);
        CHECK(countOf(function, Operation::Trap) == 0);
        CHECK(countOf(function, Operation::Return) == 1);
    }
}

namespace
{

/// How many listed polls @p function has at @p site.
std::size_t pollsAt(Function const& function, PollSite site)
{
    auto count = std::size_t { 0 };
    for (auto const operation: { Operation::Poll, Operation::PollStored })
        for (auto const index: listed(function, operation))
            if (function.immediates(function.instruction(index).immediates)[0] == std::to_underlying(site))
                ++count;
    return count;
}

/// Whether @p function has a cycle: some block reaches itself.
bool hasCycle(Function const& function)
{
    // A depth-first walk that meets a block still on its path.
    enum class Mark : uint8_t
    {
        Unvisited,
        OnPath,
        Done,
    };
    auto marks = std::vector<Mark>(function.blockCount(), Mark::Unvisited);
    auto stack = std::vector<std::pair<BlockId, std::size_t>> { { BlockId { 0 }, 0 } };
    marks[0] = Mark::OnPath;
    while (!stack.empty())
    {
        auto& [block, next] = stack.back();
        auto const successors = function.successors(block);
        if (next == successors.size())
        {
            marks[std::to_underlying(block)] = Mark::Done;
            stack.pop_back();
            continue;
        }
        auto const successor = successors[next++];
        if (marks[std::to_underlying(successor)] == Mark::OnPath)
            return true;
        if (marks[std::to_underlying(successor)] == Mark::Unvisited)
        {
            marks[std::to_underlying(successor)] = Mark::OnPath;
            stack.emplace_back(successor, 0);
        }
    }
    return false;
}

} // namespace

TEST_CASE("Optimization.foldsConstantAlignmentChecks")
{
    // A checkAlignment of a constant index knows its effective address: aligned, it goes; misaligned, it ends
    // its block with UnalignedAtomic, before any check after it (AtomicTrapOrderTable puts alignment
    // first). Only index + offset's low bits decide, as in the emitted test, so a memory64 sum past 2^64 - 1
    // folds as it would run. A dynamic index keeps its check.
    enum class Folded : uint8_t
    {
        Kept,    ///< The check stays: its index is no constant.
        Removed, ///< The address is aligned.
        Traps,   ///< The address is misaligned: the block ends with the trap.
    };
    struct Row
    {
        std::string_view name;
        std::optional<uint64_t> index; ///< The constant index; none for a parameter.
        Type type;
        uint64_t offset;
        uint64_t span;
        Folded folded;
    };
    constexpr auto Max64 = std::numeric_limits<uint64_t>::max();
    auto const rows = std::to_array<Row>({
        { "aligned index, no offset", 0, Type::I32, 0, 4, Folded::Removed },
        { "aligned by the offset", 6, Type::I32, 2, 8, Folded::Removed },
        { "aligned index, misaligned offset", 8, Type::I32, 2, 4, Folded::Traps },
        { "misaligned index", 2, Type::I32, 0, 4, Folded::Traps },
        { "misaligned by one byte of eight", 7, Type::I32, 0, 8, Folded::Traps },
        { "a byte is always aligned", 3, Type::I32, 0, 1, Folded::Removed },
        { "memory64 sum wrapping 2^64", Max64 - 3, Type::I64, 4, 8, Folded::Removed },
        { "memory64 high index, misaligned", Max64, Type::I64, 0, 2, Folded::Traps },
        { "dynamic index", std::nullopt, Type::I32, 0, 4, Folded::Kept },
    });
    auto passes = Passes {};
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const parameter = builder.addParameter(fixture.entry, row.type);
        auto const index = row.index ? fixture.constant(row.type, *row.index) : parameter;
        std::ignore = builder.emit(Operation::CheckAlignment,
                                   {},
                                   std::array { index },
                                   std::array { uint64_t { 0 }, row.offset, row.span });
        builder.ret({});
        passes.run(fixture.function, rowOf(Pass::FoldConstants));
        auto const& function = fixture.function;
        CHECK(countOf(function, Operation::CheckAlignment) == (row.folded == Folded::Kept ? 1U : 0U));
        CHECK(countOf(function, Operation::Return) == (row.folded == Folded::Traps ? 0U : 1U));
        REQUIRE(countOf(function, Operation::Trap) == (row.folded == Folded::Traps ? 1U : 0U));
        if (row.folded == Folded::Traps)
        {
            auto const& trap = function.instruction(listed(function, Operation::Trap)[0]);
            CHECK(function.immediates(trap.immediates)[0] == std::to_underlying(TrapCode::UnalignedAtomic));
        }
    }
}

TEST_CASE("Optimization.commutesConstantsSecond")
{
    // A commutative integer operation of a constant and a value takes the constant second, where every
    // backend's immediate forms read it; a non-commutative one (sub) keeps its order, and two values stay.
    struct Row
    {
        std::string_view name;
        Operation operation;
        Type type;
        bool commutes;
    };
    for (auto const& row: std::to_array<Row>({
             { "i32.add", Operation::I32Add, Type::I32, true },
             { "i64.mul", Operation::I64Mul, Type::I64, true },
             { "i32.and", Operation::I32And, Type::I32, true },
             { "i64.eq", Operation::I64Eq, Type::I64, true },
             { "i32.sub", Operation::I32Sub, Type::I32, false },
         }))
    {
        INFO(row.name);
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const parameter = builder.addParameter(fixture.entry, row.type);
        auto const constant = fixture.constant(row.type, 256);
        auto const resultType = row.operation == Operation::I64Eq ? Type::I32 : row.type;
        auto const result =
            builder.emit(row.operation, std::array { resultType }, std::array { constant, parameter })[0];
        builder.ret(std::array { result });
        Passes {}.run(fixture.function, rowOf(Pass::FoldConstants));
        auto const& function = fixture.function;
        auto const operands =
            function.operands(function.instruction(listed(function, row.operation)[0]).operands);
        CHECK(operands[0] == (row.commutes ? parameter : constant));
        CHECK(operands[1] == (row.commutes ? constant : parameter));
    }
}

TEST_CASE("Optimization.foldsAlignmentChecksByKnownBits")
{
    // A checkAlignment of an index whose bits below the span are known 0 (intermediate::knownBitsOf()) knows
    // its effective address's low bits: the offset's. Aligned, it goes; misaligned, it always traps. An index
    // with too few known zeros keeps its check.
    enum class Folded : uint8_t
    {
        Kept,    ///< The check stays.
        Removed, ///< The address is aligned.
        Traps,   ///< The address is misaligned: the block ends with the trap.
    };
    struct Row
    {
        std::string_view name;
        Operation shift;              ///< The shift of the parameter, by shiftBy.
        uint64_t shiftBy;             ///< The shift's count.
        std::optional<uint64_t> mask; ///< The and of the shifted index with this constant, if any.
        uint64_t offset;
        uint64_t span;
        Folded folded;
    };
    auto const rows = std::to_array<Row>({
        { "(i << 2) & 252, four bytes", Operation::I32Shl, 2, 252, 0, 4, Folded::Removed },
        { "i << 3, eight bytes", Operation::I32Shl, 3, std::nullopt, 0, 8, Folded::Removed },
        { "i << 3, offset 4 of four bytes", Operation::I32Shl, 3, std::nullopt, 4, 4, Folded::Removed },
        { "i << 2, offset 2", Operation::I32Shl, 2, std::nullopt, 2, 4, Folded::Traps },
        { "i << 1, four bytes", Operation::I32Shl, 1, std::nullopt, 0, 4, Folded::Kept },
        { "i & -4, four bytes", Operation::I32Shl, 0, 0xFFFF'FFFC, 0, 4, Folded::Removed },
        { "i >> 2, four bytes", Operation::I32ShrU, 2, std::nullopt, 0, 4, Folded::Kept },
    });
    auto passes = Passes {};
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const parameter = builder.addParameter(fixture.entry, Type::I32);
        auto index = fixture.emit(
            row.shift, Type::I32, std::array { parameter, fixture.constant(Type::I32, row.shiftBy) });
        if (row.mask)
            index = fixture.emit(
                Operation::I32And, Type::I32, std::array { index, fixture.constant(Type::I32, *row.mask) });
        std::ignore = builder.emit(Operation::CheckAlignment,
                                   {},
                                   std::array { index },
                                   std::array { uint64_t { 0 }, row.offset, row.span });
        builder.ret({});
        passes.run(fixture.function, rowOf(Pass::FoldConstants));
        auto const& function = fixture.function;
        CHECK(countOf(function, Operation::CheckAlignment) == (row.folded == Folded::Kept ? 1U : 0U));
        CHECK(countOf(function, Operation::Trap) == (row.folded == Folded::Traps ? 1U : 0U));
    }
}

TEST_CASE("Optimization.pollsSurviveEveryPass")
{
    // Review Focus 4: an empty loop, a loop of dead pure code and a br_table loop keep one LoopBackEdge poll
    // per edge into their loop header (a br_table's labels share one), and the FunctionEntry pollStored,
    // after every pass; the loop stays a loop.
    struct Shape
    {
        std::string_view name;
        Bytes body;
        std::size_t backEdges;
    };
    auto const shapes = std::to_array<Shape>({
        { "(loop (br 0))", code::loop(code::br(0)), 1 },
        { "a loop of dead pure code",
          code::loop(code::code({ code::i32Const(1),
                                  code::i32Const(2),
                                  Bytes { 0x6A },
                                  code::drop(),
                                  code::localGet(0),
                                  code::brIf(0) })),
          1 },
        { "a br_table loop",
          code::loop(code::code({ code::localGet(0), Bytes { 0x0E, 0x02, 0x00, 0x00, 0x00 } })),
          1 },
    });
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        for (auto const& shape: shapes)
        {
            INFO(shape.name << (mode == ExecutionMode::Deterministic ? ", deterministic" : ""));
            auto const translated =
                translateOf(oneFunction(FuncType { .params = { WasmI32 }, .results = {} }, {}, shape.body),
                            Options { .mode = mode });
            auto& function = *translated->function;
            REQUIRE(pollsAt(function, PollSite::LoopBackEdge) == shape.backEdges);
            REQUIRE(pollsAt(function, PollSite::FunctionEntry) == 1);
            // After each pass alone, and after the whole table.
            for (auto const& row: PassTable)
            {
                INFO("after " << row.name);
                Passes {}.run(function, std::span { &row, 1 });
                CHECK(pollsAt(function, PollSite::LoopBackEdge) == shape.backEdges);
                CHECK(pollsAt(function, PollSite::FunctionEntry) == 1);
                CHECK(countOf(function, Operation::PollStored) == 1);
                CHECK(hasCycle(function));
            }
            CHECK(countOf(function, Operation::I32Add) == 0);
        }
}

TEST_CASE("Optimization.dceKeepsTrapsStoresAndContextStores")
{
    // Unused results: a division (its trapIfs), a store, a global.set, a call whose result goes unused, the
    // countdown stored before it (changed by the loop's poll: a call stores only a countdown the state
    // lacks), and a load (ReadsMemory) stay; unused pure arithmetic and an unused memory.size (ReadsContext)
    // go.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { WasmI32, WasmI32 }, .results = {} });
    builder.type(FuncType { .params = {}, .results = { WasmI32 } });
    builder.memory(isoline::binary::Limits { .min = 1, .max = 1 });
    builder.global(
        isoline::binary::GlobalType { .type = WasmI32, .mutability = isoline::binary::Mutability::Var },
        { 0x41, 0x00 });
    builder.function(0,
                     {},
                     code::code({
                         code::localGet(0),
                         code::localGet(1),
                         Bytes { 0x6D },
                         code::drop(), // i32.div_s
                         code::localGet(0),
                         code::localGet(1),
                         Bytes { 0x6A },
                         code::drop(), // i32.add
                         code::localGet(0),
                         code::localGet(1),
                         code::memoryAccess(0x36, 2, 0), // i32.store
                         code::localGet(0),
                         Bytes { 0x24, 0x00 },       // global.set 0
                         Bytes { 0x03, 0x40, 0x0B }, // loop end: its poll takes a step, so the call stores it
                         code::call(1),
                         code::drop(), // call 1
                         code::localGet(0),
                         code::memoryAccess(0x28, 2, 0),
                         code::drop(), // i32.load
                         Bytes { 0x3F, 0x00 },
                         code::drop(), // memory.size
                     }));
    builder.function(1, {}, code::i32Const(1));
    auto const translated = translateOf(builder);
    auto& function = *translated->function;
    auto const before = std::map<Operation, std::size_t> {
        { Operation::TrapIf, countOf(function, Operation::TrapIf) },
        { Operation::I32DivS, countOf(function, Operation::I32DivS) },
        { Operation::Store, countOf(function, Operation::Store) },
        { Operation::StoreGlobal, countOf(function, Operation::StoreGlobal) },
        { Operation::Call, countOf(function, Operation::Call) },
        { Operation::StoreContext, countOf(function, Operation::StoreContext) },
        { Operation::Load, countOf(function, Operation::Load) },
        { Operation::CheckMemory, countOf(function, Operation::CheckMemory) },
        { Operation::EnterFrame, countOf(function, Operation::EnterFrame) },
        { Operation::LeaveFrame, countOf(function, Operation::LeaveFrame) },
    };
    REQUIRE(countOf(function, Operation::I32Add) == 1);
    for (auto const& [operation, count]: before)
    {
        INFO(intermediate::nameOf(operation));
        REQUIRE(count >= 1);
    }
    Passes {}.run(function, rowOf(Pass::EliminateDeadCode));
    for (auto const& [operation, count]: before)
    {
        INFO(intermediate::nameOf(operation));
        CHECK(countOf(function, operation) == count);
    }
    CHECK(countOf(function, Operation::I32Add) == 0);
    // memory.size reads memory 0's bound, a context value: its shift goes, nothing else uses it.
    CHECK(countOf(function, Operation::I32WrapI64) == 0);
}

TEST_CASE("Optimization.dceRemovesValuesThatOnlyFeedThemselves")
{
    // A loop-carried parameter used only to compute its next value, and pure code around it: all go, the
    // loop's polls and control stay.
    auto fixture = Fixture {};
    auto& builder = fixture.builder;
    auto const condition = builder.addParameter(fixture.entry, Type::I32);
    auto const loop = builder.createBlock();
    auto const exit = builder.createBlock();
    auto const carried = builder.addParameter(loop, Type::I64);
    builder.jump(loop, std::array { fixture.constant(Type::I64, 0) });
    builder.switchTo(loop);
    auto const next =
        fixture.emit(Operation::I64Add, Type::I64, std::array { carried, fixture.constant(Type::I64, 1) });
    builder.branch(condition, loop, std::array { next }, exit, {});
    builder.switchTo(exit);
    builder.ret({});
    Passes {}.run(fixture.function, rowOf(Pass::EliminateDeadCode));
    auto const& function = fixture.function;
    CHECK(function.block(BlockId { 1 }).parameters.count == 0);
    CHECK(countOf(function, Operation::I64Add) == 0);
    CHECK(countOf(function, Operation::Branch) == 1);
    CHECK(function.block(BlockId { 0 }).parameters.count == 1);
}

TEST_CASE("Optimization.removesTrivialParameters")
{
    SECTION("a group of parameters passing only each other and one value collapses to it")
    {
        // h1(p) <- entry(c), h2(q); h2(q) <- h1(p), h2(q): {p, q} take only c from outside.
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const condition = builder.addParameter(fixture.entry, Type::I32);
        auto const first = builder.createBlock();
        auto const second = builder.createBlock();
        auto const exit = builder.createBlock();
        auto const p = builder.addParameter(first, Type::I32);
        auto const q = builder.addParameter(second, Type::I32);
        auto const c = fixture.constant(Type::I32, 42);
        builder.jump(first, std::array { c });
        builder.switchTo(first);
        builder.branch(condition, second, std::array { p }, exit, {});
        builder.switchTo(second);
        auto const passed = std::array { q };
        auto const back = std::to_array<BranchTo>({ { first, passed } });
        builder.switchOn(condition, back, BranchTo { second, passed });
        builder.switchTo(exit);
        builder.ret(std::array { p });
        Passes {}.run(fixture.function, rowOf(Pass::RemoveTrivialParameters));
        auto const& function = fixture.function;
        for (auto const block: std::views::iota(uint32_t { 1 }, function.blockCount()))
            CHECK(function.block(BlockId { block }).parameters.count == 0);
        auto const& returned = function.instruction(listed(function, Operation::Return)[0]);
        auto const& constant = function.instruction(listed(function, Operation::I32Const)[0]);
        CHECK(function.operands(returned.operands)[0] == function.operands(constant.results)[0]);
    }
    SECTION("a parameter passed two values stays")
    {
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const condition = builder.addParameter(fixture.entry, Type::I32);
        auto const merge = builder.createBlock();
        auto const value = builder.addParameter(merge, Type::I32);
        builder.branch(condition,
                       merge,
                       std::array { fixture.constant(Type::I32, 1) },
                       merge,
                       std::array { fixture.constant(Type::I32, 2) });
        builder.switchTo(merge);
        builder.ret(std::array { value });
        Passes {}.run(fixture.function, rowOf(Pass::RemoveTrivialParameters));
        CHECK(fixture.function.block(BlockId { 1 }).parameters.count == 1);
    }
}

TEST_CASE("Optimization.simplifiesControlFlow")
{
    auto passes = Passes {};
    SECTION("unreachable blocks go, a chain of jumps merges into one block")
    {
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const input = builder.addParameter(fixture.entry, Type::I32);
        auto const dead = builder.createBlock();
        auto chain = std::vector<BlockId> {};
        for ([[maybe_unused]] auto const link: std::views::iota(0, 4))
            chain.push_back(builder.createBlock());
        auto value = input;
        builder.jump(chain[0], {});
        for (auto const [position, link]: core::views::enumerate(chain))
        {
            builder.switchTo(link);
            value = fixture.emit(Operation::I32Add, Type::I32, std::array { value, input });
            if (position + 1 < chain.size())
                builder.jump(chain[position + 1], {});
            else
                builder.ret(std::array { value });
        }
        builder.switchTo(dead);
        builder.jump(chain[2], {});
        passes.run(fixture.function, rowOf(Pass::SimplifyControlFlow));
        CHECK(fixture.function.blockCount() == 1);
        CHECK(countOf(fixture.function, Operation::I32Add) == 4);
        CHECK(countOf(fixture.function, Operation::Jump) == 0);
    }
    SECTION("edges into forwarding blocks go where they forward, with the arguments they would pass")
    {
        // A switch whose targets all forward through f1(a, b) -> f2(b) -> exit(b); exit returns its
        // parameter.
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const input = builder.addParameter(fixture.entry, Type::I32);
        auto const forwardFirst = builder.createBlock();
        auto const forwardSecond = builder.createBlock();
        auto const exit = builder.createBlock();
        std::ignore = builder.addParameter(forwardFirst, Type::I32);
        auto const b = builder.addParameter(forwardFirst, Type::I32);
        auto const relayed = builder.addParameter(forwardSecond, Type::I32);
        auto const result = builder.addParameter(exit, Type::I32);
        auto const one = fixture.constant(Type::I32, 1);
        auto const two = fixture.constant(Type::I32, 2);
        auto const firstCase = std::array { one, two };
        auto const secondCase = std::array { two, input };
        auto const fallback = std::array { input, one };
        auto const cases =
            std::to_array<BranchTo>({ { forwardFirst, firstCase }, { forwardFirst, secondCase } });
        builder.switchOn(input, cases, BranchTo { forwardFirst, fallback });
        builder.switchTo(forwardFirst);
        builder.jump(forwardSecond, std::array { b });
        builder.switchTo(forwardSecond);
        builder.jump(exit, std::array { relayed });
        builder.switchTo(exit);
        builder.ret(std::array { result });
        passes.run(fixture.function, rowOf(Pass::SimplifyControlFlow));
        auto const& function = fixture.function;
        CHECK(function.blockCount() == 2);
        REQUIRE(countOf(function, Operation::Switch) == 1);
        auto const& switched = function.instruction(listed(function, Operation::Switch)[0]);
        auto const targets = function.targets(switched);
        REQUIRE(targets.size() == 3);
        // Fallback first: it passed (input, one), so b = one; then (one, two) and (two, input). The function
        // is compacted, so the values are told by what defines them.
        auto const expected = std::to_array<std::string_view>({ "1", "2", "input" });
        auto const entryParameter = function.operands(function.block(BlockId { 0 }).parameters)[0];
        auto const constants = listed(function, Operation::I32Const);
        auto const nameOf = [&](ValueId value) -> std::string {
            if (value == entryParameter)
                return "input";
            for (auto const index: constants)
                if (function.operands(function.instruction(index).results)[0] == value)
                    return std::to_string(function.immediates(function.instruction(index).immediates)[0]);
            return "?";
        };
        for (auto const [position, target]: core::views::enumerate(targets))
        {
            CHECK(target.block == BlockId { 1 });
            REQUIRE(target.arguments.count == 1);
            CHECK(nameOf(function.operands(target.arguments)[0]) == expected[position]);
        }
    }
    SECTION("a block holding a poll is not threaded, nor a block whose parameter another block uses")
    {
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const input = builder.addParameter(fixture.entry, Type::I32);
        auto const polling = builder.createBlock();
        auto const relaying = builder.createBlock();
        auto const user = builder.createBlock();
        auto const exit = builder.createBlock();
        auto const countdown = builder.addParameter(polling, Type::I64);
        auto const shared = builder.addParameter(relaying, Type::I32);
        builder.branch(
            input, polling, std::array { fixture.constant(Type::I64, 9) }, relaying, std::array { input });
        builder.switchTo(polling);
        auto const flag = fixture.emit(Operation::InterruptFlagAddress, Type::Pointer, {});
        std::ignore = builder.emit(Operation::Poll,
                                   std::array { Type::I64 },
                                   std::array { countdown, flag },
                                   std::array { uint64_t { std::to_underlying(PollSite::LoopBackEdge) } });
        builder.jump(exit, {});
        builder.switchTo(relaying);
        builder.jump(user, {});
        builder.switchTo(user);
        builder.ret(std::array { shared });
        builder.switchTo(exit);
        builder.ret(std::array { input });
        passes.run(fixture.function, rowOf(Pass::SimplifyControlFlow));
        auto const& function = fixture.function;
        CHECK(countOf(function, Operation::Poll) == 1);
        // The branch still goes to the polling block and to the block whose parameter `user` reads (merged
        // with user, its only successor).
        REQUIRE(countOf(function, Operation::Branch) == 1);
        auto const targets = function.targets(function.instruction(listed(function, Operation::Branch)[0]));
        for (auto const& target: targets)
            CHECK(function.block(target.block).parameters.count == 1);
    }
    SECTION("a block that would pass more values than it takes is not threaded")
    {
        // widen(v): jump exit(v, v): threading an edge into it would grow the edge, so the branch keeps going
        // to it; the jump chain after it still merges.
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const input = builder.addParameter(fixture.entry, Type::I32);
        auto const widen = builder.createBlock();
        auto const other = builder.createBlock();
        auto const exit = builder.createBlock();
        auto const value = builder.addParameter(widen, Type::I32);
        auto const first = builder.addParameter(exit, Type::I32);
        std::ignore = builder.addParameter(exit, Type::I32);
        builder.branch(input, widen, std::array { input }, other, {});
        builder.switchTo(widen);
        builder.jump(exit, std::array { value, value });
        builder.switchTo(other);
        builder.jump(exit, std::array { input, input });
        builder.switchTo(exit);
        builder.ret(std::array { first });
        passes.run(fixture.function, rowOf(Pass::SimplifyControlFlow));
        auto const& function = fixture.function;
        auto const targets = function.targets(function.instruction(listed(function, Operation::Branch)[0]));
        REQUIRE(targets.size() == 2);
        CHECK(function.block(targets[0].block).parameters.count == 1);
        CHECK(targets[0].arguments.count == 1);
    }
}

namespace
{

/// Where the values of a function come from, told apart by that rather than by their IDs, which passes and
/// compaction renumber: a constant's bits (a foldable operation on constants, evaluated through FoldingTable,
/// counts as its result), a parameter of the entry by position, a block parameter that every edge passes one
/// origin (itself aside) as that origin, and anything else as its operation over its operands' origins.
class Origins
{
  public:
    explicit Origins(Function const& function):
        _function { function },
        _definitions { optimization::definitionsOf(function, _memory) },
        _places { optimization::parameterPlacesOf(function, _memory) },
        _incoming { optimization::incomingEdgesOf(function, _memory) }
    {
    }

    /// The origin of @p value.
    std::string of(ValueId value)
    {
        auto const key = std::to_underlying(value);
        if (auto const known = _known.find(key); known != _known.end())
            return known->second;
        if (!_visiting.insert(key).second)
            return {}; // a parameter passed itself around a loop
        auto origin = compute(value);
        _visiting.erase(key);
        _known.emplace(key, origin);
        return origin;
    }

  private:
    std::string compute(ValueId value)
    {
        auto const definition = _definitions[std::to_underlying(value)];
        if (definition != isoline::compiler::intermediate::Unnumbered)
        {
            auto const& instruction = _function.instruction(definition);
            if (auto const bits = optimization::constantOf(_function, _definitions, value))
                return "c" + std::to_string(*bits);
            auto operands = std::vector<std::string> {};
            auto bits = std::vector<uint64_t> {};
            for (auto const operand: _function.operands(instruction.operands))
            {
                operands.push_back(of(operand));
                if (operands.back().starts_with('c'))
                    bits.push_back(std::stoull(operands.back().substr(1)));
            }
            if (auto const row = foldingRowOf(instruction.operation); row && bits.size() == operands.size())
                if (auto const folded = row->kernel(bits, instruction.type))
                    return "c" + std::to_string(*folded);
            auto text = std::string { intermediate::nameOf(instruction.operation) } + "(";
            for (auto const& operand: operands)
                text += operand + ",";
            return text + ")";
        }
        auto const block = _places.block[std::to_underlying(value)];
        auto const position = _places.position[std::to_underlying(value)];
        if (block == 0)
            return "p" + std::to_string(position);
        auto passed = std::set<std::string> {};
        for (auto const& edge: _incoming.into(BlockId { block }))
        {
            auto const argument = _function.operands(isoline::compiler::intermediate::OperandRange {
                .begin = edge.arguments + position, .count = 1 })[0];
            if (auto origin = of(argument); !origin.empty())
                passed.insert(std::move(origin));
        }
        if (passed.size() == 1)
            return *passed.begin();
        auto text = std::string { "merge(" };
        for (auto const& origin: passed)
            text += origin + ",";
        return text + ")";
    }

    std::pmr::unsynchronized_pool_resource _memory {};
    Function const& _function;
    std::pmr::vector<uint32_t> _definitions;
    optimization::ParameterPlaces _places;
    optimization::IncomingEdges _incoming;
    std::map<uint32_t, std::string> _known {};
    std::set<uint32_t> _visiting {};
};

} // namespace

namespace
{

/// The guards and accesses of a function, in block order: each operation, its immediates, and for a guard the
/// origins of its operands (Origins).
using GuardSignature = std::vector<std::tuple<Operation, std::vector<uint64_t>, std::vector<std::string>>>;

/// Whether folding ran before EliminateBoundsChecks: until it does, an index computed from constants is no
/// constant, and rule (a) proves nothing.
enum class IndexFolded : uint8_t
{
    No,  ///< The pass ran alone.
    Yes, ///< FoldConstants ran first.
};

/// What EliminateBoundsChecks does to passesKeepEveryGuard's memory function, as its signature shows it: of
/// the three checks in block order (the first, the second after a call, the narrow third), each whose
/// constant index ends within @p minimums' first, once @p folded, becomes inBoundsAddress of its base; else
/// the third, which the second dominates with nothing between, shares the second's address and goes, unless
/// the second's static end passes 2^64 (translation never emits that check, and the pass takes no proof from
/// it). Counts each.
void eliminateExpectedChecks(GuardSignature& signature,
                             PassStatistics& counts,
                             Type indexType,
                             uint64_t bits,
                             std::span<uint64_t const> minimums,
                             IndexFolded folded)
{
    auto position = std::size_t { 0 };
    auto checks = 0;
    auto secondKept = false;
    while (position < signature.size())
    {
        auto& [operation, immediates, operands] = signature[position];
        if (operation != Operation::CheckMemory)
        {
            ++position;
            continue;
        }
        auto const ordinal = checks++;
        auto const effective =
            minimums.empty() || folded == IndexFolded::No
                ? std::nullopt
                : intermediate::guardMemoryAccess(indexType, bits, immediates[1], immediates[2], minimums[0]);
        if (effective)
        {
            operation = Operation::InBoundsAddress;
            immediates = { 0, *effective, immediates[2] };
            operands = { operands[1] };
            counts.add(PassStatistic::ChecksProvedByMinimum);
        }
        else if (ordinal == 1)
            secondKept =
                !intermediate::staticEndOverflows(immediates[1], immediates[2]); // proves nothing else
        else if (ordinal == 2 && secondKept)
        {
            signature.erase(signature.begin() + static_cast<std::ptrdiff_t>(position));
            counts.add(PassStatistic::ChecksSharingDominatingAddress);
            continue;
        }
        ++position;
    }
}

} // namespace

TEST_CASE("Optimization.passesKeepEveryGuard")
{
    // The guards' lowering contract (intermediate/Guards.hpp) on every edge row: each pass, then the whole
    // table, keeps every checkMemory, checkTable, loadTableRow and checkFunctionReference with its
    // immediates, and its access, and the function verifies (the guard still covers the access). A constant
    // index is foldable around them; a call between two equal checks must keep both. EliminateBoundsChecks
    // alone may change a checkMemory, and exactly as Guards.hpp's rules allow, each counted: the narrower
    // check a wider one dominates with no call between shares its address, and, given the memory's minimum, a
    // check whose constant index ends within it becomes inBoundsAddress. Every other pass keeps them all, and
    // counts nothing.
    using isoline::compiler::intermediate::testing::DispatchGuardEdges;
    using isoline::compiler::intermediate::testing::MemoryGuardEdges;
    using isoline::compiler::intermediate::testing::TableGuardEdges;
    auto const guards = std::to_array({ Operation::CheckMemory,
                                        Operation::GuardAddress,
                                        Operation::InBoundsAddress,
                                        Operation::CheckTable,
                                        Operation::LoadTableRow,
                                        Operation::CheckFunctionReference });
    auto const accesses = std::to_array(
        { Operation::Load, Operation::Store, Operation::LoadTableElement, Operation::LoadDispatchType });
    /// The guards and accesses of @p function with their immediates, the guards with the origins of their
    /// index, base and bound (Origins), in block order.
    auto const signatureOf = [&](Function const& function) {
        auto origins = Origins { function };
        auto found = GuardSignature {};
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const index: function.block(BlockId { block }).instructions)
            {
                auto const& instruction = function.instruction(index);
                auto const isGuard = std::ranges::contains(guards, instruction.operation);
                if (!isGuard && !std::ranges::contains(accesses, instruction.operation))
                    continue;
                auto const immediates = function.immediates(instruction.immediates);
                auto operands = std::vector<std::string> {};
                if (isGuard)
                    for (auto const operand: function.operands(instruction.operands))
                        operands.push_back(origins.of(operand));
                found.emplace_back(instruction.operation,
                                   std::vector<uint64_t>(immediates.begin(), immediates.end()),
                                   std::move(operands));
            }
        return found;
    };
    using Signature = GuardSignature;
    /// What EliminateBoundsChecks does to a signature: the signature it leaves, and what it counts.
    using Elimination = std::function<void(Signature&, PassStatistics&, IndexFolded)>;
    auto const checkEveryPass =
        [&](
            std::function<void(Fixture&)> const& build,
            std::span<uint64_t const> minimums = {},
            Elimination const& eliminated = [](Signature&, PassStatistics&, IndexFolded) {}) {
            auto const checkRun = [&](std::span<PassRow const> rows) {
                auto fixture = Fixture {};
                build(fixture);
                REQUIRE(verify(fixture.function).has_value());
                auto expected = signatureOf(fixture.function);
                auto expectedCounts = PassStatistics {};
                if (std::ranges::contains(rows, Pass::EliminateBoundsChecks, &PassRow::pass))
                    eliminated(expected,
                               expectedCounts,
                               std::ranges::contains(rows, Pass::FoldConstants, &PassRow::pass)
                                   ? IndexFolded::Yes
                                   : IndexFolded::No);
                auto const counted = Passes {}.run(fixture.function, rows, minimums);
                CHECK(signatureOf(fixture.function) == expected);
                // What the checks' passes count; a loop's constants leaving it are no guard's business.
                for (auto const& statistic: PassStatisticTable)
                {
                    if (statistic.statistic == PassStatistic::LoopConstantsHoisted)
                        continue;
                    INFO(statistic.name);
                    CHECK(counted.count(statistic.statistic) == expectedCounts.count(statistic.statistic));
                }
            };
            for (auto const& row: PassTable)
            {
                INFO("pass " << row.name);
                checkRun(std::span { &row, 1 });
            }
            checkRun(PassTable);
        };
    auto const constantIndex = [](Fixture& fixture, Type type, uint64_t bits) {
        // An index computed from constants, which folding turns into one.
        auto const half = fixture.constant(type, bits ^ 0x5A);
        return fixture.emit(type == Type::I32 ? Operation::I32Xor : Operation::I64Xor,
                            type,
                            std::array { half, fixture.constant(type, 0x5A) });
    };
    for (auto const& edge: MemoryGuardEdges)
    {
        INFO("memory edge index " << edge.index << " offset " << edge.offset << " size " << edge.size);
        auto const bits = edge.indexType == Type::I32 ? edge.index & 0xFFFF'FFFF : edge.index;
        auto const minimum = std::array { edge.bound };
        // The checks in block order: the first, the second (after the call), the narrow third. Given the
        // minimum, each whose constant index ends within it becomes inBoundsAddress of its base; else the
        // narrow third, which the second dominates with nothing between, shares the second's address.
        auto const eliminated = [&](std::span<uint64_t const> minimums) {
            return [&, minimums](GuardSignature& signature, PassStatistics& counts, IndexFolded folded) {
                eliminateExpectedChecks(signature, counts, edge.indexType, bits, minimums, folded);
            };
        };
        auto const build = [&](Fixture& fixture) {
            // The base and the bound reach the checks through a merge and a loop header, as context values
            // do: entry(base, bound, c) -> left | right -> merge(b, d) -> header(b, d) ... -> header | done.
            auto& builder = fixture.builder;
            auto const entryBase = builder.emit(
                Operation::LoadContext,
                std::array { Type::Pointer },
                {},
                std::array<uint64_t, 2> {
                    std::to_underlying(isoline::compiler::intermediate::ContextValue::Memory0Base),
                    std::to_underlying(Type::Pointer) })[0];
            auto const entryBound = builder.addParameter(fixture.entry, Type::I64);
            auto const condition = builder.addParameter(fixture.entry, Type::I32);
            auto const left = builder.createBlock();
            auto const right = builder.createBlock();
            auto const merge = builder.createBlock();
            auto const header = builder.createBlock();
            auto const mergedBase = builder.addParameter(merge, Type::Pointer);
            auto const mergedBound = builder.addParameter(merge, Type::I64);
            auto const base = builder.addParameter(header, Type::Pointer);
            auto const bound = builder.addParameter(header, Type::I64);
            auto const entryValues = std::array { entryBase, entryBound };
            auto const mergedValues = std::array { mergedBase, mergedBound };
            auto const headerValues = std::array { base, bound };
            builder.branch(condition, left, {}, right, {});
            for (auto const side: { left, right })
            {
                builder.switchTo(side);
                builder.jump(merge, entryValues);
            }
            builder.switchTo(merge);
            builder.jump(header, mergedValues);
            builder.switchTo(header);
            auto const index = constantIndex(fixture, edge.indexType, bits);
            auto const checkOf = [&](uint64_t size) {
                return builder.emit(Operation::CheckMemory,
                                    std::array { Type::Pointer },
                                    std::array { index, base, bound },
                                    std::array<uint64_t, 3> { 0, edge.offset, size })[0];
            };
            auto const loadType = edge.size == 8 ? Type::I64 : Type::I32;
            auto const first = checkOf(edge.size);
            auto const loaded =
                builder.emit(Operation::Load,
                             std::array { loadType },
                             std::array { first },
                             std::array<uint64_t, 4> { 0, edge.size, 0, std::to_underlying(loadType) })[0];
            std::ignore = loaded;
            // A call (a stub that may grow the memory) between two equal checks: both stay.
            std::ignore = builder.emit(Operation::CallStub, {}, {}, std::array { uint64_t { 0 } });
            std::ignore = builder.emit(
                Operation::LoadContext,
                std::array { Type::I64 },
                {},
                std::array<uint64_t, 2> {
                    std::to_underlying(isoline::compiler::intermediate::ContextValue::StepCountdown),
                    std::to_underlying(Type::I64) });
            auto const second = checkOf(edge.size);
            std::ignore = builder.emit(Operation::Store,
                                       {},
                                       std::array { second, loaded },
                                       std::array<uint64_t, 2> { 0, edge.size });
            // A narrower check of the same index on a branch folding takes: the wider one dominates it, with
            // no call between, so EliminateBoundsChecks lets it share the wider one's address.
            auto const narrow = builder.createBlock();
            auto const exit = builder.createBlock();
            builder.branch(fixture.constant(Type::I32, 1), narrow, {}, exit, {});
            builder.switchTo(narrow);
            auto const third = checkOf(1);
            std::ignore = builder.emit(Operation::Load,
                                       std::array { Type::I32 },
                                       std::array { third },
                                       std::array<uint64_t, 4> { 0, 1, 0, std::to_underlying(Type::I32) });
            builder.jump(exit, {});
            builder.switchTo(exit);
            auto const done = builder.createBlock();
            builder.branch(condition, header, headerValues, done, {});
            builder.switchTo(done);
            builder.ret({});
        };
        checkEveryPass(build, {}, eliminated({}));
        checkEveryPass(build, minimum, eliminated(minimum));
    }
    for (auto const& edge: TableGuardEdges)
    {
        INFO("table edge index " << edge.index << " size " << edge.size);
        checkEveryPass([&](Fixture& fixture) {
            auto const bits = edge.indexType == Type::I32 ? edge.index & 0xFFFF'FFFF : edge.index;
            auto const index = constantIndex(fixture, edge.indexType, bits);
            auto const element = fixture.builder.emit(
                Operation::CheckTable,
                std::array { Type::Pointer },
                std::array { index },
                std::array<uint64_t, 2> { 0, std::to_underlying(TrapCode::OutOfBoundsTableAccess) })[0];
            std::ignore = fixture.builder.emit(Operation::LoadTableElement,
                                               std::array { Type::Ref },
                                               std::array { element },
                                               std::array<uint64_t, 3> { 0, 0, 8 });
            // call_indirect's row of the same slot, and its type.
            auto const row = fixture.builder.emit(
                Operation::LoadTableRow,
                std::array { Type::Pointer },
                std::array { element, index },
                std::array<uint64_t, 3> { 0, 8, std::to_underlying(TrapCode::UninitializedElement) })[0];
            std::ignore = fixture.builder.emit(
                Operation::LoadDispatchType, std::array { Type::I32 }, std::array { row });
            fixture.builder.ret({});
        });
    }
    for (auto const& edge: DispatchGuardEdges)
        for (auto const nullness: { isoline::compiler::intermediate::Nullness::MaybeNull,
                                    isoline::compiler::intermediate::Nullness::NonNull })
        {
            INFO("dispatch edge reference " << edge.reference << " capacity " << edge.capacity << " nullness "
                                            << static_cast<int>(nullness));
            checkEveryPass([&](Fixture& fixture) {
                auto const reference = fixture.builder.addParameter(fixture.entry, Type::Ref);
                auto const row = fixture.builder.emit(
                    Operation::CheckFunctionReference,
                    std::array { Type::Pointer },
                    std::array { reference },
                    std::array { uint64_t { std::to_underlying(TrapCode::NullFunctionReference) },
                                 uint64_t { std::to_underlying(nullness) } })[0];
                std::ignore = fixture.builder.emit(
                    Operation::LoadDispatchType, std::array { Type::I32 }, std::array { row });
                fixture.builder.ret({});
            });
        }
}

TEST_CASE("Optimization.everyCompiledOpcodeSurvivesThePasses")
{
    // Every instruction the compiler compiles, on constant operands where it takes any (so folding has work:
    // zero divisors trap, branches on constants are taken), in both modes: every pass leaves the function
    // well-formed (verified after each), and every reachable poll stays.
    // Each also inside a loop, after a br_if back to it, where every trap site needs the polled countdown
    // stored (intermediate::verify(): translateOf() checks it before the passes, runPasses() after each).
    using isoline::compiler::translation::testing::Placement;
    auto samples = 0;
    for (auto const placement: { Placement::Body, Placement::InLoop })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
            for (auto const& sample: isoline::compiler::translation::testing::everyCompiledOpcode(placement))
            {
                INFO(sample.info->text << (mode == ExecutionMode::Deterministic ? ", deterministic" : "")
                                       << (placement == Placement::InLoop ? ", in a loop" : ""));
                auto const translated = translateOf(sample.module, Options { .mode = mode });
                REQUIRE(translated->function.has_value());
                auto& function = *translated->function;
                auto const entryPolls = pollsAt(function, PollSite::FunctionEntry);
                Passes {}.run(function);
                CHECK(pollsAt(function, PollSite::FunctionEntry) == entryPolls);
                CHECK(countOf(function, Operation::EnterFrame) == 1);
                ++samples;
            }
    CHECK(samples == 4 * (282 + 236 + 20)); // SIMD's and relaxed SIMD's, staged on arm64 (P5b Tasks 25, 26)
}

TEST_CASE("Optimization.verifiesAfterEveryPass")
{
    // A pass row that leaves a block without its terminator, followed by a healthy one. After each pass, the
    // run is refused naming the broken row; verified only at the end, it is refused naming the end. Either
    // way an error, never an abort, and the function is not compacted.
    auto const breakTerminator = [](Function& function, PassContext&) -> PassOutcome {
        function.remove(*function.terminator(BlockId { 0 }));
        return {};
    };
    auto const rows = std::to_array<PassRow>({
        { .pass = Pass::FoldConstants, .name = "broken", .run = breakTerminator },
        PassTable[0],
    });
    struct Row
    {
        Verification verification;
        std::string_view pass;
    };
    for (auto const& row:
         std::to_array<Row>({ { .verification = Verification::AfterEachPass, .pass = "broken" },
                              { .verification = Verification::AtEnd, .pass = "end" } }))
    {
        INFO(row.pass);
        auto fixture = Fixture {};
        fixture.builder.ret({});
        auto passes = Passes {};
        passes.config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
        auto context = passes.contextFor(fixture.memory, row.verification);
        context.codeIndex = 5;
        auto const ran = runPasses(fixture.function, context, rows);
        REQUIRE_FALSE(ran.has_value());
        CHECK(ran.error()
              == isoline::compiler::CompileError {
                  .code = CompileErrorCode::InternalVerificationFailed,
                  .function = 5,
                  .pass = row.pass,
                  .rule = isoline::compiler::intermediate::VerifierErrorCode::MissingTerminator });
    }
    // Every row of the table keeps a well-formed function well-formed (verified after each).
    auto healthy = Fixture {};
    healthy.builder.ret({});
    Passes {}.run(healthy.function);
}

TEST_CASE("Optimization.cancellationStopsThePasses")
{
    auto passes = Passes {};
    passes.cancellation.cancel();
    auto fixture = Fixture {};
    fixture.builder.ret({});
    auto context = passes.contextFor(fixture.memory);
    auto const ran = runPasses(fixture.function, context);
    REQUIRE_FALSE(ran.has_value());
    CHECK(ran.error().code == CompileErrorCode::Cancelled);
    CHECK(ran.error().function == 0U);
}

TEST_CASE("Optimization.cancellationStopsTheVerificationAndTheCompaction")
{
    // No pass to poll between: a cancelled compile is still stopped in the verification after the passes (in
    // a debug build after each pass, in a release one once at the end) or in the compaction, which each ask
    // every 65'536 instructions, and the run fails Cancelled.
    for (auto const verification: { Verification::AtEnd, Verification::AfterEachPass })
    {
        auto passes = Passes {};
        passes.cancellation.cancel();
        auto fixture = Fixture {};
        auto last = fixture.constant(Type::I32, 0);
        for (auto const index: std::views::iota(uint64_t { 1 }, uint64_t { 70'000 }))
            last = fixture.constant(Type::I32, index);
        fixture.builder.ret(std::array { last });
        auto context = passes.contextFor(fixture.memory, verification);
        auto const ran = runPasses(fixture.function, context, std::span<PassRow const> {});
        REQUIRE_FALSE(ran.has_value());
        CHECK(ran.error().code == CompileErrorCode::Cancelled);
    }
}

namespace
{

/// A function of @p depth nested loops, each header passing its parameter on and taking it back from its
/// latch: every parameter is trivial, and the chain of them is @p depth long.
void nestedLoops(Fixture& fixture, uint32_t depth)
{
    auto& builder = fixture.builder;
    auto const condition = builder.addParameter(fixture.entry, Type::I32);
    auto headers = std::vector<BlockId> {};
    auto latches = std::vector<BlockId> {};
    auto parameters = std::vector<ValueId> {};
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, depth))
    {
        headers.push_back(builder.createBlock());
        parameters.push_back(builder.addParameter(headers.back(), Type::I32));
    }
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, depth))
        latches.push_back(builder.createBlock());
    auto const exit = builder.createBlock();
    builder.jump(headers[0], std::array { fixture.constant(Type::I32, 5) });
    for (auto const level: std::views::iota(uint32_t { 0 }, depth))
    {
        builder.switchTo(headers[level]);
        if (level + 1 < depth)
            builder.jump(headers[level + 1], std::array { parameters[level] });
        else
            builder.jump(latches[level], {});
    }
    for (auto const level: std::views::iota(uint32_t { 0 }, depth))
    {
        builder.switchTo(latches[level]);
        builder.branch(condition,
                       headers[level],
                       std::array { parameters[level] },
                       level == 0 ? exit : latches[level - 1],
                       {});
    }
    builder.switchTo(exit);
    builder.ret(std::array { parameters[0] });
}

/// A straight line of @p length i32.add, each of the last and a constant: all fold, then all are dead but
/// the last, which is returned.
void constantChain(Fixture& fixture, uint32_t length)
{
    auto value = fixture.constant(Type::I32, 1);
    auto const one = fixture.constant(Type::I32, 1);
    for ([[maybe_unused]] auto const step: std::views::iota(uint32_t { 0 }, length))
        value = fixture.emit(Operation::I32Add, Type::I32, std::array { value, one });
    fixture.builder.ret(std::array { value });
}

/// A straight line of @p length i32.add of a parameter, of which only the last is used: none folds, all but
/// the last are kept (each is the next one's operand).
void parameterChain(Fixture& fixture, uint32_t length)
{
    auto const input = fixture.builder.addParameter(fixture.entry, Type::I32);
    auto value = input;
    for ([[maybe_unused]] auto const step: std::views::iota(uint32_t { 0 }, length))
        value = fixture.emit(Operation::I32Add, Type::I32, std::array { value, input });
    fixture.builder.ret(std::array { value });
}

/// A switch of @p width cases into a chain of @p width forwarding blocks, then a chain of @p width blocks
/// that each add and jump on: threading redirects every case, merging folds the chain into one block.
void forwardingAndChains(Fixture& fixture, uint32_t width)
{
    auto& builder = fixture.builder;
    auto const input = builder.addParameter(fixture.entry, Type::I32);
    auto forwards = std::vector<BlockId> {};
    auto links = std::vector<BlockId> {};
    for ([[maybe_unused]] auto const position: std::views::iota(uint32_t { 0 }, width))
        forwards.push_back(builder.createBlock());
    for ([[maybe_unused]] auto const position: std::views::iota(uint32_t { 0 }, width))
        links.push_back(builder.createBlock());
    auto const forwarded = builder.addParameter(forwards[0], Type::I32);
    auto cases = std::vector<BranchTo> {};
    auto const arguments = std::array { input };
    for ([[maybe_unused]] auto const position: std::views::iota(uint32_t { 0 }, width))
        cases.push_back(BranchTo { forwards[0], arguments });
    builder.switchOn(input, cases, BranchTo { forwards[0], arguments });
    auto carried = forwarded;
    for (auto const position: std::views::iota(uint32_t { 0 }, width))
    {
        builder.switchTo(forwards[position]);
        if (position + 1 < width)
        {
            auto const next = builder.addParameter(forwards[position + 1], Type::I32);
            builder.jump(forwards[position + 1], std::array { carried });
            carried = next;
        }
        else
            builder.jump(links[0], {});
    }
    auto value = carried;
    for (auto const position: std::views::iota(uint32_t { 0 }, width))
    {
        builder.switchTo(links[position]);
        value = fixture.emit(Operation::I32Add, Type::I32, std::array { value, input });
        if (position + 1 < width)
            builder.jump(links[position + 1], {});
        else
            builder.ret(std::array { value });
    }
}

/// A loop whose header takes @p width parameters, each passed back as it is and never used, and a chain of
/// @p width unused adds in its body: all dead.
void deadLoop(Fixture& fixture, uint32_t width)
{
    auto& builder = fixture.builder;
    auto const condition = builder.addParameter(fixture.entry, Type::I32);
    auto const header = builder.createBlock();
    auto const exit = builder.createBlock();
    auto initial = std::vector<ValueId> {};
    auto parameters = std::vector<ValueId> {};
    for (auto const position: std::views::iota(uint32_t { 0 }, width))
    {
        initial.push_back(fixture.constant(Type::I32, position));
        parameters.push_back(builder.addParameter(header, Type::I32));
    }
    builder.jump(header, initial);
    builder.switchTo(header);
    auto value = parameters[0];
    for (auto const parameter: parameters)
        value = fixture.emit(Operation::I32Add, Type::I32, std::array { value, parameter });
    builder.branch(condition, header, parameters, exit, {});
    builder.switchTo(exit);
    builder.ret({});
}

/// One loop header of a parameter that @p width + 1 edges pass back as it is, from a switch: a parameter as
/// wide as Tarjan's walk and the group's decision get.
void wideLoopHeader(Fixture& fixture, uint32_t width)
{
    auto& builder = fixture.builder;
    auto const input = builder.addParameter(fixture.entry, Type::I32);
    auto const header = builder.createBlock();
    auto const exit = builder.createBlock();
    auto const carried = builder.addParameter(header, Type::I32);
    builder.jump(header, std::array { fixture.constant(Type::I32, 3) });
    builder.switchTo(header);
    auto const passed = std::array { carried };
    auto cases = std::vector<BranchTo>(width, BranchTo { header, passed });
    builder.switchOn(input, cases, BranchTo { exit, {} });
    builder.switchTo(exit);
    builder.ret(std::array { carried });
}

/// A shape a pass is timed on.
struct TimedShape
{
    std::string_view name;                         ///< What it is.
    std::vector<PassRow> rows;                     ///< The passes timed on it.
    std::function<void(Fixture&, uint32_t)> build; ///< Builds it at a size.
};

/// The shapes that would make each pass quadratic if it were, and the whole table on the deepest one.
std::vector<TimedShape> timedShapes()
{
    auto const alone = [](Pass pass) {
        auto const row = rowOf(pass);
        return std::vector<PassRow>(row.begin(), row.end());
    };
    return {
        { "nested loops of trivial parameters", alone(Pass::RemoveTrivialParameters), nestedLoops },
        { "a loop header passed back by a wide switch",
          alone(Pass::RemoveTrivialParameters),
          wideLoopHeader },
        { "a chain of constant adds", alone(Pass::FoldConstants), constantChain },
        { "forwarding blocks and jump chains", alone(Pass::SimplifyControlFlow), forwardingAndChains },
        { "a loop of dead parameters and adds", alone(Pass::EliminateDeadCode), deadLoop },
        { "nested loops through every pass",
          std::vector<PassRow>(PassTable.begin(), PassTable.end()),
          nestedLoops },
    };
}

/// What every timed run allocates from: one buffer, its pages touched once, which each run allocates from
/// again from its start and gives nothing back. Over the heap, a run of 40'000 sometimes paid for the pages
/// glibc had given back to the system after the run before (its trim and mmap thresholds adapt as a process
/// frees), and a linear pass measured a ratio of 3.15 against the bound of 3 on gcc-release.
class TimedMemory
{
  public:
    /// The buffer's bytes: past them a run allocates from the heap, which secondsOfOneRun() fails.
    static constexpr auto Bytes = std::size_t { 256 } << 20;

    TimedMemory(): _buffer(Bytes, std::byte { 1 }) {}

    /// A run's resource: the buffer from its start.
    [[nodiscard]] std::pmr::monotonic_buffer_resource run() noexcept
    {
        return std::pmr::monotonic_buffer_resource { _buffer.data(), _buffer.size() };
    }

  private:
    std::vector<std::byte> _buffer;
};

/// One run of @p shape's passes over a fresh function of @p size, allocated from @p memory, in seconds: the
/// passes alone, the building left out.
double secondsOfOneRun(TimedShape const& shape, uint32_t size, TimedMemory& memory)
{
    auto resource = memory.run();
    auto fixture = Fixture { resource };
    shape.build(fixture, size);
    auto passes = Passes {};
    auto context = passes.contextFor(fixture.memory, Verification::AtEnd);
    auto const start = std::chrono::steady_clock::now();
    auto const ran = runPasses(fixture.function, context, shape.rows);
    auto const seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    REQUIRE(ran.has_value());
    REQUIRE(fixture.memory.allocated() < TimedMemory::Bytes / 4 * 3); // within the buffer, alignment and all
    return seconds;
}

/// The least time a sample of secondsOf() takes: a run of under a millisecond is mostly the scheduler's
/// noise, so a sample is as many runs as it takes to reach this, and their mean.
constexpr auto MinimumSampleSeconds = 0.020;

/// The fastest sample of @p shape's passes over its function at each of @p sizes, in seconds per run,
/// interleaved (each size once per round, five rounds) so that a load burst slows every size alike. A sample
/// is the mean of as many runs as the first round needed to take MinimumSampleSeconds at that size, every run
/// on the same TimedMemory.
std::vector<double> secondsOf(TimedShape const& shape, std::span<uint32_t const> sizes)
{
    auto memory = TimedMemory {};
    auto runs = std::vector<uint32_t>(sizes.size(), 1);
    for (auto const [position, size]: core::views::enumerate(sizes))
    {
        auto total = secondsOfOneRun(shape, size, memory);
        while (total < MinimumSampleSeconds)
        {
            runs[position] *= 2;
            total = 0;
            for ([[maybe_unused]] auto const run: std::views::iota(uint32_t { 0 }, runs[position]))
                total += secondsOfOneRun(shape, size, memory);
        }
    }
    auto best = std::vector<double>(sizes.size(), std::numeric_limits<double>::max());
    for ([[maybe_unused]] auto const round: std::views::iota(0, 5))
        for (auto const [position, size]: core::views::enumerate(sizes))
        {
            auto total = 0.0;
            for ([[maybe_unused]] auto const run: std::views::iota(uint32_t { 0 }, runs[position]))
                total += secondsOfOneRun(shape, size, memory);
            best[position] = std::min(best[position], total / runs[position]);
        }
    return best;
}

/// A pass that is quadratic on purpose: for each instruction it walks every instruction, changing nothing.
/// What Optimization.timingCatchesAQuadraticPass checks secondsOf()'s bound against.
PassOutcome quadraticWalk(intermediate::Function& function, PassContext& /*context*/)
{
    auto volatile seen = uint64_t { 0 };
    for (auto const outer: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        for (auto const inner: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            seen = seen
                   + (function.instruction(inner).operation == function.instruction(outer).operation ? 1 : 0);
    return {};
}

} // namespace

TEST_CASE("Optimization.everyPassPollsTheCancellation")
{
    // Each pass on its own, cancelled before it starts, on a function of more work than one interval: it
    // stops with Cancelled, naming the function, rather than running to its end. Besides many blocks, the
    // work of one walk (a loop header 70'000 edges wide) and of one block (70'000 instructions), so that a
    // poll per block alone does not suffice.
    struct Shape
    {
        std::string_view name;
        void (*build)(Fixture&, uint32_t);
        std::vector<Pass> passes;
    };
    auto const everyPass = std::vector<Pass> {
        Pass::RemoveTrivialParameters, Pass::FoldConstants, Pass::SimplifyControlFlow, Pass::EliminateDeadCode
    };
    auto const shapes = std::to_array<Shape>({
        { "nested loops", nestedLoops, everyPass },
        { "a wide loop header", wideLoopHeader, { Pass::RemoveTrivialParameters } },
        { "one long block", constantChain, { Pass::FoldConstants } },
    });
    for (auto const& shape: shapes)
        for (auto const pass: shape.passes)
        {
            auto const row = rowOf(pass);
            INFO(shape.name << ", " << row[0].name);
            auto fixture = Fixture {};
            shape.build(fixture, 70'000);
            auto passes = Passes {};
            passes.cancellation.cancel();
            auto context = passes.contextFor(fixture.memory);
            context.codeIndex = 7;
            auto const ran = row[0].run(fixture.function, context);
            REQUIRE_FALSE(ran.has_value());
            CHECK(ran.error().code == CompileErrorCode::Cancelled);
            CHECK(ran.error().function == 7U);
        }
}

namespace
{

/// A chain of @p length blocks after the entry, each a constant and a jump to the next, the last returning:
/// nothing forwards, and every block merges into its predecessor.
void constantJumpChain(Fixture& fixture, uint32_t length)
{
    auto& builder = fixture.builder;
    auto blocks = std::vector<BlockId> {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, length))
        blocks.push_back(builder.createBlock());
    builder.jump(blocks.front(), {});
    for (auto const index: std::views::iota(uint32_t { 0 }, length))
    {
        builder.switchTo(blocks[index]);
        auto const value = fixture.constant(Type::I32, index);
        if (index + 1 < length)
            builder.jump(blocks[index + 1], {});
        else
            builder.ret(std::array { value });
    }
}

/// A pass that refuses as cancelled, though the compile was not: what a pass that sees a cancellation set
/// while it runs returns.
PassOutcome refusingPass(Function& /*function*/, PassContext& context)
{
    return std::unexpected { isoline::compiler::CompileError { .code = CompileErrorCode::Cancelled,
                                                               .function = context.codeIndex } };
}

} // namespace

TEST_CASE("Optimization.everyPollSiteStopsACancelledPass")
{
    // The polls after a pass's first phase: sized so that the first phases do less than one interval of work
    // and the interval completes in the phase under test. SimplifyControlFlow counts one interval across its
    // phases (threading's block and instruction walk, its forwarding walk, its redirection, the merging);
    // dead code its marking and its worklist.
    struct Case
    {
        std::string_view phase;
        Pass pass;
        void (*build)(Fixture&, uint32_t);
        uint32_t size;
    };
    auto const cases = std::to_array<Case>({
        { "control flow: the forwarding walk", Pass::SimplifyControlFlow, constantJumpChain, 20'000 },
        { "control flow: the redirection", Pass::SimplifyControlFlow, constantJumpChain, 12'000 },
        { "control flow: the merging", Pass::SimplifyControlFlow, constantJumpChain, 8'000 },
        { "dead code: the worklist", Pass::EliminateDeadCode, constantChain, 40'000 },
    });
    for (auto const& item: cases)
    {
        INFO(item.phase);
        auto fixture = Fixture {};
        item.build(fixture, item.size);
        auto passes = Passes {};
        passes.cancellation.cancel();
        auto context = passes.contextFor(fixture.memory);
        context.codeIndex = 3;
        auto const ran = rowOf(item.pass)[0].run(fixture.function, context);
        REQUIRE_FALSE(ran.has_value());
        CHECK(ran.error().code == CompileErrorCode::Cancelled);
        CHECK(ran.error().function == 3U);
    }
}

TEST_CASE("Optimization.aPassRefusalEndsThePipeline")
{
    // runPasses() returns a pass's refusal as it is, and runs no later pass.
    auto fixture = Fixture {};
    constantChain(fixture, 4);
    auto passes = Passes {};
    auto context = passes.contextFor(fixture.memory);
    context.codeIndex = 5;
    auto const rows = std::to_array<PassRow>({
        { .pass = Pass::FoldConstants, .name = "refuse", .run = refusingPass },
        rowOf(Pass::FoldConstants)[0],
    });
    auto const ran = runPasses(fixture.function, context, rows);
    REQUIRE_FALSE(ran.has_value());
    CHECK(ran.error().code == CompileErrorCode::Cancelled);
    CHECK(ran.error().function == 5U);
    // FoldConstants never ran: the adds are still there.
    auto adds = 0;
    for (auto const index: fixture.function.block(fixture.entry).instructions)
        if (fixture.function.instruction(index).operation == Operation::I32Add)
            ++adds;
    CHECK(adds == 4);
}

TEST_CASE("Optimization.unreachableLoopsAndRemovedInstructions")
{
    SECTION("a loop no edge enters keeps its parameter: it passes only itself")
    {
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        builder.ret({});
        auto const loop = builder.createBlock();
        auto const parameter = builder.addParameter(loop, Type::I32);
        builder.switchTo(loop);
        builder.jump(loop, std::array { parameter });
        auto passes = Passes {};
        auto context = passes.contextFor(fixture.memory);
        REQUIRE(rowOf(Pass::RemoveTrivialParameters)[0].run(fixture.function, context).has_value());
        CHECK(fixture.function.block(loop).parameters.count == 1);
    }
    SECTION("folding passes by an instruction a pass removed")
    {
        auto fixture = Fixture {};
        std::ignore = fixture.constant(Type::I32, 9);
        auto const value =
            fixture.emit(Operation::I32Add,
                         Type::I32,
                         std::array { fixture.constant(Type::I32, 1), fixture.constant(Type::I32, 2) });
        fixture.builder.ret(std::array { value });
        fixture.function.remove(fixture.function.block(fixture.entry).instructions.front());
        // The run verifies after the pass: the removed entry is passed by, the add folded.
        std::ignore = Passes {}.run(fixture.function, rowOf(Pass::FoldConstants));
    }
}

TEST_CASE("Optimization.deepNestingUsesNoRecursion")
{
    // 100'000 nested loops through every pass, verified after each, under the default stack: every walk is an
    // explicit worklist. The parameters all collapse to the entry's constant.
    auto fixture = Fixture {};
    nestedLoops(fixture, 100'000);
    Passes {}.run(fixture.function);
    for (auto const block: std::views::iota(uint32_t { 1 }, fixture.function.blockCount()))
        REQUIRE(fixture.function.block(BlockId { block }).parameters.count == 0);
}

TEST_CASE("Optimization.passMemoryIsLinear")
{
    // What each pass allocates from the compile's arena (its budget), temporaries and pool growth together,
    // on the shapes everyPassIsLinear times: doubling the size at most doubles it, give or take a container's
    // doubling (2.5).
    for (auto const& shape: timedShapes())
    {
        auto bytes = std::array<uint64_t, 2> {};
        for (auto const [position, size]: core::views::enumerate(std::to_array<uint32_t>({ 10'000, 20'000 })))
        {
            auto fixture = Fixture {};
            shape.build(fixture, size);
            auto passes = Passes {};
            auto context = passes.contextFor(fixture.memory, Verification::AtEnd);
            auto const before = fixture.memory.allocated();
            REQUIRE(runPasses(fixture.function, context, shape.rows).has_value());
            bytes[position] = fixture.memory.allocated() - before;
        }
        INFO(shape.name << ": " << bytes[0] << " bytes at 10'000, " << bytes[1] << " at 20'000");
        CHECK(static_cast<double>(bytes[1]) / static_cast<double>(bytes[0]) < 2.5);
    }
}

TEST_CASE("Optimization.everyPassIsLinear", "[.timing]")
{
    // Each pass on a shape that a quadratic worklist, a rescan per change or a recomputed analysis per change
    // would blow up: doubling the size at most triples the time. Its own ctest row, run serially.
    auto const sizes = std::to_array<uint32_t>({ 20'000, 40'000 });
    for (auto const& shape: timedShapes())
    {
        auto const seconds = secondsOf(shape, sizes);
        INFO(shape.name << ": " << seconds[0] << " s at " << sizes[0] << ", " << seconds[1] << " s at "
                        << sizes[1]);
        CHECK(seconds[1] / seconds[0] < 3.0);
    }
}

TEST_CASE("Optimization.timingCatchesAQuadraticPass", "[.timing]")
{
    // The bound of everyPassIsLinear fails a pass that is quadratic: a walk of every instruction per
    // instruction more than triples its time from one size to its double. A quarter of everyPassIsLinear's
    // sizes, since the ratio of a quadratic walk is four at any size, and its 40'000 took the row past its
    // 900 s under ASan (16 times the work); the 20 ms sample keeps the smaller release runs above noise.
    auto const sizes = std::to_array<uint32_t>({ 5'000, 10'000 });
    auto const shape = TimedShape {
        .name = "a quadratic walk",
        .rows = { PassRow { .pass = Pass::FoldConstants, .name = "quadratic-walk", .run = &quadraticWalk } },
        .build = constantChain
    };
    auto const seconds = secondsOf(shape, sizes);
    INFO(seconds[0] << " s at " << sizes[0] << ", " << seconds[1] << " s at " << sizes[1]);
    CHECK(seconds[1] / seconds[0] >= 3.0);
}

TEST_CASE("Optimization.linearOnLongChains", "[.perf]")
{
    // A straight line of 250'000 and of 1'000'000 instructions through every pass, without the verifier as a
    // release compile runs them, for a chain that folds away and one that stays: the work the passes poll
    // for (one question per poll, at every step) grows with the chain, quadrupling at most a little. Counted,
    // not timed, so that a loaded machine cannot fail it; everyPassIsLinear times them.
    auto const sizes = std::to_array<uint32_t>({ 250'000, 1'000'000 });
    for (auto const builder: { constantChain, parameterChain })
    {
        auto questions = std::array<uint64_t, sizes.size()> {};
        for (auto const [position, size]: core::views::enumerate(sizes))
        {
            auto fixture = Fixture {};
            builder(fixture, size);
            auto passes = Passes {};
            auto const counting = isoline::compiler::intermediate::testing::StoppingInterruption {
                std::numeric_limits<uint64_t>::max(), 1
            };
            auto context = PassContext { .module = *passes.module,
                                         .config = passes.config,
                                         .interruption = counting,
                                         .memory = fixture.memory,
                                         .verification = Verification::AtEnd };
            auto const ran = runPasses(fixture.function, context);
            REQUIRE(ran.has_value());
            questions[position] = counting.questions();
            INFO(size << " instructions: " << questions[position] << " steps, "
                      << instructionsOf(fixture.function) << " instructions left");
            CHECK(questions[position] >= size);
        }
        INFO(questions[0] << " steps at " << sizes[0] << ", " << questions[1] << " at " << sizes[1]);
        CHECK(static_cast<double>(questions[1]) / static_cast<double>(questions[0]) < 4.5);
    }
}

TEST_CASE("Optimization.deadFaultingLoadIsKept")
{
    // Under Wasmtime's layout an unused load is the only check its access has: every pass keeps it, and the
    // address it faults through.
    auto builder = isoline::compiler::translation::testing::oneFunction(
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} },
        {},
        isoline::binary::testing::code(
            { isoline::binary::testing::localGet(0),
              isoline::compiler::translation::testing::access(isoline::binary::Opcode::I32Load, 0, 8),
              isoline::binary::testing::drop() }));
    builder.memory(isoline::compiler::translation::testing::memoryOf(isoline::binary::AddressType::I32));
    auto options = isoline::compiler::translation::testing::Options {};
    options.guardLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                           .guardBytes = uint64_t { 32 } << 20 };
    auto translated = isoline::compiler::translation::testing::translateOf(builder, options);
    auto& function = *translated->function;
    auto const minimums =
        isoline::compiler::optimization::memoryMinimumBytesOf(*translated->module, translated->memory);
    auto const pageSizes =
        isoline::compiler::optimization::memoryPageSizeLog2sOf(*translated->module, translated->memory);
    auto const config = isoline::compiler::CompileConfig {
        isoline::compiler::machine::TargetDescription {}, isoline::runtime::ExecutionMode::Production,
        isoline::compiler::SpectreGuard::Enabled,         {},
        isoline::compiler::BoundsMode::GuardPages,        *options.guardLayout
    };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
    auto context = isoline::compiler::optimization::PassContext {
        .module = *translated->module,
        .config = config,
        .interruption = interruption,
        .memory = translated->memory,
        .verification = isoline::compiler::optimization::Verification::AfterEachPass,
        .codeIndex = 0,
        .memoryMinimumBytes = minimums,
        .memoryPageSizeLog2s = pageSizes
    };
    REQUIRE(isoline::compiler::optimization::runPasses(function, context).has_value());
    auto const text = translated->text();
    INFO(text);
    CHECK(text.contains("unguarded_address"));
    CHECK(text.contains(" = load "));
}

TEST_CASE("Optimization.loopThatCallsHoistsNoConstants")
{
    // A loop that makes a call keeps its constants, whatever the budget: one live across the call would be
    // reloaded or held in a callee-saved register, which costs what materializing it again saves. The same
    // loop without the call takes its constant.
    enum class Body : uint8_t
    {
        Computes,
        Calls,
    };
    struct Row
    {
        std::string_view name;
        Body body;
        uint32_t hoisted;
    };
    auto const rows = std::to_array<Row>({
        { .name = "no call", .body = Body::Computes, .hoisted = 1 },
        { .name = "a call", .body = Body::Calls, .hoisted = 0 },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const loop = builder.createBlock();
        auto const exit = builder.createBlock();
        auto const start = builder.addParameter(fixture.entry, Type::I32);
        builder.jump(loop, std::array { start });
        builder.switchTo(loop);
        auto const counter = builder.addParameter(loop, Type::I32);
        if (row.body == Body::Calls)
            std::ignore = builder.emit(Operation::CallStub, {}, {}, std::array { uint64_t { 0 } });
        auto const next = fixture.emit(
            Operation::I32Sub, Type::I32, std::array { counter, fixture.constant(Type::I32, 1) });
        builder.branch(next, loop, std::array { next }, exit, {});
        builder.switchTo(exit);
        builder.ret({});

        auto passes = Passes {};
        passes.loopRegisterBudget = 8;
        auto const statistics = passes.run(fixture.function, rowOf(Pass::HoistLoopConstants));
        CHECK(statistics.count(PassStatistic::LoopConstantsHoisted) == row.hoisted);
    }
}

TEST_CASE("Optimization.loopConstantsSkipUnreachableBlocks")
{
    // A block no path from the entry reaches, here one that jumps into the loop, is no predecessor the walk
    // takes, and neither defines nor uses a value the pass counts: the loop's constant hoists as without it.
    auto fixture = Fixture {};
    auto& builder = fixture.builder;
    auto const loop = builder.createBlock();
    auto const exit = builder.createBlock();
    auto const dead = builder.createBlock();
    auto const start = builder.addParameter(fixture.entry, Type::I32);
    builder.jump(loop, std::array { start });
    builder.switchTo(loop);
    auto const counter = builder.addParameter(loop, Type::I32);
    auto const next =
        fixture.emit(Operation::I32Sub, Type::I32, std::array { counter, fixture.constant(Type::I32, 1) });
    builder.branch(next, loop, std::array { next }, exit, {});
    builder.switchTo(exit);
    builder.ret({});
    builder.switchTo(dead);
    auto const deadNext =
        fixture.emit(Operation::I32Add, Type::I32, std::array { start, fixture.constant(Type::I32, 2) });
    builder.jump(loop, std::array { deadNext });

    auto passes = Passes {};
    passes.loopRegisterBudget = 8;
    auto const statistics = passes.run(fixture.function, rowOf(Pass::HoistLoopConstants));
    CHECK(statistics.count(PassStatistic::LoopConstantsHoisted) == 1);
}

TEST_CASE("Optimization.loopConstantsOfOneValueShareARegister")
{
    // A loop multiplying by one 64-bit constant four times (an unrolled FNV-1a step), then xoring another: on
    // an allowance of two registers (its pressure is 2), the prime's copies share the one hoisted and the
    // other takes the second, where each copy took a register of its own and the allowance's end left three
    // materialized in the loop.
    auto fixture = Fixture {};
    auto& builder = fixture.builder;
    auto const loop = builder.createBlock();
    auto const exit = builder.createBlock();
    auto const start = builder.addParameter(fixture.entry, Type::I64);
    builder.jump(loop, std::array { start });
    builder.switchTo(loop);
    auto const hash = builder.addParameter(loop, Type::I64);
    auto value = hash;
    for ([[maybe_unused]] auto const step: std::views::iota(0, 4))
        value = fixture.emit(
            Operation::I64Mul, Type::I64, std::array { value, fixture.constant(Type::I64, 0x100'0000'01B3) });
    value = fixture.emit(Operation::I64Xor, Type::I64, std::array { value, fixture.constant(Type::I64, 7) });
    auto const done = fixture.emit(Operation::I64Eqz, Type::I32, std::array { value });
    builder.branch(done, exit, {}, loop, std::array { value });
    builder.switchTo(exit);
    builder.ret({});

    auto passes = Passes {};
    passes.loopRegisterBudget = 4;
    auto const statistics = passes.run(fixture.function, rowOf(Pass::HoistLoopConstants));
    // The prime once and the 7: every copy of the prime takes the one moved.
    CHECK(statistics.count(PassStatistic::LoopConstantsHoisted) == 2);
    CHECK(std::ranges::none_of(fixture.function.block(loop).instructions, [&](uint32_t instruction) {
        return fixture.function.instruction(instruction).operation == Operation::I64Const;
    }));
}

TEST_CASE("Optimization.loopConstantsOnlyAnEdgePassesStay")
{
    // An inner loop's counter starts at a constant 0 its outer loop passes on the edge into it: hoisted, the
    // edge would copy the hoisted register into the parameter's, a move where the constant was one
    // materialization, so it stays.
    auto fixture = Fixture {};
    auto& builder = fixture.builder;
    auto const loop = builder.createBlock();
    auto const exit = builder.createBlock();
    auto const start = builder.addParameter(fixture.entry, Type::I32);
    builder.jump(loop, std::array { start });
    builder.switchTo(loop);
    auto const counter = builder.addParameter(loop, Type::I32);
    auto const zero = fixture.constant(Type::I32, 0);
    builder.branch(counter, loop, std::array { zero }, exit, {});
    builder.switchTo(exit);
    builder.ret({});

    auto passes = Passes {};
    passes.loopRegisterBudget = 8;
    auto const statistics = passes.run(fixture.function, rowOf(Pass::HoistLoopConstants));
    CHECK(statistics.count(PassStatistic::LoopConstantsHoisted) == 0);
}

TEST_CASE("Optimization.loopConstantsGiveUpOnAHugeLiveness")
{
    // Twenty values live across a loop, whose constant hoists while the live-in entries and the predecessors
    // the walk pushes stay within LiveInEntriesPerInstruction per instruction; with a chain of thirty blocks
    // in the loop they pass it, and the pass gives up rather than outgrow the compile's reservation. So it
    // does with a fan of four blocks between a switch and their join, whose entries alone stay within it:
    // the join's four pushes per value pass it.
    struct Row
    {
        uint32_t chain;
        uint32_t fan;
        uint32_t hoisted;
    };
    for (auto const& row: std::to_array<Row>({ { .chain = 0, .fan = 0, .hoisted = 1 },
                                               { .chain = 30, .fan = 0, .hoisted = 0 },
                                               { .chain = 0, .fan = 4, .hoisted = 0 } }))
    {
        CAPTURE(row.chain, row.fan);
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const loop = builder.createBlock();
        auto chain = std::vector<BlockId> {};
        for ([[maybe_unused]] auto const link: std::views::iota(uint32_t { 0 }, row.chain))
            chain.push_back(builder.createBlock());
        auto const exit = builder.createBlock();
        auto live = std::vector<ValueId> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, 20))
            live.push_back(builder.addParameter(fixture.entry, Type::I32));
        builder.jump(loop, std::array { live.front() });
        builder.switchTo(loop);
        auto const counter = builder.addParameter(loop, Type::I32);
        auto const next = fixture.emit(
            Operation::I32Sub, Type::I32, std::array { counter, fixture.constant(Type::I32, 1) });
        for (auto const link: chain)
        {
            builder.jump(link, {});
            builder.switchTo(link);
        }
        if (row.fan != 0)
        {
            auto fan = std::vector<BranchTo> {};
            for ([[maybe_unused]] auto const blade: std::views::iota(uint32_t { 0 }, row.fan))
                fan.push_back(BranchTo { builder.createBlock(), {} });
            auto const join = builder.createBlock();
            builder.switchOn(next, std::span { fan }.first(row.fan - 1), fan.back());
            for (auto const& blade: fan)
            {
                builder.switchTo(blade.block);
                builder.jump(join, {});
            }
            builder.switchTo(join);
        }
        builder.branch(next, loop, std::array { next }, exit, {});
        builder.switchTo(exit);
        auto sum = live.front();
        for (auto const value: std::span { live }.subspan(1))
            sum = fixture.emit(Operation::I32Add, Type::I32, std::array { sum, value });
        builder.ret({});

        auto passes = Passes {};
        passes.loopRegisterBudget = 64;
        auto const statistics = passes.run(fixture.function, rowOf(Pass::HoistLoopConstants));
        CHECK(statistics.count(PassStatistic::LoopConstantsHoisted) == row.hoisted);
    }
}

TEST_CASE("Optimization.loopConstantsWalkEachPredecessorOnce")
{
    // Forty values live across a switch of many labels to one edge block: the switch's block is that block's
    // predecessor once per label. The walk and the scan take it once, so the work the pass polls for grows
    // with the labels and the values, not with their product, which would be 40 times the labels.
    constexpr auto Values = uint32_t { 40 };
    for (auto const labels: { uint32_t { 1'000 }, uint32_t { 20'000 } })
    {
        CAPTURE(labels);
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const loop = builder.createBlock();
        auto const edge = builder.createBlock();
        auto const latch = builder.createBlock();
        auto const exit = builder.createBlock();
        auto live = std::vector<ValueId> {};
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, Values))
            live.push_back(builder.addParameter(fixture.entry, Type::I32));
        builder.jump(loop, std::array { live.front() });
        builder.switchTo(loop);
        auto const counter = builder.addParameter(loop, Type::I32);
        auto const next = fixture.emit(
            Operation::I32Sub, Type::I32, std::array { counter, fixture.constant(Type::I32, 1) });
        auto const cases = std::vector<BranchTo>(labels - 1, BranchTo { edge, {} });
        builder.switchOn(next, cases, BranchTo { edge, {} });
        builder.switchTo(edge);
        builder.jump(latch, {});
        builder.switchTo(latch);
        auto sum = live.front();
        for (auto const value: std::span { live }.subspan(1))
            sum = fixture.emit(Operation::I32Add, Type::I32, std::array { sum, value });
        builder.branch(sum, loop, std::array { next }, exit, {});
        builder.switchTo(exit);
        builder.ret({});

        auto const passes = Passes {};
        auto const counting = isoline::compiler::intermediate::testing::StoppingInterruption {
            std::numeric_limits<uint64_t>::max(), 1
        };
        auto context = PassContext { .module = *passes.module,
                                     .config = passes.config,
                                     .interruption = counting,
                                     .memory = fixture.function.memory(),
                                     .verification = Verification::AfterEachPass,
                                     .codeIndex = 0,
                                     .loopRegisterBudget = 64 };
        REQUIRE(runPasses(fixture.function, context, rowOf(Pass::HoistLoopConstants)).has_value());
        INFO(counting.questions() << " steps");
        CHECK(context.statistics.count(PassStatistic::LoopConstantsHoisted) == 1);
        CHECK(counting.questions() < 4 * (uint64_t { labels } + (uint64_t { 16 } * Values)));
    }
}

TEST_CASE("Optimization.loopConstantsKeepOneFlagAddress")
{
    // A loop of two back edges, each its own poll and so its own interrupt flag address: both move to the
    // block before the loop, where one is kept and both polls read it, the other's uses rewritten. One
    // register serves both, so a budget that leaves the loop room for one constant moves both.
    for (auto const budget: { uint32_t { 4 }, uint32_t { 64 } })
    {
        CAPTURE(budget);
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const loop = builder.createBlock();
        auto const first = builder.createBlock();
        auto const second = builder.createBlock();
        auto const exit = builder.createBlock();
        auto const start = builder.addParameter(fixture.entry, Type::I32);
        builder.jump(loop, std::array { start, fixture.constant(Type::I64, 9) });
        builder.switchTo(loop);
        auto const counter = builder.addParameter(loop, Type::I32);
        auto const countdown = builder.addParameter(loop, Type::I64);
        auto const cases = std::array { BranchTo { first, {} }, BranchTo { second, {} } };
        builder.switchOn(counter, cases, BranchTo { exit, {} });
        for (auto const latch: { first, second })
        {
            builder.switchTo(latch);
            auto const flag = fixture.emit(Operation::InterruptFlagAddress, Type::Pointer, {});
            auto const polled =
                builder.emit(Operation::Poll,
                             std::array { Type::I64 },
                             std::array { countdown, flag },
                             std::array { uint64_t { std::to_underlying(PollSite::LoopBackEdge) } })[0];
            builder.jump(loop, std::array { counter, polled });
        }
        builder.switchTo(exit);
        builder.ret({});

        auto passes = Passes {};
        passes.loopRegisterBudget = budget;
        auto const statistics = passes.run(fixture.function, rowOf(Pass::HoistLoopConstants));
        auto const& function = fixture.function;
        CHECK(statistics.count(PassStatistic::LoopConstantsHoisted) == 1);
        auto const flags = listed(function, Operation::InterruptFlagAddress);
        REQUIRE(flags.size() == 1);
        auto const kept = function.operands(function.instruction(flags.front()).results).front();
        auto const polls = listed(function, Operation::Poll);
        REQUIRE(polls.size() == 2);
        for (auto const poll: polls)
            CHECK(function.operands(function.instruction(poll).operands)[1] == kept);
    }
}

TEST_CASE("Optimization.hoistsLoopConstants")
{
    // An integer constant a loop block lists moves out of its innermost loop, to the end of the block that
    // immediately dominates the loop's header, ahead of its terminator: the inner loop's to the outer loop's
    // header, the outer loop's to the entry. A constant in no loop, and a float constant, stay. Each loop
    // takes only what keeps its register pressure within the budget, innermost first, where a constant runs
    // most often: both loops' pressure is 2 (the inner loop's step and constant, live together into its add),
    // so 4 takes both constants, 3 only the inner loop's (then live in the outer loop's body, which leaves
    // no room for the outer loop's), and 2 or 0 none.
    struct Row
    {
        uint32_t budget;
        uint32_t hoisted;
        std::vector<Operation> entry;
        std::vector<Operation> outer;
        std::vector<Operation> inner;
    };
    auto const add = std::vector { Operation::I32Add, Operation::Branch };
    auto const keptAdd = std::vector { Operation::I32Const, Operation::I32Add, Operation::Branch };
    auto const entryKept = std::vector { Operation::I32Const, Operation::I32Add, Operation::Jump };
    auto const entryTook =
        std::vector { Operation::I32Const, Operation::I32Add, Operation::I64Const, Operation::Jump };
    auto const outerKept = std::vector { Operation::I64Const, Operation::Jump };
    auto const outerTook = std::vector { Operation::I32Const, Operation::Jump };
    auto const outerKeptAndTook = std::vector { Operation::I64Const, Operation::I32Const, Operation::Jump };
    auto const rows = std::to_array<Row>({
        { .budget = 8, .hoisted = 2, .entry = entryTook, .outer = outerTook, .inner = add },
        { .budget = 4, .hoisted = 2, .entry = entryTook, .outer = outerTook, .inner = add },
        { .budget = 3, .hoisted = 1, .entry = entryKept, .outer = outerKeptAndTook, .inner = add },
        { .budget = 2, .hoisted = 0, .entry = entryKept, .outer = outerKept, .inner = keptAdd },
        { .budget = 0, .hoisted = 0, .entry = entryKept, .outer = outerKept, .inner = keptAdd },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.budget);
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const outer = builder.createBlock();
        auto const inner = builder.createBlock();
        auto const latch = builder.createBlock();
        auto const exit = builder.createBlock();
        auto const start = builder.addParameter(fixture.entry, Type::I32);
        auto const outside = fixture.constant(Type::I32, 9);
        builder.jump(
            outer, std::array { fixture.emit(Operation::I32Add, Type::I32, std::array { start, outside }) });
        builder.switchTo(outer);
        auto const counter = builder.addParameter(outer, Type::I32);
        std::ignore = fixture.constant(Type::I64, 5);
        builder.jump(inner, std::array { counter });
        builder.switchTo(inner);
        auto const step = builder.addParameter(inner, Type::I32);
        auto const next =
            fixture.emit(Operation::I32Add, Type::I32, std::array { step, fixture.constant(Type::I32, 1) });
        builder.branch(next, inner, std::array { next }, latch, {});
        builder.switchTo(latch);
        std::ignore = fixture.constant(Type::F32, 0);
        builder.branch(next, outer, std::array { next }, exit, {});
        builder.switchTo(exit);
        builder.ret({});

        auto passes = Passes {};
        passes.loopRegisterBudget = row.budget;
        auto const statistics = passes.run(fixture.function, rowOf(Pass::HoistLoopConstants));
        CHECK(statistics.count(PassStatistic::LoopConstantsHoisted) == row.hoisted);
        auto const& function = fixture.function;
        auto const operationsOf = [&](BlockId block) {
            auto operations = std::vector<Operation> {};
            for (auto const index: function.block(block).instructions)
                operations.push_back(function.instruction(index).operation);
            return operations;
        };
        CHECK(operationsOf(fixture.entry) == row.entry);
        CHECK(operationsOf(outer) == row.outer);
        CHECK(operationsOf(inner) == row.inner);
        CHECK(operationsOf(latch) == std::vector { Operation::F32Const, Operation::Branch });
    }
}

namespace
{

/// The instruction of @p function that defines @p value, among its listed ones.
uint32_t definitionOf(Function const& function, ValueId value)
{
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.block(BlockId { block }).instructions)
            if (std::ranges::contains(function.operands(function.instruction(index).results), value))
                return index;
    FAIL("no definition of v" << std::to_underlying(value));
    return 0;
}

/// The operation's text and the immediates of the constant @p function returns, its only value.
std::pair<std::string_view, std::vector<uint64_t>> returnedConstantOf(Function const& function)
{
    auto const returns = listed(function, Operation::Return);
    REQUIRE(returns.size() == 1);
    auto const values = function.operands(function.instruction(returns[0]).operands);
    REQUIRE(values.size() == 1);
    auto const& defining = function.instruction(definitionOf(function, values[0]));
    auto const immediates = function.immediates(defining.immediates);
    return { intermediate::nameOf(defining.operation), { immediates.begin(), immediates.end() } };
}

/// v128.const of @p vector's lanes, as its sixteen bytes, lowest first.
Bytes v128ConstOf(isoline::runtime::V128 const& vector)
{
    auto bytes = Bytes { 0xFD, 0x0C };
    for (auto const lane: vector.lanes)
        for (auto const shift: std::views::iota(0, 8))
            bytes.push_back(static_cast<uint8_t>(lane >> (8 * shift)));
    return bytes;
}

} // namespace

TEST_CASE("ConstantFolding.vectorFoldsMatchTheKernels")
{
    // Every vector operation of SimdOperations.def that a numerics kernel computes, of constant operands,
    // folds into the constant its instruction's kernel gives, as the interpreters evaluate it (P5b Task 18):
    // v128.const of the kernel's lanes, or i32.const of a test's result. Deterministic mode's relaxed
    // operations compute the deterministic profile, as the kernels do, and fold; Production mode's are the
    // target's choice (RelaxedTranslationTable) and stay, but for madd and nmadd's fused multiply-add, which
    // folds to their choice 0. The operands are vectors of every kind of lane: NaNs of both widths with
    // payloads, infinities, signed zeros, integer extremes.
    using isoline::numerics::SimdShape;
    using isoline::runtime::V128;
    constexpr auto Vectors = std::to_array<V128>({
        V128 { .lanes = { 0x7FC0'0001'FF80'0000, 0x8000'0000'3F80'0000 } },
        V128 { .lanes = { 0x0123'4567'89AB'CDEF, 0xFEDC'BA98'7654'3210 } },
        V128 { .lanes = { 0x7FF8'0000'0000'0001, 0xC000'0000'0000'0000 } },
        V128 { .lanes = { 0x8000'7FFF'0080'FF7F, 0x0000'0000'0000'0000 } },
    });
    constexpr auto ShiftCounts = std::to_array<int32_t>({ 0, 1, 7, 33, -1 });
    auto passes = Passes {};
    auto folded = 0;
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        if ((info.proposal != isoline::Feature::Simd && info.proposal != isoline::Feature::RelaxedSimd)
            || info.immediate != isoline::binary::ImmediateKind::None)
            continue;
        auto const shape = isoline::numerics::simdShape(info.opcode);
        if (shape != SimdShape::Unary && shape != SimdShape::Binary && shape != SimdShape::Ternary
            && shape != SimdShape::Test && shape != SimdShape::Shift)
            continue;
        INFO(info.text);
        ++folded;
        for (auto const first: std::views::iota(std::size_t { 0 }, Vectors.size()))
        {
            auto const a = Vectors[first];
            auto const b = Vectors[(first + 1) % Vectors.size()];
            auto const c = Vectors[(first + 2) % Vectors.size()];
            auto const count = ShiftCounts[first % ShiftCounts.size()];
            auto body = Bytes {};
            auto expected = std::pair<std::string_view, std::vector<uint64_t>> {};
            auto const vectorOf = [](V128 const& vector) {
                return std::pair<std::string_view, std::vector<uint64_t>> {
                    "v128.const", { vector.lanes[0], vector.lanes[1] }
                };
            };
            switch (shape)
            {
                case SimdShape::Unary:
                    body = v128ConstOf(a);
                    expected = vectorOf(isoline::numerics::simdUnaryKernel(info.opcode)(a));
                    break;
                case SimdShape::Binary:
                    body = code::code({ v128ConstOf(a), v128ConstOf(b) });
                    expected = vectorOf(isoline::numerics::simdBinaryKernel(info.opcode)(a, b));
                    break;
                case SimdShape::Ternary:
                    body = code::code({ v128ConstOf(a), v128ConstOf(b), v128ConstOf(c) });
                    expected = vectorOf(isoline::numerics::simdTernaryKernel(info.opcode)(a, b, c));
                    break;
                case SimdShape::Test:
                    body = v128ConstOf(a);
                    expected = { "i32.const", { isoline::numerics::simdTestKernel(info.opcode)(a).bits } };
                    break;
                default:
                    body = code::code({ v128ConstOf(a), code::i32Const(count) });
                    expected = vectorOf(
                        isoline::numerics::simdShiftKernel(info.opcode)(a, static_cast<uint32_t>(count)));
                    break;
            }
            body = code::code({ body, isoline::compiler::translation::testing::opcodeBytes(info.opcode) });
            auto const result = isoline::binary::signatureInfo(info.signature).resultKinds().front();
            for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
            {
                auto const translated = translateOf(
                    oneFunction(FuncType { .params = {},
                                           .results = { isoline::binary::ValueType { .kind = result } } },
                                {},
                                body),
                    Options { .mode = mode });
                REQUIRE(translated->function.has_value());
                auto& function = *translated->function;
                passes.run(function);
                auto const returned = returnedConstantOf(function);
                if (mode == ExecutionMode::Production && info.proposal == isoline::Feature::RelaxedSimd)
                {
                    // madd and nmadd are the fused multiply-add there, choice 0, which folds; every other
                    // relaxed instruction is a production operation, the target's choice, which stays.
                    if (std::string_view { info.text }.contains("madd"))
                        CHECK(returned
                              == vectorOf(isoline::numerics::evaluateRelaxed(
                                  info.opcode, 0, std::array { a, b, c })));
                    else
                        CHECK(returned.first != "v128.const");
                }
                else
                    CHECK(returned == expected);
            }
        }
    }
    // 218 generated rows but the six splats, which no kernel computes: a splat of a constant stays.
    CHECK(folded == 212);
    auto const splat =
        translateOf(oneFunction(FuncType { .params = {}, .results = { isoline::binary::V128 } },
                                {},
                                code::code({ code::i32Const(7),
                                             isoline::compiler::translation::testing::opcodeBytes(
                                                 isoline::binary::Opcode::I8x16Splat) })));
    REQUIRE(splat->function.has_value());
    passes.run(*splat->function);
    CHECK(returnedConstantOf(*splat->function).first == "i8x16.splat");
}
