// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/Printer.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/intermediate/testing/GuardEdges.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::binary::AddressType;
using isoline::binary::FuncType;
using isoline::binary::Limits;
using isoline::binary::MemoryType;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::encodeU64;
using isoline::binary::testing::ModuleBuilder;
using isoline::compiler::CancellationInterruption;
using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileConfig;
using isoline::compiler::RuntimeStub;
using isoline::compiler::SpectreGuard;
using isoline::compiler::intermediate::BlockId;
using isoline::compiler::intermediate::Builder;
using isoline::compiler::intermediate::ContextValue;
using isoline::compiler::intermediate::Extension;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::guardMemoryAccess;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::ValueId;
using isoline::compiler::intermediate::verify;
using isoline::compiler::intermediate::testing::MemoryGuardEdges;
using isoline::compiler::machine::TargetDescription;
using isoline::compiler::optimization::memoryMinimumBytesOf;
using isoline::compiler::optimization::Pass;
using isoline::compiler::optimization::PassContext;
using isoline::compiler::optimization::PassRow;
using isoline::compiler::optimization::PassStatistic;
using isoline::compiler::optimization::PassStatistics;
using isoline::compiler::optimization::PassTable;
using isoline::compiler::optimization::runPasses;
using isoline::compiler::optimization::Verification;
using isoline::compiler::translation::testing::Translated;
using isoline::compiler::translation::testing::translateOf;
using isoline::runtime::ExecutionMode;
using isoline::runtime::StoreFaultAtomicity;
using isoline::runtime::TrapCode;

namespace intermediate = isoline::compiler::intermediate;

namespace
{

constexpr auto PageBytes = uint64_t { 65'536 };
constexpr auto All = ~uint64_t { 0 };

// --- WebAssembly programs of accesses -------------------------------------------------------------------

/// What one step of a test program does.
enum class StepKind : uint8_t
{
    Load, ///< Loads size bytes at index + offset of a memory, zero-extended to i64, and adds them up.
    Grow, ///< memory.grow of a memory by one page, its result dropped: the memory may move.
    Call, ///< Calls an empty function, which might have grown any memory.
    /// Divides the sum by 1 (i64.div_u): a trap site that moves no memory, which closes a window of checks
    /// (no widening across it).
    Divide,
    /// Stores size bytes of StoredPattern at index + offset of a memory; the sum is left as it was.
    Store,
};

/// What a Store step writes, truncated to its width: no byte of it is 0, so a load sees every write.
constexpr auto StoredPattern = uint64_t { 0x5A5A'5A5A'5A5A'5A5A };

/// Where a load's index comes from.
enum class IndexSource : uint8_t
{
    First,    ///< The first parameter: one SSA value for every load that reads it.
    Second,   ///< The second parameter: another SSA value.
    Constant, ///< A constant.
};

/// One step of a test program.
struct Step
{
    StepKind kind = StepKind::Load;         ///< What it does.
    uint32_t memory = 0;                    ///< The memory it loads from or grows.
    uint64_t offset = 0;                    ///< A load's static offset.
    uint64_t size = 4;                      ///< A load's width: 1, 2, 4 or 8.
    IndexSource index = IndexSource::First; ///< A load's index.
    uint64_t constant = 0;                  ///< The index when it is a constant.
};

/// A load of @p size bytes at the first parameter plus @p offset, of @p memory.
Step loadOf(uint64_t offset, uint64_t size, uint32_t memory = 0)
{
    return Step { .kind = StepKind::Load, .memory = memory, .offset = offset, .size = size };
}

/// A store of @p size bytes of StoredPattern at the first parameter plus @p offset, of memory 0.
Step storeOf(uint64_t offset, uint64_t size)
{
    return Step { .kind = StepKind::Store, .offset = offset, .size = size };
}

/// A load of @p size bytes at the constant @p index plus @p offset.
Step constantLoadOf(uint64_t index, uint64_t offset, uint64_t size)
{
    return Step { .kind = StepKind::Load,
                  .offset = offset,
                  .size = size,
                  .index = IndexSource::Constant,
                  .constant = index };
}

/// The opcode of the i64 load of @p size bytes, zero-extending.
uint8_t loadOpcodeOf(uint64_t size)
{
    switch (size)
    {
        case 1: return 0x31;  // i64.load8_u
        case 2: return 0x33;  // i64.load16_u
        case 4: return 0x35;  // i64.load32_u
        default: return 0x29; // i64.load
    }
}

/// The opcode of the i64 store of @p size bytes.
uint8_t storeOpcodeOf(uint64_t size)
{
    switch (size)
    {
        case 1: return 0x3C;  // i64.store8
        case 2: return 0x3D;  // i64.store16
        case 4: return 0x3E;  // i64.store32
        default: return 0x37; // i64.store
    }
}

/// The memarg of an access of @p memory at @p offset, its alignment 0.
Bytes memargOf(uint32_t memory, uint64_t offset)
{
    // A memory other than 0 sets bit 6 of the alignment and follows it with its index.
    auto const flags = memory == 0 ? Bytes { 0x00 } : code({ { 0x40 }, encodeU64(memory) });
    return code({ flags, encodeU64(offset) });
}

/// An index constant of @p type.
Bytes indexConstant(AddressType type, uint64_t value)
{
    if (type == AddressType::I64)
        return isoline::binary::testing::i64Const(static_cast<int64_t>(value));
    return isoline::binary::testing::i32Const(static_cast<int32_t>(static_cast<uint32_t>(value)));
}

/// A test program: its memories (every one of one address type), and the function 0 it runs: (index,
/// other) -> i64, summing what its loads read; function 1 is empty.
struct Program
{
    std::vector<MemoryType> memories;
    std::vector<Step> steps;

    /// The address type every memory has.
    [[nodiscard]] AddressType addressType() const { return memories.front().limits.addressType; }

    /// The module.
    [[nodiscard]] ModuleBuilder module() const
    {
        auto const index = addressType() == AddressType::I64 ? isoline::binary::I64 : isoline::binary::I32;
        auto body = code({ isoline::binary::testing::i64Const(0) });
        for (auto const& step: steps)
            switch (step.kind)
            {
                case StepKind::Load: {
                    auto pushed = Bytes {};
                    switch (step.index)
                    {
                        case IndexSource::First: pushed = isoline::binary::testing::localGet(0); break;
                        case IndexSource::Second: pushed = isoline::binary::testing::localGet(1); break;
                        case IndexSource::Constant:
                            pushed = indexConstant(addressType(), step.constant);
                            break;
                    }
                    body = code({ body,
                                  pushed,
                                  { loadOpcodeOf(step.size) },
                                  memargOf(step.memory, step.offset),
                                  { 0x7C } }); // i64.add
                    break;
                }
                case StepKind::Grow:
                    body = code({ body,
                                  indexConstant(addressType(), 1),
                                  { 0x40 },
                                  encodeU64(step.memory),
                                  isoline::binary::testing::drop() });
                    break;
                case StepKind::Call: body = code({ body, isoline::binary::testing::call(1) }); break;
                case StepKind::Divide:
                    body = code({ body, isoline::binary::testing::i64Const(1), { 0x80 } }); // i64.div_u
                    break;
                case StepKind::Store:
                    body = code({ body,
                                  isoline::binary::testing::localGet(0),
                                  isoline::binary::testing::i64Const(static_cast<int64_t>(StoredPattern)),
                                  { storeOpcodeOf(step.size) },
                                  memargOf(step.memory, step.offset) });
                    break;
            }
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { index, index }, .results = { isoline::binary::I64 } })
            .type(FuncType {});
        for (auto const& memory: memories)
            builder.memory(memory);
        // The callee holds a loop, so that its call may move memory as far as translation knows: a leaf's
        // call keeps the caller's context (#42).
        builder.function(0, {}, body).function(1, {}, code({ { 0x03, 0x40, 0x0B } }));
        return builder;
    }
};

/// A memory of @p pages pages of 2^@p pageSizeLog2 bytes, at most @p pages + 4.
MemoryType memoryOf(uint64_t pages, uint8_t pageSizeLog2 = 16, AddressType type = AddressType::I32)
{
    return MemoryType { .limits = Limits { .min = pages, .max = pages + 4, .addressType = type },
                        .pageSizeLog2 = pageSizeLog2 };
}

// --- Compiling ------------------------------------------------------------------------------------------

/// A function translated and run through passes, with what they counted.
struct Optimized
{
    std::unique_ptr<Translated> translated;
    std::vector<uint64_t> minimums;
    std::vector<uint8_t> pageSizes;
    PassStatistics statistics {};

    /// The function.
    [[nodiscard]] Function const& function() const { return *translated->function; }

    /// How many listed instructions are @p operation.
    [[nodiscard]] std::size_t countOf(Operation operation) const
    {
        auto count = std::size_t { 0 };
        for (auto const block: std::views::iota(uint32_t { 0 }, function().blockCount()))
            for (auto const index: function().block(BlockId { block }).instructions)
                if (function().instruction(index).operation == operation)
                    ++count;
        return count;
    }

    /// How many checks the passes counted as @p statistic.
    [[nodiscard]] uint64_t counted(PassStatistic statistic) const { return statistics.count(statistic); }
};

/// Translates function 0 of @p builder, its straddling stores doing what @p atomicity says, and runs @p rows
/// over it in @p spectre, verifying after each against the module's memory minimums.
Optimized optimize(ModuleBuilder const& builder,
                   SpectreGuard spectre,
                   std::span<PassRow const> rows = PassTable,
                   std::optional<isoline::runtime::MemoryLayout> layout = std::nullopt,
                   StoreFaultAtomicity atomicity = StoreFaultAtomicity::AllOrNothing)
{
    auto result = Optimized {};
    auto options = isoline::compiler::translation::testing::Options {};
    options.guardLayout = layout;
    options.storeAtomicity = atomicity;
    result.translated = translateOf(builder, options);
    REQUIRE(result.translated->function.has_value());
    auto& memory = result.translated->memory;
    auto const minimums = memoryMinimumBytesOf(*result.translated->module, memory);
    result.minimums.assign(minimums.begin(), minimums.end());
    auto const pageSizes =
        isoline::compiler::optimization::memoryPageSizeLog2sOf(*result.translated->module, memory);
    result.pageSizes.assign(pageSizes.begin(), pageSizes.end());
    auto const config = layout ? CompileConfig { TargetDescription {},
                                                 ExecutionMode::Production,
                                                 spectre,
                                                 {},
                                                 isoline::compiler::BoundsMode::GuardPages,
                                                 *layout }
                               : CompileConfig { TargetDescription {}, ExecutionMode::Production, spectre };
    auto const cancellation = CompileCancellation {};
    auto const interruption = CancellationInterruption { cancellation };
    auto context = PassContext { .module = *result.translated->module,
                                 .config = config,
                                 .interruption = interruption,
                                 .memory = memory,
                                 .verification = Verification::AfterEachPass,
                                 .codeIndex = 0,
                                 .memoryMinimumBytes = result.minimums,
                                 .memoryPageSizeLog2s = result.pageSizes };
    auto const ran = runPasses(*result.translated->function, context, rows);
    INFO((ran ? std::string {} : isoline::compiler::describe(ran.error())) << "\n"
                                                                           << result.translated->text());
    REQUIRE(ran.has_value());
    result.statistics = context.statistics;
    return result;
}

/// The PassTable row of @p pass, alone.
std::array<PassRow, 1> rowOf(Pass pass)
{
    auto const found = std::ranges::find(PassTable, pass, &PassRow::pass);
    REQUIRE(found != PassTable.end());
    return { *found };
}

// --- Evaluating the optimized function ------------------------------------------------------------------

/// How a function ended.
struct Outcome
{
    std::optional<TrapCode> trap; ///< The trap; none when it returned.
    uint64_t value = 0;           ///< What it returned.

