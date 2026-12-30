// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

using isoline::binary::FuncType;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::localGet;
using isoline::binary::testing::memoryAccess;
using isoline::binary::testing::ModuleBuilder;
using isoline::compiler::CancellationInterruption;
using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileConfig;
using isoline::compiler::SpectreGuard;
using isoline::compiler::intermediate::BlockId;
using isoline::compiler::intermediate::Builder;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::ValueId;
using isoline::compiler::machine::TargetDescription;
using isoline::compiler::optimization::PassContext;
using isoline::compiler::optimization::PassStatistic;
using isoline::compiler::optimization::runPasses;
using isoline::compiler::optimization::Verification;
using isoline::runtime::ExecutionMode;

namespace
{

// Function 0 takes (address, value) i32s and returns an i32; function 1 is empty; memory 0 has one page.

/// i32.store, aligned, at offset 0.
Bytes i32Store()
{
    return memoryAccess(0x36, 2, 0);
}

/// i32.load, aligned, at offset 0.
Bytes i32Load()
{
    return memoryAccess(0x28, 2, 0);
}

/// What the passes leave of function 0 of a module of @p body: its loads, and the loads they forwarded.
struct Forwarded
{
    std::size_t loads = 0;  ///< The loads left.
    uint64_t forwarded = 0; ///< PassStatistic::LoadsForwarded.
};

/// Runs PassTable over function 0 of a module of @p body, verifying after each pass.
/// A module of function 0 of @p body.
ModuleBuilder moduleOf(Bytes const& body)
{
    auto builder = ModuleBuilder {};
    builder
        .type(FuncType { .params = { isoline::binary::I32, isoline::binary::I32 },
                         .results = { isoline::binary::I32 } })
        .type(FuncType {})
        .memory(isoline::binary::MemoryType { .limits = { .min = 1, .max = 4 } })
        .function(0, {}, body)
        .function(1, {}, Bytes {});
    return builder;
}

/// Runs PassTable over function 0 of a module of @p body, verifying after each pass.
Forwarded forwardedOf(Bytes const& body)
{
    auto translated = isoline::compiler::translation::testing::translateOf(moduleOf(body));
    REQUIRE(translated->function.has_value());
    auto& memory = translated->memory;
    auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*translated->module, memory);
    auto const config =
        CompileConfig { TargetDescription {}, ExecutionMode::Production, SpectreGuard::Enabled };
    auto const cancellation = CompileCancellation {};
    auto const interruption = CancellationInterruption { cancellation };
    auto context = PassContext { .module = *translated->module,
                                 .config = config,
                                 .interruption = interruption,
                                 .memory = memory,
                                 .verification = Verification::AfterEachPass,
                                 .codeIndex = 0,
                                 .memoryMinimumBytes = minimums };
    auto const ran = runPasses(*translated->function, context);
    INFO((ran ? std::string {} : isoline::compiler::describe(ran.error())) << "\n" << translated->text());
    REQUIRE(ran.has_value());
    auto const& function = *translated->function;
    auto result = Forwarded { .forwarded = context.statistics.count(PassStatistic::LoadsForwarded) };
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.block(BlockId { block }).instructions)
            if (function.instruction(index).operation == Operation::Load)
                ++result.loads;
    return result;
}

/// address, value, i32.store.
Bytes storeOfValue()
{
    return code({ localGet(0), localGet(1), i32Store() });
}

/// address, i32.load.
Bytes load()
{
    return code({ localGet(0), i32Load() });
}

/// @p count loads at the value plus 4, 8, ..., each dropped: other bytes, which leave the address's checks
/// alone.
Bytes loadsAfter(uint32_t count)
{
    auto body = Bytes {};
    for (auto const position: std::views::iota(uint32_t { 1 }, count + 1))
        body = code(
            { body, localGet(1), memoryAccess(0x28, 2, 4 * position), isoline::binary::testing::drop() });
    return body;
}

/// address, address, i32.load, i32.const 1, i32.add, i32.store: nestedloop's x++ of a volatile x.
Bytes increment()
{
    return code(
        { localGet(0), localGet(0), i32Load(), isoline::binary::testing::i32Const(1), { 0x6A }, i32Store() });
}

} // namespace

TEST_CASE("StoreForwarding.forwardsOnlyWholeValuesOfTheSameBytes")
{
    // A load of a whole value whose bytes its block stored or loaded before, at the same guarded address of
    // the same memory and with the same type, takes that value; anything that may write memory between (a
    // store elsewhere, which may alias, a call, memory.grow), a narrower access, another type or another
    // offset keeps the load.
    struct Row
    {
        std::string_view name;
        Bytes body;
        std::size_t loads;  ///< The loads left.
        uint64_t forwarded; ///< The loads forwarded.
    };
    auto const rows = std::vector<Row>({
        { "a load of the bytes just stored", code({ storeOfValue(), load() }), 0, 1 },
        { "a load of the bytes just loaded", code({ load(), load(), { 0x6A } }), 1, 1 },
        { "four increments, then a load",
          code({ increment(), increment(), increment(), increment(), load() }),
          1,
          4 },
        { "a load after a load and a store of the bytes",
          code({ load(), storeOfValue(), load(), { 0x6A } }),
          1,
          1 },
        { "a narrower load", code({ storeOfValue(), localGet(0), memoryAccess(0x2D, 0, 0) }), 1, 0 },
        { "a narrower store",
          code({ localGet(0), localGet(1), memoryAccess(0x3A, 0, 0), localGet(0), memoryAccess(0x2D, 0, 0) }),
          1,
          0 },
        // The first load's check covers the narrower store's and the second load's: one address for all
        // three.
        { "a narrower store between two whole loads",
          code({ load(), localGet(0), localGet(1), memoryAccess(0x3A, 0, 0), load(), { 0x6A } }),
          2,
          0 },
        { "a store elsewhere between",
          code({ storeOfValue(), localGet(1), localGet(0), i32Store(), load() }),
          1,
          0 },
        { "a call between", code({ storeOfValue(), isoline::binary::testing::call(1), load() }), 1, 0 },
        { "memory.grow between",
          code({ storeOfValue(),
                 isoline::binary::testing::i32Const(1),
                 { 0x40, 0x00 },
                 isoline::binary::testing::drop(),
                 load() }),
          1,
          0 },
        { "another type", code({ storeOfValue(), localGet(0), memoryAccess(0x2A, 2, 0), { 0xBC } }), 1, 0 },
        // KnownCapacity: the eighth value known is kept, the ninth forgets the first.
        { "seven other bytes loaded between", code({ load(), loadsAfter(7), load(), { 0x6A } }), 8, 1 },
        { "eight other bytes loaded between", code({ load(), loadsAfter(8), load(), { 0x6A } }), 10, 0 },
        { "another offset", code({ storeOfValue(), localGet(0), memoryAccess(0x28, 2, 4) }), 1, 0 },
    });
    for (auto const& [name, body, loads, forwarded]: rows)
    {
        INFO(name);
        auto const result = forwardedOf(body);
        CHECK(result.loads == loads);
        CHECK(result.forwarded == forwarded);
    }
}

TEST_CASE("StoreForwarding.forgetsWhereTheHostMayRun")
{
    // A store, one instruction, then a load of the stored bytes, the pass run alone: a call, or a poll or a
    // stored poll, whose slow path may run the host, forgets them (in a function, the context a call reloads
    // gives every access after it a new address too); what writes only the execution state (the countdown,
    // the frame accounting, a context slot) or a global's cell keeps them.
    /// What the instruction between reads.
    enum class Reads : uint8_t
    {
        Nothing,   ///< No operand.
        Countdown, ///< The step countdown, an i64.
        Value,     ///< The stored i32.
    };
    struct Row
    {
        std::string_view name;
        Operation operation;
        Reads reads;
        std::vector<Type> results;
        std::vector<uint64_t> immediates;
        uint64_t forwarded; ///< The loads forwarded.
    };
    auto const rows = std::vector<Row>({
        { "a call", Operation::Call, Reads::Nothing, {}, { 1 }, 0 },
        { "a poll", Operation::Poll, Reads::Countdown, { Type::I64 }, { 0 }, 0 },
        { "a stored poll", Operation::PollStored, Reads::Nothing, {}, { 0 }, 0 },
        { "a stored countdown", Operation::StoreContext, Reads::Countdown, {}, { 0 }, 1 },
        { "a countdown for the trap sites", Operation::TrapCountdown, Reads::Countdown, {}, {}, 1 },
        { "a frame entered", Operation::EnterFrame, Reads::Nothing, {}, { 1 }, 1 },
        { "a frame left", Operation::LeaveFrame, Reads::Nothing, {}, { 1 }, 1 },
        { "a global stored", Operation::StoreGlobal, Reads::Value, {}, { 0 }, 1 },
        { "a context slot set, i32", Operation::ContextSlotSet32, Reads::Value, {}, { 0 }, 1 },
        { "a context slot set, i64", Operation::ContextSlotSet64, Reads::Countdown, {}, { 1 }, 1 },
    });
    auto const anyModule =
        isoline::compiler::translation::testing::translateOf(moduleOf(code({ localGet(0) })));
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = Function { memory };
        auto builder = Builder { function };
        auto const entry = builder.createBlock();
        builder.switchTo(entry);
        auto const index = builder.addParameter(entry, Type::I32);
        auto const countdown = builder.addParameter(entry, Type::I64);
        auto const bound = builder.addParameter(entry, Type::I64);
        auto const base = builder.emit(
            Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
        auto const address = builder.emit(Operation::CheckMemory,
                                          std::array { Type::Pointer },
                                          std::array { index, base, bound },
                                          std::array<uint64_t, 3> { 0, 0, 4 })[0];
        std::ignore = builder.emit(
            Operation::Store, {}, std::array { address, index }, std::array<uint64_t, 2> { 0, 4 });
        auto operands = std::vector<ValueId> {};
        switch (row.reads)
        {
            case Reads::Nothing: break;
            case Reads::Countdown: operands.push_back(countdown); break;
            case Reads::Value: operands.push_back(index); break;
        }
        std::ignore = builder.emit(row.operation, row.results, operands, row.immediates);
        auto const loaded =
            builder.emit(Operation::Load,
                         std::array { Type::I32 },
                         std::array { address },
                         std::array<uint64_t, 4> { 0, 4, 0, std::to_underlying(Type::I32) })[0];
        builder.ret(std::array { loaded });
        auto const config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
        auto const cancellation = CompileCancellation {};
        auto const interruption = CancellationInterruption { cancellation };
        auto context = PassContext {
            .module = *anyModule->module, .config = config, .interruption = interruption, .memory = memory
        };
        REQUIRE(isoline::compiler::optimization::forwardStoredValues(function, context).has_value());
        CHECK(context.statistics.count(PassStatistic::LoadsForwarded) == row.forwarded);
    }
}