    /// Whether both ended alike.
    [[nodiscard]] bool operator==(Outcome const&) const = default;
};

/// Whether trap sites stop the evaluation.
enum class Speculation : uint8_t
{
    Architectural, ///< As the hardware retires it: a failed check traps.
    Mispredicted, ///< As a mispredicted branch runs ahead: no trap is taken, a failed check's select gives 0.
};

/// One memory as the evaluator holds it.
struct EvaluatedMemory
{
    std::vector<std::byte> bytes;
    MemoryType type;
    uint64_t generation = 0; ///< Bumped by every call, stub or grow: where the memory may have moved to.
};

/// A Pointer value: an address into a memory of one generation, or 0.
struct Pointer
{
    std::optional<uint32_t> memory; ///< Its memory; none for the null pointer a select left.
    uint64_t generation = 0;        ///< The memory's generation it was formed in.
    uint64_t offset = 0;            ///< Its offset into the memory.
    /// Whether an access through it may land in the guard past the end, and fault there.
    isoline::compiler::FaultMode faultMode = isoline::compiler::FaultMode::CannotFault;
    /// Where it may fault: how far from the memory's base its strategy keeps every access, the guard
    /// included; IndexOnly's is the size its index was checked against plus the guard, Elided's the
    /// reservation (or the maximum) plus the guard.
    uint64_t reach = 0;
    /// A guard-page guard's index, as its select left it: what a clampAddress of it takes.
    std::optional<uint64_t> index {};
};

/// A small interpreter of the intermediate representation, for the shapes Program translates to: every
/// access through a pointer must address its memory's current generation, in bounds, and under
/// Speculation::Mispredicted every non-null pointer must still be in bounds: a removed check that left
/// a guest-chosen address unclamped reads past the end there.
class Evaluator
{
    using Instruction = intermediate::Instruction;

  public:
    /// @param layout The guard layout the function relies on; none in explicit mode.
    /// @param spectre The guard the function was compiled with: under Enabled a mispredicted access stays
    ///        within its strategy's reach too.
    Evaluator(Function const& function,
              std::vector<EvaluatedMemory> memories,
              Speculation speculation,
              std::optional<isoline::runtime::MemoryLayout> layout = std::nullopt,
              SpectreGuard spectre = SpectreGuard::Enabled):
        _function { function },
        _memories { std::move(memories) },
        _speculation { speculation },
        _layout { layout },
        _spectre { spectre },
        _bits(function.valueCount(), 0),
        _pointers(function.valueCount())
    {
    }

    /// Runs the function on @p arguments.
    Outcome run(std::span<uint64_t const> arguments)
    {
        auto const parameters = _function.operands(_function.block(BlockId { 0 }).parameters);
        REQUIRE(parameters.size() == arguments.size());
        for (auto const position: std::views::iota(std::size_t { 0 }, parameters.size()))
            _bits[std::to_underlying(parameters[position])] = arguments[position];
        auto block = BlockId { 0 };
        for ([[maybe_unused]] auto const step: std::views::iota(0, 1'000))
        {
            auto next = std::optional<BlockId> {};
            for (auto const index: _function.block(block).instructions)
            {
                auto const& instruction = _function.instruction(index);
                if (instruction.operation == Operation::Removed)
                    continue;
                auto ended = execute(instruction, next);
                if (ended)
                    return *ended;
                if (next)
                    break;
            }
            REQUIRE(next.has_value());
            block = *next;
        }
        FAIL("the evaluation did not end");
        return {};
    }

  private:
    [[nodiscard]] uint64_t bitsOf(ValueId value) const { return _bits[std::to_underlying(value)]; }

    void define(Instruction const& instruction, uint64_t bits)
    {
        _bits[std::to_underlying(_function.operands(instruction.results)[0])] = bits;
    }

    void definePointer(Instruction const& instruction, Pointer pointer)
    {
        _pointers[std::to_underlying(_function.operands(instruction.results)[0])] = pointer;
    }

    [[nodiscard]] Pointer pointerOf(ValueId value) const { return _pointers[std::to_underlying(value)]; }

    void movesEveryMemory()
    {
        for (auto& memory: _memories)
            ++memory.generation;
    }

    void passTo(intermediate::BranchTarget const& target, std::optional<BlockId>& next)
    {
        auto const parameters = _function.operands(_function.block(target.block).parameters);
        auto const arguments = _function.operands(target.arguments);
        auto bits = std::vector<uint64_t> {};
        auto pointers = std::vector<Pointer> {};
        for (auto const argument: arguments)
        {
            bits.push_back(bitsOf(argument));
            pointers.push_back(pointerOf(argument));
        }
        for (auto const position: std::views::iota(std::size_t { 0 }, parameters.size()))
        {
            _bits[std::to_underlying(parameters[position])] = bits[position];
            _pointers[std::to_underlying(parameters[position])] = pointers[position];
        }
        next = target.block;
    }

    /// Executes @p instruction; @return how the function ended, if it did here.
    std::optional<Outcome> execute(Instruction const& instruction, std::optional<BlockId>& next)
    {
        auto const operands = _function.operands(instruction.operands);
        auto const immediates = _function.immediates(instruction.immediates);
        auto const trapped = [&](TrapCode code) -> std::optional<Outcome> {
            if (_speculation == Speculation::Mispredicted)
                return std::nullopt;
            return Outcome { .trap = code };
        };
        switch (instruction.operation)
        {
            case Operation::I32Const: define(instruction, immediates[0] & 0xFFFF'FFFF); return {};
            case Operation::I64Const: define(instruction, immediates[0]); return {};
            case Operation::I64Add: define(instruction, bitsOf(operands[0]) + bitsOf(operands[1])); return {};
            case Operation::I64DivU:
                if (bitsOf(operands[1]) == 0)
                    return trapped(TrapCode::IntegerDivideByZero);
                define(instruction, bitsOf(operands[0]) / bitsOf(operands[1]));
                return {};
            case Operation::I32WrapI64: define(instruction, bitsOf(operands[0]) & 0xFFFF'FFFF); return {};
            case Operation::I64ExtendI32U: define(instruction, bitsOf(operands[0]) & 0xFFFF'FFFF); return {};
            case Operation::LoadContext:
                switch (static_cast<ContextValue>(immediates[0]))
                {
                    case ContextValue::StepCountdown: define(instruction, 1'000'000); return {};
                    case ContextValue::Memory0Base:
                        definePointer(instruction,
                                      Pointer { .memory = 0, .generation = _memories[0].generation });
                        return {};
                    case ContextValue::Memory0Bound:
                        define(instruction, _memories[0].bytes.size());
                        return {};
                    default: FAIL("an unexpected context value"); return {};
                }
            case Operation::MemoryBase: {
                auto const memory = static_cast<uint32_t>(immediates[0]);
                definePointer(instruction,
                              Pointer { .memory = memory, .generation = _memories[memory].generation });
                return {};
            }
            case Operation::MemoryBound:
                define(instruction, _memories[static_cast<std::size_t>(immediates[0])].bytes.size());
                return {};
            case Operation::StoreContext:
            case Operation::TrapCountdown:
            case Operation::PollStored:
            case Operation::EnterFrame:
            case Operation::LeaveFrame: return {};
            case Operation::Poll: define(instruction, bitsOf(operands[0])); return {};
            case Operation::CheckMemory: {
                auto const memory = static_cast<uint32_t>(immediates[0]);
                auto const base = pointerOf(operands[1]);
                REQUIRE(base.memory == std::optional { memory });
                CHECK(base.generation == _memories[memory].generation); // a base from before a move
                auto const effective = guardMemoryAccess(_function.typeOf(operands[0]),
                                                         bitsOf(operands[0]),
                                                         immediates[1],
                                                         immediates[2],
                                                         bitsOf(operands[2]));
                if (!effective)
                {
                    definePointer(instruction, Pointer {});
                    return trapped(TrapCode::OutOfBoundsMemoryAccess);
                }
                definePointer(
                    instruction,
                    Pointer { .memory = memory, .generation = base.generation, .offset = *effective });
                return {};
            }
            case Operation::CheckMemoryContained: {
                // checkMemory's compare and trap, but no select: mispredicted past the trap, the access
                // reaches base + index + offset, which must lie within the reservation and its guard (the
                // maximum's, were it larger), the reach no select keeps it in.
                auto const memory = static_cast<uint32_t>(immediates[0]);
                auto const base = pointerOf(operands[1]);
                REQUIRE(base.memory == std::optional { memory });
                CHECK(base.generation == _memories[memory].generation);
                REQUIRE(_layout.has_value());
                // A 32-bit memory's only (the verifier): its index is the low word.
                auto const index = bitsOf(operands[0]) & 0xFFFF'FFFF;
                if (auto const effective = guardMemoryAccess(_function.typeOf(operands[0]),
                                                             index,
                                                             immediates[1],
                                                             immediates[2],
                                                             bitsOf(operands[2])))
                {
                    definePointer(
                        instruction,
                        Pointer { .memory = memory, .generation = base.generation, .offset = *effective });
                    return {};
                }
                auto const maximum =
                    *_memories[memory].type.limits.max << _memories[memory].type.pageSizeLog2;
                definePointer(
                    instruction,
                    Pointer { .memory = memory,
                              .generation = base.generation,
                              .offset = index + immediates[1],
                              .faultMode = isoline::compiler::FaultMode::MayFault,
                              .reach = std::max(_layout->reservationBytes, maximum) + _layout->guardBytes });
                return trapped(TrapCode::OutOfBoundsMemoryAccess);
            }
            case Operation::ClampAddress: {
                // The dominating guard's selected index at its own offset: an index below the size that guard
                // compared it with, or 0 where it trapped (only ever mispredicted).
                auto const memory = static_cast<uint32_t>(immediates[0]);
                auto const base = pointerOf(operands[1]);
                auto const dominating = pointerOf(operands[2]);
                REQUIRE(base.memory == std::optional { memory });
                REQUIRE(dominating.memory == std::optional { memory });
                REQUIRE(dominating.index.has_value());
                auto pointer = dominating;
                pointer.generation = base.generation;
                pointer.offset = *dominating.index + immediates[1];
                definePointer(instruction, pointer);
                return {};
            }
            case Operation::CheckMemoryIndex:
            case Operation::UnguardedAddress: {
                auto const memory = static_cast<uint32_t>(immediates[0]);
                auto const base = pointerOf(operands[1]);
                REQUIRE(base.memory == std::optional { memory });
                CHECK(base.generation == _memories[memory].generation);
                REQUIRE(_layout.has_value());
                auto const index = bitsOf(operands[0]) & 0xFFFF'FFFF;
                auto const checks = instruction.operation == Operation::CheckMemoryIndex;
                // The strategy's reach: an index guard keeps the index below the size it was compared with;
                // unguardedAddress relies on the reservation where the layout elides (it covers 2^32), and
                // otherwise stands for a dominated index check, whose index was below the size.
                auto const maximum =
                    *_memories[memory].type.limits.max << _memories[memory].type.pageSizeLog2;
                auto const elides = _layout->reservationBytes >= (uint64_t { 1 } << 32U);
                auto const reach = !checks && elides
                                       ? std::max(_layout->reservationBytes, maximum) + _layout->guardBytes
                                       : _memories[memory].bytes.size() + _layout->guardBytes;
                auto pointer = Pointer { .memory = memory,
                                         .generation = base.generation,
                                         .offset = index + immediates[1],
                                         .faultMode = isoline::compiler::FaultMode::MayFault,
                                         .reach = reach,
                                         .index = index };
                if (checks
                    && !isoline::compiler::intermediate::guardMemoryIndex(
                        bitsOf(operands[0]), immediates[1], bitsOf(operands[2])))
                {
                    // Past the end: it traps; mispredicted past the trap, its select leaves the index 0, and
                    // the access reads base + offset, within the guard. Without the select, nothing.
                    if (_spectre == SpectreGuard::Enabled)
                    {
                        pointer.index = 0;
                        pointer.offset = immediates[1];
                        definePointer(instruction, pointer);
                    }
                    else
                        definePointer(instruction, Pointer {});
                    return trapped(TrapCode::OutOfBoundsMemoryAccess);
                }
                definePointer(instruction, pointer);
                return {};
            }
            case Operation::GuardAddress: {
                auto pointer = pointerOf(operands[0]);
                if (pointer.memory)
                    pointer.offset += immediates[0];
                definePointer(instruction, pointer);
                return {};
            }
            case Operation::InBoundsAddress: {
                auto const memory = static_cast<uint32_t>(immediates[0]);
                auto const base = pointerOf(operands[0]);
                REQUIRE(base.memory == std::optional { memory });
                definePointer(
                    instruction,
                    Pointer { .memory = memory, .generation = base.generation, .offset = immediates[1] });
                return {};
            }
            case Operation::Load: return load(instruction, operands, immediates);
            case Operation::Store: return store(operands, immediates);
            case Operation::CallStub: {
                REQUIRE(immediates[0] == std::to_underlying(RuntimeStub::MemoryGrow));
                REQUIRE(operands.size() == 2);
                auto& memory = _memories[static_cast<std::size_t>(bitsOf(operands[0]))];
                auto const pageBytes = uint64_t { 1 } << memory.type.pageSizeLog2;
                auto const pages = memory.bytes.size() / pageBytes;
                auto const delta = bitsOf(operands[1]);
                auto result = All;
                if (delta <= *memory.type.limits.max - pages)
                {
                    memory.bytes.resize(memory.bytes.size() + (delta * pageBytes));
                    result = pages;
                }
                movesEveryMemory(); // a stub may move any memory, granted or not
                define(instruction, result);
                return {};
            }
            case Operation::Call: movesEveryMemory(); return {};
            case Operation::TrapIf:
                if (bitsOf(operands[0]) != 0)
                    return trapped(static_cast<TrapCode>(immediates[0]));
                return {};
            case Operation::Trap:
                if (_speculation == Speculation::Mispredicted)
                    return Outcome { .trap = TrapCode::Unreachable };
                return Outcome { .trap = static_cast<TrapCode>(immediates[0]) };
            case Operation::Jump:
            case Operation::Branch: {
                auto const targets = _function.targets(instruction);
                if (instruction.operation == Operation::Jump || bitsOf(operands[0]) != 0)
                    passTo(targets[0], next);
                else
                    passTo(targets[1], next);
                return {};
            }
            case Operation::Switch: {
                // The fallback first, then one target per index below their count.
                auto const targets = _function.targets(instruction);
                auto const index = bitsOf(operands[0]);
                passTo(index < targets.size() - 1 ? targets[1 + index] : targets[0], next);
                return {};
            }
            case Operation::Return: return Outcome { .trap = std::nullopt, .value = bitsOf(operands[0]) };
            default:
                FAIL("the evaluator has no case for " << intermediate::nameOf(instruction.operation));
                return {};
        }
    }

    std::optional<Outcome> load(Instruction const& instruction,
                                std::span<ValueId const> operands,
                                std::span<uint64_t const> immediates)
    {
        auto const pointer = pointerOf(operands[0]);
        auto const size = immediates[1];
        if (!pointer.memory)
        {
            // Only where a mispredicted check left its select's 0: the access reads near address 0.
            CHECK(_speculation == Speculation::Mispredicted);
            define(instruction, 0);
            return {};
        }
        auto const& memory = _memories[*pointer.memory];
        INFO("load of " << size << " bytes at " << pointer.offset << " of memory " << *pointer.memory << " ("
                        << memory.bytes.size() << " bytes)");
        // The sandbox: never a stale base, never a byte past the end, even under misprediction.
        REQUIRE(pointer.generation == memory.generation);
        if (pointer.faultMode == isoline::compiler::FaultMode::MayFault
            && (pointer.offset > memory.bytes.size() || size > memory.bytes.size() - pointer.offset))
        {
            // Past the end: an access lies within its strategy's reach and faults in the guard there; a
            // retired one traps, a mispredicted one reads nothing. Only a mispredicted access past a
            // dominating index check the Spectre guard was disabled for may leave the reach.
            if (_speculation == Speculation::Architectural || _spectre == SpectreGuard::Enabled)
                REQUIRE(pointer.offset + size <= pointer.reach);
            if (_speculation == Speculation::Mispredicted)
            {
                define(instruction, 0);
                return {};
            }
            return Outcome { .trap = TrapCode::OutOfBoundsMemoryAccess };
        }
        REQUIRE(pointer.offset <= memory.bytes.size());
        REQUIRE(size <= memory.bytes.size() - pointer.offset);
        auto bits = uint64_t { 0 };
        for (auto const position: std::views::iota(uint64_t { 0 }, size))
            bits |= uint64_t { std::to_integer<uint8_t>(memory.bytes[pointer.offset + position]) }
                    << (8 * position);
        CHECK(immediates[2] == std::to_underlying(Extension::Zero));
        define(instruction, bits);
        return {};
    }

    /// A Store of StoredPattern (StepKind::Store): in bounds, as load() holds it, under misprediction too,
    /// where it writes nothing, as a store that never retires.
    std::optional<Outcome> store(std::span<ValueId const> operands, std::span<uint64_t const> immediates)
    {
        auto const pointer = pointerOf(operands[0]);
        auto const size = immediates[1];
        CHECK(bitsOf(operands[1]) == StoredPattern);
        if (!pointer.memory)
        {
            CHECK(_speculation == Speculation::Mispredicted);
            return {};
        }
        auto& memory = _memories[*pointer.memory];
        INFO("store of " << size << " bytes at " << pointer.offset << " of memory " << *pointer.memory << " ("
                         << memory.bytes.size() << " bytes)");
        REQUIRE(pointer.generation == memory.generation);
        if (pointer.offset > memory.bytes.size() || size > memory.bytes.size() - pointer.offset)
        {
            // Only mispredicted, and only through a pointer that may leave the memory, within its reach.
            REQUIRE(_speculation == Speculation::Mispredicted);
            REQUIRE(pointer.faultMode == isoline::compiler::FaultMode::MayFault);
            REQUIRE(pointer.offset + size <= pointer.reach);
            return {};
        }
        if (_speculation == Speculation::Mispredicted)
            return {};
        for (auto const position: std::views::iota(uint64_t { 0 }, size))
            memory.bytes[pointer.offset + position] = static_cast<std::byte>(StoredPattern >> (8 * position));
        return {};
    }

    Function const& _function;
    std::vector<EvaluatedMemory> _memories;
    Speculation _speculation;
    std::optional<isoline::runtime::MemoryLayout> _layout; ///< The guard layout; none in explicit mode.
    SpectreGuard _spectre;                                 ///< The guard the function was compiled with.
    std::vector<uint64_t> _bits;
    std::vector<Pointer> _pointers;
};

// --- The reference ------------------------------------------------------------------------------------

/// A program instantiated on a fresh store, run by the reference interpreter, its memories filled with
/// a pattern first.
class Reference
{
  public:
    explicit Reference(Program const& program): Reference { program.module() } {}

    /// @p builder's module, whose function 0 returns an i64.
    explicit Reference(ModuleBuilder const& builder):
        _store { isoline::runtime::StoreLimits {},
                 isoline::runtime::StoreServices { .allocator = _allocator, .pollObserver = nullptr } }
    {
        auto validated = isoline::validate::ValidatedModule::load(
            builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(validated.has_value());
        auto const address = isoline::runtime::instantiate(_store, _interpreter, std::move(*validated), {});
        REQUIRE(address.has_value());
        _address = *address;
        for (auto const memory: _store.moduleInstance(_address).memories)
        {
            auto const bytes = _store.memory(memory).bytes();
            for (auto const position: std::views::iota(std::size_t { 0 }, bytes.size()))
                bytes[position] = static_cast<std::byte>(((position * 131U) + 17U) & 0xFFU);
        }
    }

    /// The memories as they are now, for an evaluator.
    [[nodiscard]] std::vector<EvaluatedMemory> memories() const
    {
        auto copies = std::vector<EvaluatedMemory> {};
        for (auto const memory: _store.moduleInstance(_address).memories)
        {
            auto const& instance = _store.memory(memory);
            copies.push_back(EvaluatedMemory { .bytes = { instance.bytes().begin(), instance.bytes().end() },
                                               .type = instance.type });
        }
        return copies;
    }

    /// Runs function 0 on @p arguments.
    Outcome run(AddressType type, std::span<uint64_t const> arguments)
    {
        auto values = std::vector<isoline::runtime::Value> {};
        for (auto const argument: arguments)
            if (type == AddressType::I64)
                values.emplace_back(isoline::runtime::I64 { argument });
            else
                values.emplace_back(isoline::runtime::I32 { static_cast<uint32_t>(argument) });
        auto results = std::vector<isoline::runtime::Value>(1);
        auto const function = _store.moduleInstance(_address).functions.at(0);
        auto const ended = isoline::runtime::invokeChecked(_store, _interpreter, function, values, results);
        if (!ended.outcome)
        {
            REQUIRE(std::holds_alternative<isoline::runtime::Trap>(ended.outcome.error()));
            return Outcome { .trap = std::get<isoline::runtime::Trap>(ended.outcome.error()).code };
        }
        return Outcome { .trap = std::nullopt, .value = std::get<isoline::runtime::I64>(results[0]).bits };
    }

  private:
    isoline::runtime::HeapMemoryAllocator _allocator;
    isoline::runtime::Store _store;
    isoline::reference::ReferenceInterpreter _interpreter;
    uint32_t _address = 0;
};

/// The indices worth running @p program on: the edges of its first memory and of the address type.
std::vector<uint64_t> indicesOf(Program const& program)
{
    auto const bytes = program.memories.front().limits.min << program.memories.front().pageSizeLog2;
    auto indices = std::vector<uint64_t> { 0, 1, 3, 4, 7, 8, bytes - 1, bytes, bytes + 1 };
    for (auto const size: { 1U, 2U, 4U, 8U })
        indices.push_back(bytes - size);
    // Each access's own edge: the last index it reaches in bounds, and the first past it.
    for (auto const& step: program.steps)
        if ((step.kind == StepKind::Load || step.kind == StepKind::Store) && step.offset + step.size <= bytes)
            indices.insert(indices.end(),
                           { bytes - step.offset - step.size, bytes - step.offset - step.size + 1 });
    if (program.addressType() == AddressType::I64)
        indices.insert(indices.end(),
                       { All, All - 3, All - 7, uint64_t { 1 } << 63U, uint64_t { 1 } << 32U });
    else
        indices.insert(indices.end(), { 0xFFFF'FFFF, 0xFFFF'FFFC, 0xFFFF'FFF8, 0x8000'0000 });
    if (program.addressType() == AddressType::I32)
        for (auto& index: indices)
            index &= 0xFFFF'FFFF;
    return indices;
}

/// Runs @p program in both Spectre modes against the reference on every index of indicesOf(): the same
/// outcome architecturally, and every access in bounds when every check is mispredicted.
/// @return The checks the passes eliminated, by statistic, summed over both modes.
PassStatistics differential(Program const& program,
                            std::optional<isoline::runtime::MemoryLayout> layout = std::nullopt,
                            StoreFaultAtomicity atomicity = StoreFaultAtomicity::AllOrNothing)
{
    auto totals = PassStatistics {};
    // One instance for every run: each evaluator starts from the memories as the reference holds them then,
    // grown by earlier runs or not, so both sides start alike.
    auto reference = Reference { program };
    for (auto const spectre: { SpectreGuard::Disabled, SpectreGuard::Enabled })
    {
        auto const optimized = optimize(program.module(), spectre, PassTable, layout, atomicity);
        INFO(optimized.translated->text());
        for (auto const statistic: { PassStatistic::ChecksProvedByMinimum,
                                     PassStatistic::ChecksSharingDominatingAddress,
                                     PassStatistic::ChecksMovedFromDominatingAddress,
                                     PassStatistic::IndexChecksProvedByDominator })
            totals.add(statistic, optimized.counted(statistic));
        for (auto const index: indicesOf(program))
        {
            INFO("index " << index);
            auto const arguments = std::array { index, uint64_t { 0 } };
            auto architectural = Evaluator {
                optimized.function(), reference.memories(), Speculation::Architectural, layout, spectre
            };
            auto mispredicted = Evaluator {
                optimized.function(), reference.memories(), Speculation::Mispredicted, layout, spectre
            };
            CHECK(architectural.run(arguments) == reference.run(program.addressType(), arguments));
            std::ignore = mispredicted.run(arguments);
        }
    }
    return totals;
}

/// A fixed sequence of 64-bit words (splitmix64), the same on every host and run: the programs are data,
/// not samples.
class SplitMix
{
  public:
    /// Starts the sequence at @p state.
    explicit SplitMix(uint64_t state) noexcept: _state { state } {}

    /// The next word.
    uint64_t operator()() noexcept
    {
        _state += 0x9E37'79B9'7F4A'7C15ULL;
        auto mix = _state;
        mix = (mix ^ (mix >> 30U)) * 0xBF58'476D'1CE4'E5B9ULL;
        mix = (mix ^ (mix >> 27U)) * 0x94D0'49BB'1331'11EBULL;
        return mix ^ (mix >> 31U);
    }

  private:
    uint64_t _state; ///< The generator's state.
};

} // namespace

TEST_CASE("BoundsChecks.constantBelowMinimumIsElided")
{
    // Rule (a): a constant index whose access ends within the memory's declared minimum needs no check, in
    // either mode, and the verifier holds the in-bounds address to that minimum.
    SECTION("one page: i32.load at 100 and at 65'532 elided, at 65'533 kept")
    {
        for (auto const spectre: { SpectreGuard::Disabled, SpectreGuard::Enabled })
            for (auto const& [index, elided]: std::array {
                     std::pair { 100, true }, std::pair { 65'532, true }, std::pair { 65'533, false } })
            {
                INFO("index " << index);
                auto const program =
                    Program { .memories = { memoryOf(1) }, .steps = { constantLoadOf(index, 0, 4) } };
                auto const optimized = optimize(program.module(), spectre);
                CHECK(optimized.countOf(Operation::CheckMemory) == (elided ? 0U : 1U));
                CHECK(optimized.countOf(Operation::InBoundsAddress) == (elided ? 1U : 0U));
                CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == (elided ? 1U : 0U));
            }
    }
    SECTION("the offset counts: an index of 0 at offset 65'533 is kept")
    {
        auto const program =
            Program { .memories = { memoryOf(1) }, .steps = { constantLoadOf(0, 65'533, 4) } };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 1);
        CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == 0);
    }
    SECTION("an imported memory: its declared minimum bounds the one it is bound to from below")
    {
        auto builder = ModuleBuilder {};
        builder
            .importMemory(
                "host", "memory", Limits { .min = 1, .max = std::nullopt, .addressType = AddressType::I32 })
            .type(FuncType { .params = {}, .results = { isoline::binary::I64 } })
            .function(0, {}, code({ isoline::binary::testing::i32Const(16), { 0x29 }, memargOf(0, 0) }));
        auto const optimized = optimize(builder, SpectreGuard::Enabled);
        CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == 1);
        CHECK(optimized.countOf(Operation::CheckMemory) == 0);
    }
    SECTION("a memory of no pages: nothing is elided")
    {
        auto const program = Program { .memories = { memoryOf(0) }, .steps = { constantLoadOf(0, 0, 1) } };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 1);
    }
    SECTION("custom page sizes: a memory of five 1-byte pages holds an i32 at 1, not at 2")
    {
        for (auto const& [index, elided]: std::array { std::pair { 1, true }, std::pair { 2, false } })
        {
            INFO("index " << index);
            auto const program =
                Program { .memories = { memoryOf(5, 0) }, .steps = { constantLoadOf(index, 0, 4) } };
            auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
            CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == (elided ? 1U : 0U));
            std::ignore = differential(program);
        }
    }
    SECTION("the verifier holds an in-bounds address to the minimum it is given")
    {
        auto const program = Program { .memories = { memoryOf(1) }, .steps = { constantLoadOf(100, 0, 4) } };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        REQUIRE(optimized.countOf(Operation::InBoundsAddress) == 1);
        CHECK(verify(optimized.function(), optimized.minimums).has_value());
        auto const smaller = std::array { uint64_t { 103 } };
        auto const refused = verify(optimized.function(), smaller);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == intermediate::VerifierErrorCode::UnguardedAddress);
        auto const none = verify(optimized.function());
        REQUIRE_FALSE(none.has_value());
        CHECK(none.error().code == intermediate::VerifierErrorCode::UnguardedAddress);
    }
}

TEST_CASE("BoundsChecks.dominatingWiderCheckElides")
{
    // Rule (b), Spectre off: an i64.load at index i dominates an i32.load at i + 4 and an i32.load at i: both
    // checks go. The first is moved from the dominating address by guardAddress, the second shares it.
    auto const program =
        Program { .memories = { memoryOf(1) }, .steps = { loadOf(0, 8), loadOf(4, 4), loadOf(0, 4) } };
    auto const optimized = optimize(program.module(), SpectreGuard::Disabled);
    CHECK(optimized.countOf(Operation::CheckMemory) == 1);
    CHECK(optimized.countOf(Operation::GuardAddress) == 1);
    CHECK(optimized.counted(PassStatistic::ChecksMovedFromDominatingAddress) == 1);
    CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 1);
    CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == 0);
    auto const totals = differential(program);
    CHECK(totals.count(PassStatistic::ChecksMovedFromDominatingAddress) == 2);
}

TEST_CASE("BoundsChecks.spectreKeepsTheClampWhenEliding")
{
    // Spectre on: the dominated check becomes guardAddress of the dominating check's address. Its trap
    // branch is gone (one trap site left), its clamp is the dominating check's select, which guardAddress
    // keeps (0 stays 0): under misprediction of every check, every access still reads in bounds, on every
    // GuardEdges row (Evaluator's Mispredicted run), and architecturally it ends as the reference does.
    auto const program = Program { .memories = { memoryOf(1) }, .steps = { loadOf(0, 8), loadOf(4, 4) } };
    auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
    REQUIRE(optimized.countOf(Operation::CheckMemory) == 1);
    REQUIRE(optimized.countOf(Operation::GuardAddress) == 1);
    CHECK(optimized.counted(PassStatistic::ChecksMovedFromDominatingAddress) == 1);
    // The guardAddress moves the checked address, the one the select clamps, and the load takes it.
    auto const& function = optimized.function();
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.block(BlockId { block }).instructions)
        {
            auto const& instruction = function.instruction(index);
            if (instruction.operation != Operation::GuardAddress)
                continue;
            CHECK(function.immediates(instruction.immediates)[0] == 4);
            auto const moved = function.operands(instruction.operands)[0];
            auto const defining = std::ranges::find_if(
                std::views::iota(uint32_t { 0 }, function.instructionCount()), [&](uint32_t candidate) {
                    auto const& other = function.instruction(candidate);
                    return other.operation == Operation::CheckMemory
                           && function.operands(other.results)[0] == moved;
                });
            CHECK(defining != std::views::iota(uint32_t { 0 }, function.instructionCount()).end());
        }
    for (auto const& edge: MemoryGuardEdges)
    {
        INFO("edge index " << edge.index << " offset " << edge.offset << " size " << edge.size << " bound "
                           << edge.bound);
        auto const isI64 = edge.indexType == Type::I64;
        auto const fitsMemarg = isI64 || edge.offset <= 0xFFFF'FFFF;
        if (!fitsMemarg)
            continue;
        // The memory is the row's bound: 64 KiB pages where it is a whole number of them, 1-byte pages else.
        auto const pageSizeLog2 = edge.bound % PageBytes == 0 && edge.bound != 0 ? 16 : 0;
        auto const pages = edge.bound >> pageSizeLog2;
        auto const type = isI64 ? AddressType::I64 : AddressType::I32;
        // The row's access dominates a narrower one inside it, and the same constant index loads too.
        auto steps = std::vector<Step> { loadOf(edge.offset, edge.size) };
        auto const narrowOffset = edge.offset + (edge.size / 2);
        auto const hasNarrow = edge.size > 1 && (isI64 || narrowOffset <= 0xFFFF'FFFF);
        if (hasNarrow)
            steps.push_back(loadOf(narrowOffset, edge.size / 2));
        steps.push_back(loadOf(edge.offset, edge.size));
        steps.push_back(constantLoadOf(edge.index, edge.offset, edge.size));
        auto const edgeProgram =
            Program { .memories = { memoryOf(pages, static_cast<uint8_t>(pageSizeLog2), type) },
                      .steps = steps };
        auto const totals = differential(edgeProgram);
        // A memory64 access whose static end alone passes 2^64 translates to a trap, and what follows it to
        // nothing: no check is left to elide.
        if (!isoline::compiler::intermediate::staticEndOverflows(edge.offset, edge.size))
        {
            CHECK(totals.count(PassStatistic::ChecksSharingDominatingAddress) == 2);
            CHECK(totals.count(PassStatistic::ChecksMovedFromDominatingAddress) == (hasNarrow ? 2U : 0U));
        }
        // Run on the row's own index too.
        auto reference = Reference { edgeProgram };
        auto const index = isI64 ? edge.index : edge.index & 0xFFFF'FFFF;
        auto const arguments = std::array { index, uint64_t { 0 } };
        auto const edgeOptimized = optimize(edgeProgram.module(), SpectreGuard::Enabled);
        auto architectural =
            Evaluator { edgeOptimized.function(), reference.memories(), Speculation::Architectural };
        auto mispredicted =
            Evaluator { edgeOptimized.function(), reference.memories(), Speculation::Mispredicted };
        CHECK(architectural.run(arguments) == reference.run(type, arguments));
        std::ignore = mispredicted.run(arguments);
    }
}

TEST_CASE("BoundsChecks.narrowerDominatorDoesNotElide")
{
    // A dominating check proves only the bytes it covers: a narrower one, one ending earlier, or one starting
    // later than the dominated access (guardAddress moves an address forward only) proves nothing. A trap
    // site between them (Divide) keeps the first from being widened over the second.
    auto const divide = Step { .kind = StepKind::Divide };
    for (auto const& steps: { std::vector { loadOf(0, 1), divide, loadOf(0, 4) },
                              std::vector { loadOf(0, 4), divide, loadOf(2, 4) },
                              std::vector { loadOf(4, 4), divide, loadOf(0, 4) } })
    {
        auto const program = Program { .memories = { memoryOf(1) }, .steps = steps };
        INFO("first " << steps[0].offset << "+" << steps[0].size << ", then " << steps[2].offset << "+"
                      << steps[2].size);
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 2);
        CHECK(optimized.counted(PassStatistic::ChecksWidened) == 0);
        CHECK(optimized.countOf(Operation::GuardAddress) == 0);
        auto const totals = differential(program);
        CHECK(totals.count(PassStatistic::ChecksMovedFromDominatingAddress) == 0);
        CHECK(totals.count(PassStatistic::ChecksSharingDominatingAddress) == 0);
    }
}