TEST_CASE("StoreForwarding.forgetsAtAnAtomic")
{
    // A store, an Effect::Atomic instruction, then a load of the stored bytes: another agent may have written
    // them by the time the atomic synchronizes with it (D4), so the load is never forwarded.
    struct Row
    {
        std::string_view name;
        Operation operation;
        std::size_t operands; ///< How many of (address, value, value) it reads.
        std::vector<Type> results;
        std::vector<uint64_t> immediates;
    };
    auto const i32 = uint64_t { std::to_underlying(Type::I32) };
    auto const add = uint64_t { std::to_underlying(isoline::binary::AtomicOperation::Add) };
    auto const rows = std::vector<Row>({
        { "an atomic load", Operation::AtomicLoad, 1, { Type::I32 }, { 0, 4, 0, i32 } },
        { "an atomic store", Operation::AtomicStore, 2, {}, { 0, 4 } },
        { "a read-modify-write", Operation::AtomicReadModifyWrite, 2, { Type::I32 }, { 0, 4, add, i32 } },
        { "a compare-exchange", Operation::AtomicCompareExchange, 3, { Type::I32 }, { 0, 4, i32 } },
        { "a fence", Operation::Fence, 0, {}, {} },
        { "a shared memory's size", Operation::SharedMemorySize, 0, { Type::I64 }, { 0 } },
    });
    auto const anyModule =
        isoline::compiler::translation::testing::translateOf(moduleOf(code({ localGet(0) })));
    for (auto const& row: rows)
    {
        INFO(row.name);
        CHECK(isoline::compiler::intermediate::effectOf(row.operation)
              == isoline::compiler::intermediate::Effect::Atomic);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = Function { memory };
        auto builder = Builder { function };
        auto const entry = builder.createBlock();
        builder.switchTo(entry);
        auto const index = builder.addParameter(entry, Type::I32);
        auto const bound = builder.addParameter(entry, Type::I64);
        auto const base = builder.emit(
            Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
        auto const address = builder.emit(Operation::CheckMemory,
                                          std::array { Type::Pointer },
                                          std::array { index, base, bound },
                                          std::array<uint64_t, 3> { 0, 0, 4 })[0];
        std::ignore = builder.emit(
            Operation::Store, {}, std::array { address, index }, std::array<uint64_t, 2> { 0, 4 });
        auto const operands = std::array { address, index, index };
        std::ignore = builder.emit(
            row.operation, row.results, std::span { operands }.first(row.operands), row.immediates);
        auto const loaded =
            builder.emit(Operation::Load,
                         std::array { Type::I32 },
                         std::array { address },
                         std::array<uint64_t, 4> { 0, 4, 0, std::to_underlying(Type::I32) })[0];
        builder.ret(std::array { loaded });
        auto const config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
        auto const cancellation = CompileCancellation {};
        auto const interruption = CancellationInterruption { cancellation };
        auto context = PassContext {
            .module = *anyModule->module, .config = config, .interruption = interruption, .memory = memory
        };
        REQUIRE(isoline::compiler::optimization::forwardStoredValues(function, context).has_value());
        CHECK(context.statistics.count(PassStatistic::LoadsForwarded) == 0);
    }
}