TEST_CASE("BoundsChecks.everyUncoveredCheckIsAFact")
{
    // A kept check proves its own bytes for what it dominates, whether or not it reaches as far as the checks
    // before it, and a check is elided by any fact in scope that covers it, not only the newest: an access
    // under a wider one that ends further (a load, then a store to the same field of a struct past it), and
    // one under an older fact than the newest. Trap sites between them (Divide) keep the windows apart.
    auto const divide = Step { .kind = StepKind::Divide };
    struct Row
    {
        std::string_view name;   ///< What it pins.
        std::vector<Step> steps; ///< The accesses.
        uint32_t shared = 0;     ///< The checks that share a dominating address.
        uint32_t moved = 0;      ///< The checks moved from one.
    };
    for (auto const& row: { Row { .name = "a check ending before the one in scope",
                                  .steps = { loadOf(16, 8), divide, loadOf(8, 4), divide, loadOf(8, 4) },
                                  .shared = 1 },
                            Row { .name = "an older fact under a newer one",
                                  .steps = { loadOf(0, 8), divide, loadOf(16, 4), divide, loadOf(4, 4) },
                                  .moved = 1 } })
    {
        INFO(row.name);
        auto const program = Program { .memories = { memoryOf(1) }, .steps = row.steps };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 2);
        CHECK(optimized.counted(PassStatistic::ChecksWidened) == 0);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == row.shared);
        CHECK(optimized.counted(PassStatistic::ChecksMovedFromDominatingAddress) == row.moved);
        std::ignore = differential(program);
    }
}

TEST_CASE("BoundsChecks.widensAWindowsChecksIntoItsFirst")
{
    // The checks of one index and memory with only loads between: the first is widened to all their bytes
    // (from the lowest offset to the furthest end), and the rest fall to rule (b). A first check past the
    // lowest offset becomes guardAddress of a widened check added before it. Another index, a trap site
    // between, or a span past MaximumCheckSpan widens nothing. Each runs against the reference on indices
    // that put every access in and out of bounds, the speculated path held within the memory.
    auto const divide = Step { .kind = StepKind::Divide };
    auto other = loadOf(4, 4);
    other.index = IndexSource::Second;
    struct Row
    {
        std::string_view name;
        std::vector<Step> steps;
        std::size_t checks; ///< The checkMemory left.
        std::size_t moves;  ///< The guardAddress left.
        uint64_t widened;   ///< PassStatistic::ChecksWidened.
    };
    for (auto const& row: std::vector<Row>({
             { "4+4, then 0+4", { loadOf(4, 4), loadOf(0, 4) }, 1, 1, 1 },
             { "0+1, then 0+4", { loadOf(0, 1), loadOf(0, 4) }, 1, 0, 1 },
             { "0+4, then 2+4", { loadOf(0, 4), loadOf(2, 4) }, 1, 1, 1 },
             { "8+4, 4+4, then 0+8", { loadOf(8, 4), loadOf(4, 4), loadOf(0, 8) }, 1, 2, 1 },
             { "0+8, then 0+4: covered already", { loadOf(0, 8), loadOf(0, 4) }, 1, 0, 0 },
             { "4+4, a trap site, then 0+4", { loadOf(4, 4), divide, loadOf(0, 4) }, 2, 0, 0 },
             { "4+4 of another index, then 0+4", { other, loadOf(0, 4) }, 2, 0, 0 },
             { "0+4, then 4093+4: past MaximumCheckSpan", { loadOf(0, 4), loadOf(4'093, 4) }, 2, 0, 0 },
             { "0+4, then 4092+4: at MaximumCheckSpan", { loadOf(0, 4), loadOf(4'092, 4) }, 1, 1, 1 },
         }))
    {
        INFO(row.name);
        auto const program = Program { .memories = { memoryOf(1) }, .steps = row.steps };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == row.checks);
        CHECK(optimized.countOf(Operation::GuardAddress) == row.moves);
        CHECK(optimized.counted(PassStatistic::ChecksWidened) == row.widened);
        std::ignore = differential(program);
    }
}

TEST_CASE("BoundsChecks.widensABlockAtExactCapacity")
{
    // Widening a window whose first check is past the lowest offset appends a check to the block's list. With
    // the list at exact capacity that append reallocates it, so a walk holding iterators into the list reads
    // freed memory: a store closes the window while the walk goes on past it. The function lives on
    // new/delete, not on a monotonic arena that never frees, so ASan sees such a read.
    auto& memory = *std::pmr::new_delete_resource();
    auto function = Function { memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    builder.switchTo(entry);
    auto const index = builder.addParameter(entry, Type::I32);
    auto const bound = builder.addParameter(entry, Type::I64);
    auto const base = builder.emit(
        Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
    auto checked = ValueId {};
    for (auto const offset: { uint64_t { 4 }, uint64_t { 0 } })
    {
        checked = builder.emit(Operation::CheckMemory,
                               std::array { Type::Pointer },
                               std::array { index, base, bound },
                               std::array<uint64_t, 3> { 0, offset, 4 })[0];
        std::ignore = builder.emit(Operation::Load,
                                   std::array { Type::I32 },
                                   std::array { checked },
                                   std::array<uint64_t, 4> { 0, 4, 0, std::to_underlying(Type::I32) });
    }
    std::ignore =
        builder.emit(Operation::Store, {}, std::array { checked, index }, std::array<uint64_t, 2> { 0, 4 });
    builder.ret({});
    auto& instructions = function.block(entry).instructions;
    instructions.shrink_to_fit();
    REQUIRE(instructions.capacity() == instructions.size());
    auto const anyModule = translateOf(Program { .memories = { memoryOf(1) }, .steps = {} }.module());
    auto const config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
    auto const cancellation = CompileCancellation {};
    auto const interruption = CancellationInterruption { cancellation };
    auto context = PassContext { .module = *anyModule->module,
                                 .config = config,
                                 .interruption = interruption,
                                 .memory = memory,
                                 .verification = Verification::AfterEachPass };
    REQUIRE(runPasses(function, context, rowOf(Pass::EliminateBoundsChecks)).has_value());
    CHECK(context.statistics.count(PassStatistic::ChecksWidened) == 1);
}

TEST_CASE("BoundsChecks.widensAcrossTheWindowsTrapCountdown")
{
    // A loop's trap sites each name the step countdown first (trapCountdown): one naming the countdown the
    // window's sites already name keeps the window open, since the widened check stores that same countdown
    // where it traps for a later one; another countdown closes it.
    struct Row
    {
        std::string_view name;
        bool isSameCountdown; ///< Whether both checks' sites name one countdown.
        uint64_t widened;     ///< PassStatistic::ChecksWidened.
        std::size_t checks;   ///< The checkMemory left.
    };
    for (auto const& row: std::to_array<Row>({
             { "one countdown", true, 1, 1 },
             { "two countdowns", false, 0, 2 },
         }))
    {
        INFO(row.name);
        auto& memory = *std::pmr::new_delete_resource();
        auto function = Function { memory };
        auto builder = Builder { function };
        auto const entry = builder.createBlock();
        builder.switchTo(entry);
        auto const index = builder.addParameter(entry, Type::I32);
        auto const bound = builder.addParameter(entry, Type::I64);
        auto const first = builder.addParameter(entry, Type::I64);
        auto const second = builder.addParameter(entry, Type::I64);
        auto const base = builder.emit(
            Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
        for (auto const& [offset, countdown]:
             { std::pair { uint64_t { 0 }, first },
               std::pair { uint64_t { 256 }, row.isSameCountdown ? first : second } })
        {
            std::ignore = builder.emit(Operation::TrapCountdown, {}, std::array { countdown }, {});
            auto const checked = builder.emit(Operation::CheckMemory,
                                              std::array { Type::Pointer },
                                              std::array { index, base, bound },
                                              std::array<uint64_t, 3> { 0, offset, 16 })[0];
            std::ignore = builder.emit(Operation::Load,
                                       std::array { Type::I64 },
                                       std::array { checked },
                                       std::array<uint64_t, 4> { 0, 8, 0, std::to_underlying(Type::I64) });
        }
        builder.ret({});
        auto const anyModule = translateOf(Program { .memories = { memoryOf(1) }, .steps = {} }.module());
        auto const config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
        auto const cancellation = CompileCancellation {};
        auto const interruption = CancellationInterruption { cancellation };
        auto context = PassContext { .module = *anyModule->module,
                                     .config = config,
                                     .interruption = interruption,
                                     .memory = memory,
                                     .verification = Verification::AfterEachPass };
        REQUIRE(runPasses(function, context, rowOf(Pass::EliminateBoundsChecks)).has_value());
        CHECK(context.statistics.count(PassStatistic::ChecksWidened) == row.widened);
        auto checks = std::size_t { 0 };
        for (auto const instruction: function.block(entry).instructions)
            if (function.instruction(instruction).operation == Operation::CheckMemory)
                ++checks;
        CHECK(checks == row.checks);
    }
}

TEST_CASE("BoundsChecks.neverAcrossSiblingsMemoriesOrIndices")
{
    // Rule (b) needs the same memory, the same SSA index, a dominating check, and nothing on any path
    // between that may grow or move a memory: a call, a stub (memory.grow among them) or a poll, whose
    // observer may run host code.
    auto const keptBoth = [](Program const& program) {
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 2);
        CHECK(optimized.counted(PassStatistic::ChecksMovedFromDominatingAddress) == 0);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 0);
        std::ignore = differential(program);
    };
    SECTION("another memory")
    {
        keptBoth(
            Program { .memories = { memoryOf(1), memoryOf(1) }, .steps = { loadOf(0, 8), loadOf(0, 4, 1) } });
    }
    SECTION("another memory between keeps the first one's proof")
    {
        auto const program =
            Program { .memories = { memoryOf(1), memoryOf(1) },
                      .steps = { loadOf(0, 8), loadOf(0, 8, 1), loadOf(0, 4), loadOf(0, 4, 1) } };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 2);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 2);
        std::ignore = differential(program);
    }
    SECTION("a fact past the lookup's reads is not found: kept")
    {
        // Five memories checked at one index, then the first again: the lookup reads the newest four facts
        // (FactsReadPerIndex), none of the first memory's, so the last check stays.
        auto steps = std::vector<Step> {};
        for (auto const memory: std::views::iota(uint32_t { 0 }, uint32_t { 5 }))
            steps.push_back(loadOf(0, 8, memory));
        steps.push_back(loadOf(0, 4, 0));
        auto const program = Program {
            .memories = { memoryOf(1), memoryOf(1), memoryOf(1), memoryOf(1), memoryOf(1) },
            .steps = steps,
        };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 6);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 0);
        std::ignore = differential(program);
    }
    SECTION("another SSA index")
    {
        auto second = loadOf(0, 4);
        second.index = IndexSource::Second;
        keptBoth(Program { .memories = { memoryOf(1) }, .steps = { loadOf(0, 8), second } });
    }
    SECTION("a memory.grow between: kept, its base may have moved")
    {
        keptBoth(Program { .memories = { memoryOf(1) },
                           .steps = { loadOf(0, 8), Step { .kind = StepKind::Grow }, loadOf(0, 4) } });
    }
    SECTION("a memory.grow of another memory between: kept, any stub may move any memory")
    {
        keptBoth(Program {
            .memories = { memoryOf(1), memoryOf(1) },
            .steps = { loadOf(0, 8), Step { .kind = StepKind::Grow, .memory = 1 }, loadOf(0, 4) } });
    }
    SECTION("a call between: kept")
    {
        keptBoth(Program { .memories = { memoryOf(1) },
                           .steps = { loadOf(0, 8), Step { .kind = StepKind::Call }, loadOf(0, 4) } });
    }
    SECTION("if/else siblings: neither dominates the other")
    {
        // (if (local.get 1) (then load i) (else load i)): two checks, neither elided.
        auto const load = code({ isoline::binary::testing::localGet(0), { 0x29 }, memargOf(0, 0), { 0x1A } });
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { isoline::binary::I32, isoline::binary::I32 }, .results = {} })
            .memory(memoryOf(1))
            .function(0,
                      {},
                      code({ isoline::binary::testing::localGet(1),
                             { 0x04, 0x40 },
                             load,
                             { 0x05 },
                             load,
                             { 0x0B } }));
        auto const optimized = optimize(builder, SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 2);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 0);
    }
    SECTION("a loop's back edge polls: a check before the loop proves nothing inside it")
    {
        // load i; (loop (load i) (br_if 0 (local.get 1))): the poll on the back edge may run an observer.
        auto const load = code({ isoline::binary::testing::localGet(0), { 0x29 }, memargOf(0, 0), { 0x1A } });
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { isoline::binary::I32, isoline::binary::I32 }, .results = {} })
            .memory(memoryOf(1))
            .function(0,
                      {},
                      code({ load,
                             isoline::binary::testing::loop(code({ load,
                                                                   isoline::binary::testing::localGet(1),
                                                                   isoline::binary::testing::brIf(0) })) }));
        auto const optimized = optimize(builder, SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 2);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 0);
    }
    SECTION("a dominating check in an enclosing block, no barrier between: elided")
    {
        // load i; (if (local.get 1) (then load i)): the then arm is dominated, and no poll or call is
        // between.
        auto const load = code({ isoline::binary::testing::localGet(0), { 0x29 }, memargOf(0, 0), { 0x1A } });
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { isoline::binary::I32, isoline::binary::I32 }, .results = {} })
            .memory(memoryOf(1))
            .function(
                0, {}, code({ load, isoline::binary::testing::localGet(1), { 0x04, 0x40 }, load, { 0x0B } }));
        auto const optimized = optimize(builder, SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 1);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 1);
    }
}

TEST_CASE("BoundsChecks.brTableEndsTheProofOnlyOnTheArmThatCalls")
{
    // load i; (br_table on the second parameter: arm 0 loads i, arm 1 calls and then loads i, the default
    // goes on); after the arms meet, load i. Arm 0 shares the first check's address; arm 1's check follows a
    // call, and the merge's follows a path through it: both kept.
    auto const load = code({ isoline::binary::testing::localGet(0), { 0x29 }, memargOf(0, 0) });
    auto const dropped = code({ load, isoline::binary::testing::drop() });
    auto builder = ModuleBuilder {};
    builder
        .type(FuncType { .params = { isoline::binary::I32, isoline::binary::I32 },
                         .results = { isoline::binary::I64 } })
        .type(FuncType {})
        .memory(memoryOf(1))
        .function(0,
                  {},
                  code({ dropped,
                         { 0x02, 0x40 }, // block $exit
                         { 0x02, 0x40 }, // block $calls
                         { 0x02, 0x40 }, // block $shares
                         isoline::binary::testing::localGet(1),
                         { 0x0E, 0x02, 0x00, 0x01, 0x02 }, // br_table $shares $calls $exit
                         { 0x0B },                         // end $shares
                         dropped,
                         isoline::binary::testing::br(1), // to $exit
                         { 0x0B },                        // end $calls
                         isoline::binary::testing::call(1),
                         dropped,
                         { 0x0B }, // end $exit
                         load }))
        .function(1, {}, code({ { 0x03, 0x40, 0x0B } })); // a loop: not a leaf, whose call keeps the context
    auto reference = Reference { builder };
    for (auto const spectre: { SpectreGuard::Disabled, SpectreGuard::Enabled })
    {
        auto const optimized = optimize(builder, spectre);
        INFO(optimized.translated->text());
        CHECK(optimized.countOf(Operation::Switch) == 1);
        CHECK(optimized.countOf(Operation::CheckMemory) == 3);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 1);
        for (auto const arm: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 2 }, uint64_t { 7 } })
            for (auto const index: { uint64_t { 0 }, uint64_t { 65'532 }, uint64_t { 65'533 } })
            {
                INFO("arm " << arm << " index " << index);
                auto const arguments = std::array { index, arm };
                auto architectural =
                    Evaluator { optimized.function(), reference.memories(), Speculation::Architectural };
                auto mispredicted =
                    Evaluator { optimized.function(), reference.memories(), Speculation::Mispredicted };
                CHECK(architectural.run(arguments) == reference.run(AddressType::I32, arguments));
                std::ignore = mispredicted.run(arguments);
            }
    }
}

TEST_CASE("BoundsChecks.memory64OverflowCheckKeptUnlessConstant")
{
    // A 64-bit memory's check also catches an end that wraps past 2^64. A variable index keeps it unless a
    // dominating check of a wider access already proved its end; a constant index is elided only when its
    // end, computed without wrapping, is within the minimum: one near 2^64 keeps its check.
    auto const memory = memoryOf(1, 16, AddressType::I64);
    SECTION("a variable index: kept alone, elided under a wider dominating check")
    {
        auto const alone = optimize(Program { .memories = { memory }, .steps = { loadOf(8, 8) } }.module(),
                                    SpectreGuard::Enabled);
        CHECK(alone.countOf(Operation::CheckMemory) == 1);
        auto const program =
            Program { .memories = { memory }, .steps = { loadOf(All - 15, 8), loadOf(All - 11, 4) } };
        auto const dominated = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(dominated.countOf(Operation::CheckMemory) == 1);
        CHECK(dominated.counted(PassStatistic::ChecksMovedFromDominatingAddress) == 1);
        std::ignore = differential(program);
    }
    SECTION("a constant index whose end wraps past 2^64: kept, and it traps")
    {
        for (auto const& [index, offset]: std::array { std::pair { All - 3, uint64_t { 8 } },
                                                       std::pair { uint64_t { 8 }, All - 3 },
                                                       std::pair { All, uint64_t { 1 } } })
        {
            INFO("index " << index << " offset " << offset);
            auto const program =
                Program { .memories = { memory }, .steps = { constantLoadOf(index, offset, 4) } };
            auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
            CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == 0);
            std::ignore = differential(program);
        }
    }
    SECTION("a constant index within the minimum: elided")
    {
        auto const program =
            Program { .memories = { memory }, .steps = { constantLoadOf(PageBytes - 8, 0, 8) } };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 0);
        CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == 1);
        std::ignore = differential(program);
    }
}

TEST_CASE("BoundsChecks.randomProgramsNearTheBounds")
{
    // Seeded programs of three to six steps near the edges of a memory: offsets at 0, near the size, near
    // 2^32 and (memory64) near 2^64; every width; constant and variable indices; a grow or a call between
    // now and then; one memory or two; 64 KiB or 1-byte pages. Each runs against the reference on the
    // indices at the edges (differential()), in both modes; the totals show every rule was taken.
    auto random = SplitMix { 0x15'01'1E'08 };
    auto const pick = [&](auto const& choices) {
        return choices[random() % choices.size()];
    };
    auto totals = PassStatistics {};
    for ([[maybe_unused]] auto const program: std::views::iota(0, 120))
    {
        auto const type = pick(std::array { AddressType::I32, AddressType::I64 });
        auto const pageSizeLog2 = pick(std::array<uint8_t, 2> { 16, 0 });
        auto const pages = pageSizeLog2 == 16 ? pick(std::array<uint64_t, 3> { 0, 1, 2 })
                                              : pick(std::array<uint64_t, 4> { 0, 5, 8, 64 });
        auto const memories = pick(std::array<uint32_t, 2> { 1, 2 });
        auto const bytes = pages << pageSizeLog2;
        auto offsets =
            std::vector<uint64_t> { 0, 1, 4, 7, bytes, bytes - 4, bytes - 8, 0xFFFF'FFFF, 0xFFFF'FFF8 };
        if (type == AddressType::I64)
            offsets.insert(offsets.end(), { All, All - 7, uint64_t { 1 } << 63U });
        auto generated = Program {};
        for ([[maybe_unused]] auto const memory: std::views::iota(uint32_t { 0 }, memories))
            generated.memories.push_back(memoryOf(pages, pageSizeLog2, type));
        for ([[maybe_unused]] auto const step: std::views::iota(0, 3 + static_cast<int>(random() % 4)))
        {
            auto const roll = random() % 12;
            if (roll == 0)
            {
                generated.steps.push_back(
                    Step { .kind = StepKind::Grow, .memory = static_cast<uint32_t>(random() % memories) });
                continue;
            }
            if (roll == 1)
            {
                generated.steps.push_back(Step { .kind = StepKind::Call });
                continue;
            }
            auto load = loadOf(pick(offsets),
                               pick(std::array<uint64_t, 4> { 1, 2, 4, 8 }),
                               static_cast<uint32_t>(random() % memories));
            if (type == AddressType::I32)
                load.offset &= 0xFFFF'FFFF;
            if (roll == 2)
            {
                load.index = IndexSource::Constant;
                load.constant = pick(offsets);
                if (type == AddressType::I32)
                    load.constant &= 0xFFFF'FFFF;
            }
            generated.steps.push_back(load);
        }
        auto const counted = differential(generated);
        for (auto const statistic: { PassStatistic::ChecksProvedByMinimum,
                                     PassStatistic::ChecksSharingDominatingAddress,
                                     PassStatistic::ChecksMovedFromDominatingAddress })
            totals.add(statistic, counted.count(statistic));
    }
    CHECK(totals.count(PassStatistic::ChecksProvedByMinimum) > 0);
    CHECK(totals.count(PassStatistic::ChecksSharingDominatingAddress) > 0);
    CHECK(totals.count(PassStatistic::ChecksMovedFromDominatingAddress) > 0);
}

TEST_CASE("BoundsChecks.deepDominatorTreeUnderTheDefaultStack")
{
    // 100'000 blocks, each dominating the next and checking the same index: the walk keeps its scopes on an
    // explicit stack, and every check after the first shares the first's address. Verified once, at the end,
    // as a release compile does: the verifier's own depth tests are its own.
    constexpr auto Depth = uint32_t { 100'000 };
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = Function { memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    builder.switchTo(entry);
    auto const index = builder.addParameter(entry, Type::I32);
    auto const condition = builder.addParameter(entry, Type::I32);
    auto const bound = builder.addParameter(entry, Type::I64);
    auto const base = builder.emit(
        Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
    auto const exit = builder.createBlock();
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, Depth))
    {
        auto const checked = builder.emit(Operation::CheckMemory,
                                          std::array { Type::Pointer },
                                          std::array { index, base, bound },
                                          std::array<uint64_t, 3> { 0, 0, 4 })[0];
        std::ignore = builder.emit(Operation::Load,
                                   std::array { Type::I32 },
                                   std::array { checked },
                                   std::array<uint64_t, 4> { 0, 4, 0, std::to_underlying(Type::I32) });
        auto const next = builder.createBlock();
        builder.branch(condition, next, {}, exit, {});
        builder.switchTo(next);
    }
    builder.jump(exit, {});
    builder.switchTo(exit);
    builder.ret({});
    auto const anyModule = translateOf(Program { .memories = { memoryOf(1) }, .steps = {} }.module());
    auto const config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
    auto const cancellation = CompileCancellation {};
    auto const interruption = CancellationInterruption { cancellation };
    auto context = PassContext { .module = *anyModule->module,
                                 .config = config,
                                 .interruption = interruption,
                                 .memory = memory,
                                 .verification = Verification::AtEnd };
    auto const row = rowOf(Pass::EliminateBoundsChecks);
    REQUIRE(runPasses(function, context, row).has_value());
    CHECK(context.statistics.count(PassStatistic::ChecksSharingDominatingAddress) == Depth - 1);
}

TEST_CASE("BoundsChecks.pollsTheCancellation")
{
    // Cancelled before it starts, on more than one interval of work, the pass stops with Cancelled: in a
    // block the dominator walk enters (blocks of checks), and in the entry (one long block of them).
    for (auto const longEntry: { false, true })
    {
        INFO((longEntry ? "one long entry block" : "many blocks"));
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = Function { memory };
        auto builder = Builder { function };
        auto const entry = builder.createBlock();
        builder.switchTo(entry);
        auto const index = builder.addParameter(entry, Type::I32);
        auto const condition = builder.addParameter(entry, Type::I32);
        auto const bound = builder.addParameter(entry, Type::I64);
        auto const base = builder.emit(
            Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
        auto const exit = builder.createBlock();
        for ([[maybe_unused]] auto const level:
             std::views::iota(uint32_t { 0 }, longEntry ? 70'000U : 40'000U))
        {
            std::ignore = builder.emit(Operation::CheckMemory,
                                       std::array { Type::Pointer },
                                       std::array { index, base, bound },
                                       std::array<uint64_t, 3> { 0, 0, 4 });
            if (longEntry)
                continue;
            auto const next = builder.createBlock();
            builder.branch(condition, next, {}, exit, {});
            builder.switchTo(next);
        }
        builder.jump(exit, {});
        builder.switchTo(exit);
        builder.ret({});
        auto const anyModule = translateOf(Program { .memories = { memoryOf(1) }, .steps = {} }.module());
        auto const config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
        auto cancellation = CompileCancellation {};
        cancellation.cancel();
        auto const interruption = CancellationInterruption { cancellation };
        auto context = PassContext { .module = *anyModule->module,
                                     .config = config,
                                     .interruption = interruption,
                                     .memory = memory,
                                     .verification = Verification::AtEnd,
                                     .codeIndex = 9 };
        auto const ran = rowOf(Pass::EliminateBoundsChecks)[0].run(function, context);
        REQUIRE_FALSE(ran.has_value());
        CHECK(ran.error().code == isoline::compiler::CompileErrorCode::Cancelled);
        CHECK(ran.error().function == 9U);
    }
}

TEST_CASE("BoundsChecks.linearOnLongChains", "[.perf]")
{
    // [performance] 1'000'000 checks of one index in one block, and as many of 1'000 indices: under 2 s in a
    // release build, with the verifier off as a release compile runs (it verifies once, at the end).
    for (auto const indices: { 1U, 1'000U })
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = Function { memory };
        auto builder = Builder { function };
        auto const entry = builder.createBlock();
        builder.switchTo(entry);
        auto parameters = std::vector<ValueId> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0U, indices))
            parameters.push_back(builder.addParameter(entry, Type::I32));
        auto const bound = builder.addParameter(entry, Type::I64);
        auto const base = builder.emit(
            Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
        for (auto const access: std::views::iota(0U, 1'000'000U))
        {
            auto const checked = builder.emit(Operation::CheckMemory,
                                              std::array { Type::Pointer },
                                              std::array { parameters[access % indices], base, bound },
                                              std::array<uint64_t, 3> { 0, access % 8, 1 })[0];
            std::ignore = builder.emit(Operation::Load,
                                       std::array { Type::I32 },
                                       std::array { checked },
                                       std::array<uint64_t, 4> { 0, 1, 0, std::to_underlying(Type::I32) });
        }
        builder.ret({});
        auto const anyModule = translateOf(Program { .memories = { memoryOf(1) }, .steps = {} }.module());
        auto const config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
        auto const cancellation = CompileCancellation {};
        auto const interruption = CancellationInterruption { cancellation };
        auto context = PassContext { .module = *anyModule->module,
                                     .config = config,
                                     .interruption = interruption,
                                     .memory = memory,
                                     .verification = Verification::AtEnd };
        auto const row = rowOf(Pass::EliminateBoundsChecks);
        auto const started = std::chrono::steady_clock::now();
        REQUIRE(runPasses(function, context, row).has_value());
        auto const seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        INFO(indices << " indices: " << seconds << " s");
        CHECK(seconds < 2.0);
    }
}

namespace
{

/// A layout that covers every offset of the programs here but none of their indices: IndexOnly.
constexpr auto IndexOnlyLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                                  .guardBytes = uint64_t { 32 } << 20 };

/// Wasmtime's layout, which covers every index of a 32-bit memory: Elided.
constexpr auto ElidedLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                               .guardBytes = uint64_t { 32 } << 20 };

} // namespace

TEST_CASE("BoundsChecks.indexOnlyDominatorElidesAnyOffset")
{
    // Two loads of one index, at offsets 0 and 4'096: the dominating checkMemoryIndex proves the index, so
    // the second check goes whatever its offset, and becomes the address of its own offset unclamped.
    auto const program =
        Program { .memories = { memoryOf(1) }, .steps = { loadOf(0, 4), loadOf(4'096, 8), loadOf(16, 1) } };
    auto const optimized = optimize(program.module(), SpectreGuard::Disabled, PassTable, IndexOnlyLayout);
    CHECK(optimized.countOf(Operation::CheckMemoryIndex) == 1);
    CHECK(optimized.countOf(Operation::UnguardedAddress) == 2);
    CHECK(optimized.countOf(Operation::GuardAddress) == 0);
    CHECK(optimized.counted(PassStatistic::IndexChecksProvedByDominator) == 2);
    CHECK(differential(program, IndexOnlyLayout).count(PassStatistic::IndexChecksProvedByDominator) == 4);
}

TEST_CASE("BoundsChecks.spectreClampKeptInIndexOnly")
{
    // Under the Spectre guard a proved checkMemoryIndex keeps the dominating one's select: clampAddress, its
    // own offset on that check's selected index, never the dominating pointer plus a displacement, and never
    // an index no select passed (unguardedAddress).
    auto const program = Program { .memories = { memoryOf(1) }, .steps = { loadOf(0, 4), loadOf(4'096, 4) } };
    auto const optimized = optimize(program.module(), SpectreGuard::Enabled, PassTable, IndexOnlyLayout);
    CHECK(optimized.countOf(Operation::CheckMemoryIndex) == 1);
    CHECK(optimized.countOf(Operation::ClampAddress) == 1);
    CHECK(optimized.countOf(Operation::UnguardedAddress) == 0);
    CHECK(optimized.countOf(Operation::GuardAddress) == 0);
    CHECK(optimized.translated->text().contains("[memory=0, offset=4096, span=4]"));
}

TEST_CASE("BoundsChecks.manyProvedIndexChecksRecordTheirOwnAddress")
{
    // Each checkMemoryIndex a dominating one proves is rewritten (clampAddress), which appends to the
    // function's operand and immediate pools and moves them as they grow: the fact it records (its own
    // pointer, offset and span) is read before that rewrite. The function lives on new/delete, not on a
    // monotonic arena that never frees, so ASan sees a read of the old pools.
    auto& memory = *std::pmr::new_delete_resource();
    auto function = Function { memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    builder.switchTo(entry);
    auto const index = builder.addParameter(entry, Type::I32);
    auto const bound = builder.addParameter(entry, Type::I64);
    auto const base = builder.emit(
        Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
    for (auto const offset: std::views::iota(uint64_t { 0 }, uint64_t { 512 }))
    {
        auto const checked = builder.emit(Operation::CheckMemoryIndex,
                                          std::array { Type::Pointer },
                                          std::array { index, base, bound },
                                          std::array<uint64_t, 3> { 0, offset * 8, 4 })[0];
        std::ignore = builder.emit(Operation::Load,
                                   std::array { Type::I32 },
                                   std::array { checked },
                                   std::array<uint64_t, 4> { 0, 4, 0, std::to_underlying(Type::I32) });
    }
    builder.ret({});
    auto const anyModule = translateOf(Program { .memories = { memoryOf(1) }, .steps = {} }.module());
    auto const minimums = std::array { uint64_t { 65'536 } };
    auto const pageSizes = std::array { uint8_t { 16 } };
    auto const config = CompileConfig { TargetDescription {},
                                        ExecutionMode::Production,
                                        SpectreGuard::Enabled,
                                        {},
                                        isoline::compiler::BoundsMode::GuardPages,
                                        IndexOnlyLayout };
    auto const cancellation = CompileCancellation {};
    auto const interruption = CancellationInterruption { cancellation };
    auto context = PassContext { .module = *anyModule->module,
                                 .config = config,
                                 .interruption = interruption,
                                 .memory = memory,
                                 .verification = Verification::AfterEachPass,
                                 .codeIndex = 0,
                                 .memoryMinimumBytes = minimums,
                                 .memoryPageSizeLog2s = pageSizes };
    auto const ran = runPasses(function, context, rowOf(Pass::EliminateBoundsChecks));
    INFO((ran ? std::string {} : isoline::compiler::describe(ran.error())));
    REQUIRE(ran.has_value());
    CHECK(context.statistics.count(PassStatistic::IndexChecksProvedByDominator) == 511);
}

TEST_CASE("BoundsChecks.guardPageAccessesOfOneOffsetShareTheirAddress")
{
    // A guard-page guard of the same memory, index and offset as a dominating one at least as wide is the
    // same address and the same select: it is removed and its access takes that pointer, which is what lets
    // store forwarding see one address. A proved index check's clampAddress is shared on in its turn; a wider
    // access keeps a guard of its own, as does another offset (the verifier holds a use to its guard's span).
    auto const program = Program {
        .memories = { memoryOf(1) },
        .steps = { loadOf(8, 4), loadOf(8, 1), loadOf(16, 8), loadOf(16, 4), loadOf(24, 1), loadOf(24, 4) },
    };
    SECTION("IndexOnly under the Spectre guard")
    {
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled, PassTable, IndexOnlyLayout);
        CHECK(optimized.countOf(Operation::CheckMemoryIndex) == 1);
        CHECK(optimized.countOf(Operation::ClampAddress) == 3);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 2);
        CHECK(optimized.counted(PassStatistic::IndexChecksProvedByDominator) == 3);
    }
    SECTION("IndexOnly without it")
    {
        auto const optimized = optimize(program.module(), SpectreGuard::Disabled, PassTable, IndexOnlyLayout);
        CHECK(optimized.countOf(Operation::CheckMemoryIndex) == 1);
        CHECK(optimized.countOf(Operation::UnguardedAddress) == 3);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 2);
    }
    SECTION("Elided")
    {
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled, PassTable, ElidedLayout);
        CHECK(optimized.countOf(Operation::UnguardedAddress) == 4);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 2);
    }
    for (auto const layout: { IndexOnlyLayout, ElidedLayout })
        CHECK(differential(program, layout).count(PassStatistic::ChecksSharingDominatingAddress) == 4);
}

TEST_CASE("BoundsChecks.guardPageAddressesAreNotSharedAcrossMotionOrMemories")
{
    // A grow between two accesses of one offset, or another memory, keeps the second guard: a memory may move
    // on grow, and another memory's pointer is another address.
    for (auto const layout: { IndexOnlyLayout, ElidedLayout })
    {
        auto const grown =
            Program { .memories = { memoryOf(1) },
                      .steps = { loadOf(8, 4), Step { .kind = StepKind::Grow }, loadOf(8, 4) } };
        auto const optimized = optimize(grown.module(), SpectreGuard::Enabled, PassTable, layout);
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 0);
        std::ignore = differential(grown, layout);
        auto const twoMemories = Program { .memories = { memoryOf(1), memoryOf(1) },
                                           .steps = { loadOf(8, 4, 0), loadOf(8, 4, 1) } };
        CHECK(optimize(twoMemories.module(), SpectreGuard::Enabled, PassTable, layout)
                  .counted(PassStatistic::ChecksSharingDominatingAddress)
              == 0);
    }
}

TEST_CASE("BoundsChecks.indexFactPastTheLookupsReadsIsKept")
{
    // Five memories' checkMemoryIndex at one index, then the first memory's again: the lookup reads the
    // newest four facts (FactsReadPerIndex), none of the first memory's, so the last check stays.
    auto steps = std::vector<Step> {};
    for (auto const memory: std::views::iota(uint32_t { 0 }, uint32_t { 5 }))
        steps.push_back(loadOf(0, 8, memory));
    steps.push_back(loadOf(16, 4, 0));
    auto const program = Program {
        .memories = { memoryOf(1), memoryOf(1), memoryOf(1), memoryOf(1), memoryOf(1) },
        .steps = steps,
    };
    auto const optimized = optimize(program.module(), SpectreGuard::Enabled, PassTable, IndexOnlyLayout);
    CHECK(optimized.countOf(Operation::CheckMemoryIndex) == 6);
    CHECK(optimized.counted(PassStatistic::IndexChecksProvedByDominator) == 0);
    std::ignore = differential(program, IndexOnlyLayout);
}

TEST_CASE("BoundsChecks.guardPagesProveConstantsByTheMinimum")
{
    // Rule (a) holds under every strategy: a constant index within the minimum is inBoundsAddress, which
    // cannot fault, whether the layout checked its index or elided it.
    for (auto const layout: { IndexOnlyLayout, ElidedLayout })
    {
        auto const program = Program { .memories = { memoryOf(1) }, .steps = { constantLoadOf(8, 4, 4) } };
        auto const optimized = optimize(program.module(), SpectreGuard::Enabled, PassTable, layout);
        CHECK(optimized.countOf(Operation::InBoundsAddress) == 1);
        CHECK(optimized.countOf(Operation::CheckMemoryIndex) == 0);
        CHECK(optimized.countOf(Operation::UnguardedAddress) == 0);
        CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == 1);
    }
}

TEST_CASE("BoundsChecks.explicitAndIndexChecksNeverProveEachOther")
{
    // An offset past the guard keeps checkMemory beside checkMemoryIndex of the same index: neither proves
    // the other, one covering bytes and the other an index.
    auto const guardEnd = IndexOnlyLayout.guardBytes;
    auto const program = Program { .memories = { memoryOf(1) },
                                   .steps = { loadOf(guardEnd, 4), loadOf(0, 4), loadOf(guardEnd + 4, 4) } };
    auto const optimized = optimize(program.module(), SpectreGuard::Disabled, PassTable, IndexOnlyLayout);
    CHECK(optimized.countOf(Operation::CheckMemoryIndex) == 1);
    CHECK(optimized.countOf(Operation::CheckMemory) == 2);
    CHECK(optimized.counted(PassStatistic::IndexChecksProvedByDominator) == 0);
    std::ignore = differential(program, IndexOnlyLayout);
}

TEST_CASE("BoundsChecks.aTearingStoreCheckProvesTheGuardPageAccessesItCovers")
{
    // A counter in memory, bumped twice, then a byte of it read: i32.store offset=8 (i, i32.load offset=8 (i)
    // + 1), twice, then i32.load8_u offset=10 (i). A store that may tear keeps its explicit checkMemory under
    // guard pages, and the bytes it proved hold every access within them: the second load takes the first
    // store's pointer, which lets forwarding see one address, and the byte moves on from it by guardAddress.
    // Only the first load, which no check dominates, keeps its guard-page guard. The other way round proves
    // nothing: a guard-page guard compares no end.
    auto const bump = code({ isoline::binary::testing::localGet(0),
                             isoline::binary::testing::localGet(0),
                             { 0x28 }, // i32.load
                             memargOf(0, 8),
                             isoline::binary::testing::i32Const(1),
                             { 0x6A }, // i32.add
                             { 0x36 }, // i32.store
                             memargOf(0, 8) });
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { isoline::binary::I32 }, .results = {} })
        .memory(memoryOf(1))
        .function(0,
                  {},
                  code({ bump,
                         bump,
                         isoline::binary::testing::localGet(0),
                         { 0x2D }, // i32.load8_u
                         memargOf(0, 10),
                         isoline::binary::testing::drop() }));
    for (auto const layout: { IndexOnlyLayout, ElidedLayout })
    {
        CAPTURE(layout.reservationBytes);
        auto const optimized =
            optimize(builder, SpectreGuard::Enabled, PassTable, layout, StoreFaultAtomicity::MayTear);
        // Capped keeps the store's clamp; parity's reservation contains it, so its check selects nothing.
        CHECK(optimized.countOf(layout == ElidedLayout ? Operation::CheckMemoryContained
                                                       : Operation::CheckMemory)
              == 1);
        CHECK(optimized.countOf(Operation::CheckMemory) + optimized.countOf(Operation::CheckMemoryContained)
              == 1);
        CHECK(optimized.countOf(Operation::CheckMemoryIndex) + optimized.countOf(Operation::UnguardedAddress)
              == 1);
        CHECK(optimized.countOf(Operation::GuardAddress) == 1);
        // The second store and the second load share the first store's address; the byte moves on from it.
        CHECK(optimized.counted(PassStatistic::ChecksSharingDominatingAddress) == 2);
        CHECK(optimized.counted(PassStatistic::ChecksMovedFromDominatingAddress) == 1);
        CHECK(optimized.counted(PassStatistic::LoadsForwarded) == 1);
    }
}

TEST_CASE("BoundsChecks.aContainedStoreCheckServesItsLoadsSafely")
{
    // Under Wasmtime parity a store that may tear keeps its check, without the select: the reservation and
    // its guard contain every address it can form (checkMemoryContained). The loads it covers take its
    // pointer, and under misprediction past its trap they reach base + index + offset unclamped, which must
    // stay within the reservation and the guard, as their own unguarded pointers would have: the evaluator
    // holds every such access to that reach, on every edge index, in both Spectre modes. Capped keeps the
    // store's select (checkMemory), and its loads their own index checks or its pointer.
    auto const program = Program {
        .memories = { memoryOf(1) },
        .steps = { storeOf(8, 4), loadOf(8, 4), loadOf(10, 1), storeOf(16, 8), loadOf(20, 4), loadOf(16, 8) },
    };
    for (auto const layout: { ElidedLayout, IndexOnlyLayout })
    {
        CAPTURE(layout.reservationBytes);
        auto const optimized = optimize(
            program.module(), SpectreGuard::Enabled, PassTable, layout, StoreFaultAtomicity::MayTear);
        auto const contained = layout == ElidedLayout;
        CHECK(optimized.countOf(Operation::CheckMemoryContained) == (contained ? 2U : 0U));
        CHECK(optimized.countOf(Operation::CheckMemory) == (contained ? 0U : 2U));
        // Every load is covered by the store before it: none keeps a guard-page guard of its own.
        CHECK(optimized.countOf(Operation::UnguardedAddress) + optimized.countOf(Operation::CheckMemoryIndex)
              == 0);
        auto const statistics = differential(program, layout, StoreFaultAtomicity::MayTear);
        CHECK(statistics.count(PassStatistic::ChecksSharingDominatingAddress) > 0);
    }
}

TEST_CASE("BoundsChecks.aCheckWithoutASelectProvesOnlyWhatNeedsNone")
{
    // A dominating checkMemoryContained covers the bytes of a later guard of the same memory and index. It
    // stands in for an unguardedAddress or another contained check, which need no select either, but never
    // for a checkMemory or a checkMemoryIndex, whose select it has not got. A checkMemory, which has one,
    // stands in for a contained check.
    struct Case
    {
        Operation dominating = Operation::CheckMemory;
        Operation dominated = Operation::CheckMemory;
        uint64_t proved = 0; ///< ChecksSharingDominatingAddress: 1 where the dominated guard is removed.
    };
    auto const cases = std::to_array<Case>({
        { Operation::CheckMemoryContained, Operation::UnguardedAddress, 1 },
        { Operation::CheckMemoryContained, Operation::CheckMemoryContained, 1 },
        { Operation::CheckMemoryContained, Operation::CheckMemory, 0 },
        { Operation::CheckMemoryContained, Operation::CheckMemoryIndex, 0 },
        { Operation::CheckMemory, Operation::CheckMemoryContained, 1 },
    });
    for (auto const& entry: cases)
    {
        CAPTURE(isoline::compiler::intermediate::nameOf(entry.dominating),
                isoline::compiler::intermediate::nameOf(entry.dominated));
        auto& memory = *std::pmr::new_delete_resource();
        auto function = Function { memory };
        auto builder = Builder { function };
        auto const block = builder.createBlock();
        builder.switchTo(block);
        auto const index = builder.addParameter(block, Type::I32);
        auto const bound = builder.addParameter(block, Type::I64);
        auto const base = builder.emit(
            Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
        // The guard of @p operation over its row's operands, then an access of @p size bytes through it.
        auto const guarded = [&](Operation operation, uint64_t size) {
            auto const all = std::array { index, base, bound };
            auto const operands = std::span { all }.first(
                isoline::compiler::intermediate::strategyGuardRowOf(operation)->operands
                        == isoline::compiler::intermediate::StrategyOperands::IndexBaseBound
                    ? 3
                    : 2);
            auto const pointer = builder.emit(
                operation, std::array { Type::Pointer }, operands, std::array<uint64_t, 3> { 0, 8, size })[0];
            std::ignore = builder.emit(Operation::Load,
                                       std::array { Type::I32 },
                                       std::array { pointer },
                                       std::array<uint64_t, 4> { 0, size, 0, std::to_underlying(Type::I32) });
        };
        guarded(entry.dominating, 4);
        guarded(entry.dominated, 4);
        builder.ret({});
        auto const anyModule = translateOf(Program { .memories = { memoryOf(1) }, .steps = {} }.module());
        auto const minimums = std::array { uint64_t { 65'536 } };
        auto const pageSizes = std::array { uint8_t { 16 } };
        auto const config = CompileConfig { TargetDescription {},
                                            ExecutionMode::Production,
                                            SpectreGuard::Enabled,
                                            {},
                                            isoline::compiler::BoundsMode::GuardPages,
                                            ElidedLayout };
        auto const cancellation = CompileCancellation {};
        auto const interruption = CancellationInterruption { cancellation };
        auto context = PassContext { .module = *anyModule->module,
                                     .config = config,
                                     .interruption = interruption,
                                     .memory = memory,
                                     .verification = Verification::AfterEachPass,
                                     .codeIndex = 0,
                                     .memoryMinimumBytes = minimums,
                                     .memoryPageSizeLog2s = pageSizes };
        auto const ran = runPasses(function, context, rowOf(Pass::EliminateBoundsChecks));
        INFO((ran ? std::string {} : isoline::compiler::describe(ran.error())));
        REQUIRE(ran.has_value());
        CHECK(context.statistics.count(PassStatistic::ChecksSharingDominatingAddress) == entry.proved);
        CHECK(context.statistics.count(PassStatistic::IndexChecksProvedByDominator) == 0);
    }
}

TEST_CASE("BoundsChecks.randomProgramsUnderGuardPages")
{
    // Seeded programs of 32-bit memories under both layouts, against the reference on the edge indices:
    // the same outcome, every access within the reservation and the guard, under misprediction too.
    auto random = SplitMix { 0x15'01'1E'0A };
    auto const pick = [&](auto const& choices) {
        return choices[random() % choices.size()];
    };
    auto totals = PassStatistics {};
    for ([[maybe_unused]] auto const program: std::views::iota(0, 60))
    {
        auto const layout = pick(std::array { IndexOnlyLayout, ElidedLayout });
        auto const pages = pick(std::array<uint64_t, 3> { 0, 1, 2 });
        auto const bytes = pages << 16U;
        auto const offsets = std::vector<uint64_t> {
            0, 1, 4, 7, bytes, bytes - 4, bytes - 8, 4'096, (uint64_t { 32 } << 20) - 8, 0xFFFF'FFF8
        };
        auto generated = Program { .memories = { memoryOf(pages) }, .steps = {} };
        for ([[maybe_unused]] auto const step: std::views::iota(0, 3 + static_cast<int>(random() % 4)))
        {
            auto const roll = random() % 12;
            if (roll == 0)
            {
                generated.steps.push_back(Step { .kind = StepKind::Grow });
                continue;
            }
            if (roll == 1)
            {
                generated.steps.push_back(Step { .kind = StepKind::Call });
                continue;
            }
            auto load = loadOf(pick(offsets) & 0xFFFF'FFFF, pick(std::array<uint64_t, 4> { 1, 2, 4, 8 }));
            if (roll == 2)
            {
                load.index = IndexSource::Constant;
                load.constant = pick(offsets) & 0xFFFF'FFFF;
            }
            generated.steps.push_back(load);
        }
        auto const counted = differential(generated, layout);
        for (auto const statistic:
             { PassStatistic::ChecksProvedByMinimum, PassStatistic::IndexChecksProvedByDominator })
            totals.add(statistic, counted.count(statistic));
    }
    CHECK(totals.count(PassStatistic::ChecksProvedByMinimum) > 0);
    CHECK(totals.count(PassStatistic::IndexChecksProvedByDominator) > 0);
}

namespace
{

/// The bytes of vector instruction @p opcode: its prefix and its sub-opcode.
Bytes vectorOpcode(isoline::binary::Opcode opcode)
{
    auto const& info = isoline::binary::opcodeInfo(opcode);
    return code({ { info.prefix }, isoline::binary::testing::encodeU32(info.code) });
}

/// v128.const of sixteen zero bytes.
Bytes zeroVector()
{
    return code({ vectorOpcode(isoline::binary::Opcode::V128Const), Bytes(16, 0x00) });
}

/// One vector access of memory 0 at offset @p offset of the address @p address pushes: a load's result
/// dropped, a store's or a lane's vector a zero one.
Bytes vectorAccessOf(isoline::binary::Opcode opcode, Bytes const& address, uint64_t offset)
{
    auto const* access = isoline::binary::memoryAccessOf(opcode);
    REQUIRE(access != nullptr);
    auto const isLoad = access->access == isoline::binary::MemoryAccessKind::Load;
    auto const hasLane = access->shape == isoline::binary::VectorShape::Lane;
    auto const vector = !isLoad || hasLane ? zeroVector() : Bytes {};
    auto const lane = hasLane ? Bytes { 0x00 } : Bytes {};
    return code({ address,
                  vector,
                  vectorOpcode(opcode),
                  memargOf(0, offset),
                  lane,
                  isLoad ? isoline::binary::testing::drop() : Bytes {} });
}

/// A module of one memory of one page and one function of an i32 parameter whose body is @p body.
ModuleBuilder onePageFunction(Bytes body)
{
    auto builder = ModuleBuilder {};
    builder.memory(memoryOf(1))
        .type(FuncType { .params = { isoline::binary::I32 }, .results = {} })
        .function(0, {}, std::move(body));
    return builder;
}

} // namespace

TEST_CASE("BoundsChecks.vectorAccessesUseTheirWidth")
{
    // A vector access is checked, proved and widened by the bytes it moves (P5b Task 18): 16 for v128.load
    // and v128.store, 8 or 4 for an extending, splat or zero load, a lane's width for a lane's load or store.
    using enum isoline::binary::Opcode;
    SECTION("a constant index is proved by the minimum only when the access's width ends within it")
    {
        for (auto const& [opcode, width]: std::to_array<std::pair<isoline::binary::Opcode, uint64_t>>({
                 { V128Load, 16 },
                 { V128Store, 16 },
                 { V128Load16x4S, 8 },
                 { V128Load64Splat, 8 },
                 { V128Load32Zero, 4 },
                 { V128Load8Lane, 1 },
                 { V128Load32Lane, 4 },
                 { V128Store64Lane, 8 },
             }))
            for (auto const& [index, elided]: std::array { std::pair { PageBytes - width, true },
                                                           std::pair { PageBytes - width + 1, false } })
            {
                INFO(isoline::binary::opcodeInfo(opcode).text << " at " << index);
                auto const body = vectorAccessOf(
                    opcode, isoline::binary::testing::i32Const(static_cast<int32_t>(index)), 0);
                auto const optimized = optimize(onePageFunction(body), SpectreGuard::Enabled);
                CHECK(optimized.countOf(Operation::CheckMemory) == (elided ? 0U : 1U));
                CHECK(optimized.countOf(Operation::InBoundsAddress) == (elided ? 1U : 0U));
                CHECK(optimized.counted(PassStatistic::ChecksProvedByMinimum) == (elided ? 1U : 0U));
            }
    }
    SECTION("a v128.load's check covers the eight bytes of an i64.load at its offset 8")
    {
        auto const body = code({ vectorAccessOf(V128Load, isoline::binary::testing::localGet(0), 0),
                                 isoline::binary::testing::localGet(0),
                                 { 0x29 },
                                 memargOf(0, 8),
                                 isoline::binary::testing::drop() });
        auto const optimized = optimize(onePageFunction(body), SpectreGuard::Disabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 1);
        CHECK(optimized.counted(PassStatistic::ChecksMovedFromDominatingAddress) == 1);
    }
    SECTION("an i32.load's check is widened to the sixteen bytes of a v128.load after it")
    {
        auto const body = code({ isoline::binary::testing::localGet(0),
                                 { 0x28 },
                                 memargOf(0, 0),
                                 isoline::binary::testing::drop(),
                                 vectorAccessOf(V128Load, isoline::binary::testing::localGet(0), 0) });
        auto const optimized = optimize(onePageFunction(body), SpectreGuard::Enabled);
        CHECK(optimized.countOf(Operation::CheckMemory) == 1);
        CHECK(optimized.counted(PassStatistic::ChecksWidened) == 1);
        auto const& function = optimized.function();
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const index: function.block(BlockId { block }).instructions)
                if (function.instruction(index).operation == Operation::CheckMemory)
                    CHECK(function.immediates(function.instruction(index).immediates)[2] == 16);
    }
}
