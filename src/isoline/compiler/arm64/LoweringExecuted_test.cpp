// SPDX-License-Identifier: Apache-2.0
// The arm64 lowerings run, not read (P6 Task 9): modules compiled for arm64 through every stage and called
// through the entry trampoline (execution/testing/CompileOne.hpp), their results, traps and steps compared
// with the reference interpreter's. Executed where the host runs arm64 code (natively, or under qemu-user:
// scripts/arm64-cross.sh); skipped elsewhere.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <future>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::compiler::machine::Architecture;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::compileModule;
using isoline::execution::testing::configFor;
using isoline::execution::testing::HarnessLimits;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::F64;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

constexpr auto Deterministic = isoline::runtime::ExecutionMode::Deterministic;

/// @p module compiled for arm64 and instantiated with @p options. On a host that runs no arm64 code the
/// module is still compiled, so that the x86-64 coverage run lowers what only arm64 executes, and the case
/// then skips.
/// @param artifactBytesPerModuleByte The compile's artifact cap per module byte (CompileLimits').
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(
    std::shared_ptr<isoline::validate::ValidatedModule const> const& module,
    InstanceOptions options = {},
    uint32_t artifactBytesPerModuleByte = isoline::compiler::CompileLimits {}.artifactBytesPerModuleByte)
{
    auto config = configFor(Architecture::Arm64, Deterministic, {});
    config.limits.artifactBytesPerModuleByte = artifactBytesPerModuleByte;
    if (!hostRuns(Architecture::Arm64))
    {
        auto const code = compileModule(*module, config);
        if (!code)
            UNSCOPED_INFO("refused: " << describe(code.error()));
        REQUIRE(code.has_value());
        SKIP("the code is arm64's");
    }
    auto instance = CompiledInstance::create(module, config, std::move(options));
    if (!instance)
        UNSCOPED_INFO("refused: " << describe(instance.error()));
    REQUIRE(instance.has_value());
    return std::move(*instance);
}

/// @p wat compiled for arm64 and instantiated with @p options, as compiled() of its module.
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(std::string_view wat, InstanceOptions options = {})
{
    return compiled(moduleOf(wat), std::move(options));
}

/// The trap @p called ended with; none for any other ending.
[[nodiscard]] std::optional<TrapCode> trapOf(std::expected<std::vector<Value>, Abrupt> const& called)
{
    if (called)
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&called.error());
    if (trap == nullptr)
        return std::nullopt;
    return trap->code;
}

/// The integer edges every binary row is run over, as their bit patterns.
constexpr auto I32Edges = std::to_array<uint32_t>(
    { 0, 1, 2, 7, 31, 32, 33, 0x7FFF'FFFF, 0x8000'0000, 0x8000'0001, 0xFFFF'FFFE, 0xFFFF'FFFF, 0x1234'5678 });

/// @copydoc I32Edges
constexpr auto I64Edges = std::to_array<uint64_t>({ 0,
                                                    1,
                                                    2,
                                                    63,
                                                    64,
                                                    65,
                                                    0xFFFF'FFFF,
                                                    0x1'0000'0000,
                                                    0x7FFF'FFFF'FFFF'FFFF,
                                                    0x8000'0000'0000'0000,
                                                    0xFFFF'FFFF'FFFF'FFFE,
                                                    0xFFFF'FFFF'FFFF'FFFF,
                                                    0x0123'4567'89AB'CDEF });

/// One of Task 8's integer operations, by its text, and whether it is a comparison (an i32 result).
struct Operation
{
    std::string_view name; ///< Its text after the type.
    uint8_t operands;      ///< 1 or 2.
    bool isComparison;     ///< Whether it returns an i32 whatever its type.
};

/// Task 8's integer operations: every one of them a function of one module per type.
constexpr auto Operations = std::to_array<Operation>({
    { "add", 2, false },   { "sub", 2, false },  { "mul", 2, false },  { "and", 2, false },
    { "or", 2, false },    { "xor", 2, false },  { "shl", 2, false },  { "shr_s", 2, false },
    { "shr_u", 2, false }, { "rotl", 2, false }, { "rotr", 2, false }, { "eq", 2, true },
    { "ne", 2, true },     { "lt_s", 2, true },  { "lt_u", 2, true },  { "gt_s", 2, true },
    { "gt_u", 2, true },   { "le_s", 2, true },  { "le_u", 2, true },  { "ge_s", 2, true },
    { "ge_u", 2, true },   { "clz", 1, false },  { "ctz", 1, false },  { "popcnt", 1, false },
    { "eqz", 1, true },
});

} // namespace

TEST_CASE("Arm64Executed.integerRowsMatchTheReference")
{
    for (auto const type: { std::string_view { "i32" }, std::string_view { "i64" } })
    {
        INFO(type);
        auto const name = std::string { type };
        auto wat = std::string { "(module" };
        for (auto const& operation: Operations)
        {
            auto const twoOperands = operation.operands == 2;
            wat += std::format(" (func (param {0}{1}) (result {2}) ({0}.{3} (local.get 0){4}))",
                               name,
                               twoOperands ? " " + name : std::string {},
                               operation.isComparison ? std::string_view { "i32" } : type,
                               operation.name,
                               twoOperands ? " (local.get 1)" : "");
        }
        wat += ")";
        auto const module = moduleOf(wat);
        auto instance = compiled(wat);
        auto const valueOf = [&](uint64_t bits) -> Value {
            if (type == "i32")
                return I32 { static_cast<uint32_t>(bits) };
            return I64 { bits };
        };
        auto values = std::vector<uint64_t> {};
        if (type == "i32")
            values.assign(I32Edges.begin(), I32Edges.end());
        else
            values.assign(I64Edges.begin(), I64Edges.end());
        for (auto const [index, operation]: core::views::enumerate(Operations))
        {
            auto const codeIndex = static_cast<uint32_t>(index);
            for (auto const left: values)
                for (auto const right: values)
                {
                    auto arguments = std::vector { valueOf(left) };
                    if (operation.operands == 2)
                        arguments.push_back(valueOf(right));
                    else if (right != values.front())
                        continue;
                    INFO(operation.name << ' ' << left << ' ' << right);
                    CHECK(instance->call(codeIndex, arguments)
                          == runReference(module, codeIndex, arguments).outcome);
                }
        }
    }
    SECTION("br_table at count - 1, count and 2^32 - 1, and wrap, select and the extensions")
    {
        constexpr auto Wat = std::string_view { R"((module
  (func (param i32) (result i32)
    (block (block (block (block (br_table 0 1 2 3 (local.get 0))) (return (i32.const 10)))
      (return (i32.const 11))) (return (i32.const 12))) (i32.const 13))
  (func (param i64) (result i32) (i32.wrap_i64 (local.get 0)))
  (func (param i32 i32 i32) (result i32) (select (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32) (result i64) (i64.extend_i32_s (local.get 0)))
  (func (param i32) (result i64) (i64.extend_i32_u (local.get 0)))
  (func (param i64) (result i64) (i64.extend8_s (local.get 0)))
  (func (param i32) (result i32) (i32.extend16_s (local.get 0))))
)" };
        auto const module = moduleOf(Wat);
        auto instance = compiled(Wat);
        for (auto const index: { 0U, 1U, 2U, 3U, 4U, 0xFFFF'FFFFU, 0x8000'0000U })
        {
            INFO("br_table " << index);
            auto const arguments = std::vector<Value> { I32 { index } };
            CHECK(instance->call(0, arguments) == runReference(module, 0, arguments).outcome);
        }
        for (auto const value: I64Edges)
        {
            auto const arguments = std::vector<Value> { I64 { value } };
            CHECK(instance->call(1, arguments) == runReference(module, 1, arguments).outcome);
            CHECK(instance->call(5, arguments) == runReference(module, 5, arguments).outcome);
        }
        for (auto const value: I32Edges)
        {
            auto const arguments = std::vector<Value> { I32 { value } };
            for (auto const codeIndex: { 3U, 4U, 6U })
                CHECK(instance->call(codeIndex, arguments)
                      == runReference(module, codeIndex, arguments).outcome);
            auto const select = std::vector<Value> { I32 { 1 }, I32 { 2 }, I32 { value } };
            CHECK(instance->call(2, select) == runReference(module, 2, select).outcome);
        }
    }
}

TEST_CASE("Arm64Executed.callsTrapsAndImportsRun")
{
    // Direct calls with arguments past the registers and results past them through the result area, a
    // recursion to the depth limit, unreachable, and a host import.
    auto params = std::string {};
    auto args = std::string {};
    for (auto const index: std::views::iota(0, 12))
    {
        params += " i64";
        args += std::format(" (i64.const {})", index + 1);
    }
    auto sum = std::string { "(local.get 0)" };
    for (auto const index: std::views::iota(1, 12))
        sum = std::format("(i64.add {} (local.get {}))", sum, index);
    auto const wat = std::format(
        "(module (import \"host\" \"twice\" (func $twice (param i32) (result i32)))"
        " (func $sum (param{}) (result i64) {})"
        " (func (result i64) (call $sum{}))"
        " (func $many (result i32 i64 i32 i64 i32) (i32.const 1) (i64.const 2) (i32.const 3) (i64.const 4)"
        "  (i32.const 5))"
        " (func (result i64) (local $a i32) (local $b i64) (local $c i32) (local $d i64) (local $e i32)"
        "  (call $many) (local.set $e) (local.set $d) (local.set $c) (local.set $b) (local.set $a)"
        "  (i64.add (i64.add (i64.extend_i32_u (local.get $a)) (local.get $b))"
        "    (i64.add (i64.extend_i32_u (local.get $c)) (i64.add (local.get $d) (i64.extend_i32_u (local.get "
        "$e))))))"
        " (func $deep (param i32) (result i32) (call $deep (i32.add (local.get 0) (i32.const 1))))"
        " (func (result i32) (unreachable))"
        " (func (param i32) (result i32) (call $twice (local.get 0))))",
        params,
        sum,
        args);
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const address =
            store.addHostFunction(isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                                              .results = { isoline::binary::I32 } },
                                  isoline::runtime::makeHostFunction(
                                      [](isoline::runtime::HostContext& /*context*/,
                                         std::span<Value const> arguments,
                                         std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                          results[0] = I32 { 2 * std::get<I32>(arguments[0]).bits };
                                          return {};
                                      }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto instance = compiled(wat, std::move(options));
    CHECK(instance->call(1, {})
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { 78 } } });
    CHECK(instance->call(3, {})
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { 15 } } });
    CHECK(trapOf(instance->call(4, std::vector<Value> { I32 { 0 } })) == TrapCode::CallStackExhausted);
    CHECK(trapOf(instance->call(5, {})) == TrapCode::Unreachable);
    CHECK(instance->call(6, std::vector<Value> { I32 { 21 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 42 } } });
    // The instance still runs after every trap.
    CHECK(instance->call(1, {})
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { 78 } } });
}

TEST_CASE("Arm64Executed.resultAreaPastTheImmediateReach")
{
    // 600 i64 parameters put the entry adapter's result area past an add's 12 bits (sp + high, lsl #12, then
    // the low part); the four results come back through it, called from the host and from wasm.
    constexpr auto Parameters = 600;
    auto params = std::string {};
    auto args = std::string {};
    for (auto const index: std::views::iota(0, Parameters))
    {
        params += " i64";
        args += std::format(" (i64.const {})", index);
    }
    auto const wat = std::format("(module (func $many (param{0}) (result i64 i64 i64 i64)"
                                 "  (local.get 0) (local.get 1) (local.get 598) (local.get 599))"
                                 " (func (result i64 i64 i64 i64) (call $many{1})))",
                                 params,
                                 args);
    auto const module = moduleOf(wat);
    auto instance = compiled(wat);
    auto arguments = std::vector<Value> {};
    for (auto const index: std::views::iota(0, Parameters))
        arguments.emplace_back(I64 { static_cast<uint64_t>(index) * 3 });
    CHECK(instance->call(0, arguments) == runReference(module, 0, arguments).outcome);
    CHECK(instance->call(1, {}) == runReference(module, 1, {}).outcome);
}

TEST_CASE("Arm64Executed.cellsPastTheImmediateReach")
{
    // 33 results back through the adapter's cells, and 33 arguments and results through a host import's:
    // past stp's reach from one base, so the CellCursor advances it.
    constexpr auto Count = 33;
    auto results = std::string {};
    auto constants = std::string {};
    auto arguments = std::string {};
    for (auto const index: std::views::iota(0, Count))
    {
        results += " i64";
        constants += std::format(" (i64.const {})", (index * 7) + 1);
        arguments += std::format(" (local.get {})", index);
    }
    auto const wat = std::format("(module (import \"host\" \"h\" (func $h (param{0}) (result{0})))"
                                 " (func (result{0}){1})"
                                 " (func (param{0}) (result{0}) (call $h{2})))",
                                 results,
                                 constants,
                                 arguments);
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto type = isoline::binary::FuncType {};
        type.params.assign(Count, isoline::binary::I64);
        type.results.assign(Count, isoline::binary::I64);
        // Each result is its argument plus its position: every cell read and written at its own place.
        auto const address = store.addHostFunction(
            type,
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> values,
                   std::span<Value> out) noexcept -> std::expected<void, Abrupt> {
                    for (auto const index: std::views::iota(std::size_t { 0 }, values.size()))
                        out[index] = I64 { std::get<I64>(values[index]).bits + index };
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto instance = compiled(wat, std::move(options));
    auto expected = std::vector<Value> {};
    for (auto const index: std::views::iota(0, Count))
        expected.emplace_back(I64 { static_cast<uint64_t>((index * 7) + 1) });
    CHECK(instance->call(0, {}) == std::expected<std::vector<Value>, Abrupt> { expected });
    auto inputs = std::vector<Value> {};
    auto echoed = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { Count }))
    {
        inputs.emplace_back(I64 { 1'000 * index });
        echoed.emplace_back(I64 { (1'000 * index) + index });
    }
    CHECK(instance->call(1, inputs) == std::expected<std::vector<Value>, Abrupt> { echoed });
}

TEST_CASE("Arm64Executed.hostStackPastTheImmediateReach")
{
    // A host import of 2'060 i64 parameters and as many results, past raised DecodeLimits: its last stack
    // arguments lie past ldr's scaled reach from sp, and its last stack results past str's, beyond the
    // result area; both reached through x16. Each result is its argument plus its position.
    constexpr auto Count = 2'060;
    auto types = std::string {};
    auto arguments = std::string {};
    for (auto const index: std::views::iota(0, Count))
    {
        types += " i64";
        arguments += std::format(" (local.get {})", index);
    }
    auto const wat = std::format("(module (import \"host\" \"h\" (func $h (param{0}) (result{0})))"
                                 " (func (param{0}) (result{0}) (call $h{1})))",
                                 types,
                                 arguments);
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto limits = isoline::binary::DecodeLimits {};
    limits.maxParams = 4'000;
    limits.maxResults = 4'000;
    auto const module = isoline::validate::ValidatedModule::load(*bytes, isoline::FeatureSet::all(), limits);
    REQUIRE(module.has_value());
    auto options = InstanceOptions {};
    // The caller's frame holds its 2'060 parameters and the call's 2'060 arguments and results: past the
    // harness's 4'096 stack values.
    options.limits.maxStackValues = 16'384;
    options.imports = [](isoline::runtime::Store& store) {
        auto type = isoline::binary::FuncType {};
        type.params.assign(Count, isoline::binary::I64);
        type.results.assign(Count, isoline::binary::I64);
        auto const address = store.addHostFunction(
            type,
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> values,
                   std::span<Value> out) noexcept -> std::expected<void, Abrupt> {
                    for (auto const index: std::views::iota(std::size_t { 0 }, values.size()))
                        out[index] = I64 { std::get<I64>(values[index]).bits + index };
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    // A wide signature's marshalling, a few instructions per byte of its encoding, outgrows the default cap.
    auto instance = compiled(*module, std::move(options), 64);
    auto inputs = std::vector<Value> {};
    auto echoed = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { Count }))
    {
        inputs.emplace_back(I64 { 1'000 * index });
        echoed.emplace_back(I64 { (1'000 * index) + index });
    }
    auto const called = instance->call(0, inputs);
    REQUIRE(called.has_value());
    REQUIRE(called->size() == echoed.size());
    // The first result off its place, if any: where a slot's offset went wrong.
    auto const mismatch = std::ranges::mismatch(*called, echoed);
    INFO("first wrong result at " << std::distance(called->begin(), mismatch.in1));
    CHECK(mismatch.in1 == called->end());
}

TEST_CASE("Arm64Executed.interruptStopsLoops")
{
    struct Row
    {
        std::string_view name;
        std::string_view wat;
    };
    auto const rows = std::vector<Row> {
        { "(loop br 0)", "(module (func (loop $l (br $l))))" },
        { "br_table loop", "(module (func (local i32) (loop $l (br_table $l $l (local.get 0)))))" },
        { "self-recursion",
          R"((module (func $rec (param i32)
  (if (local.get 0) (then (call $rec (i32.sub (local.get 0) (i32.const 1))))))
  (func (loop $l (call $rec (i32.const 40)) (br $l)))))" },
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto limits = HarnessLimits;
        limits.maxSteps = uint64_t { 4'000'000'000 };
        auto instance = compiled(row.wat, InstanceOptions { .limits = limits });
        auto const interrupter = instance->store().interrupter();
        auto const codeIndex = static_cast<uint32_t>(moduleOf(row.wat)->module().code.size() - 1);
        // The interrupter signals when it is done, so that the join has a deadline: a thread that never
        // finishes is detached and reported rather than hanging the suite (it owns its promise).
        auto interrupted = std::make_shared<std::promise<void>>();
        auto done = interrupted->get_future();
        auto thread = std::thread { [interrupter, interrupted] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
            interrupter->interrupt();
            interrupted->set_value();
        } };
        auto const started = std::chrono::steady_clock::now();
        auto const called = instance->call(codeIndex, {});
        auto const elapsed = std::chrono::steady_clock::now() - started;
        auto const joinable = done.wait_for(std::chrono::seconds { 5 }) == std::future_status::ready;
        CHECK(joinable);
        if (joinable)
            thread.join();
        else
            thread.detach();
        CHECK(trapOf(called) == TrapCode::Interrupted);
        CHECK(elapsed < std::chrono::seconds { 1 });
    }
}

namespace
{

/// What each callee-saved register is set to around the trampoline: its file and number in the low bits.
[[nodiscard]] constexpr uint64_t sentinelOf(isoline::compiler::machine::PhysicalRegister reg) noexcept
{
    auto const file = reg.registerClass == isoline::compiler::machine::RegisterClass::Float ? 0x100U : 0U;
    return 0x5eed'0000'0000'0000ULL | file | reg.number;
}

/// A thunk of EntryTrampoline's signature around @p trampoline, in arm64 code: it saves x19–x28 and d8–d15,
/// sets each to its sentinel, calls the trampoline with its own arguments, stores what each holds after into
/// observed() (x19 … x28, then d8 … d15), restores and returns the trampoline's status.
class SentinelThunk
{
  public:
    explicit SentinelThunk(isoline::compiler::EntryTrampoline trampoline)
    {
        namespace arm64 = isoline::compiler::arm64;
        using isoline::compiler::machine::MachineOperand;
        for (auto const number: std::views::iota(19, 29))
            _preserved.push_back(arm64::physical(static_cast<arm64::GeneralRegister>(number)));
        for (auto const number: std::views::iota(8, 16))
            _preserved.push_back(arm64::physical(static_cast<arm64::FloatRegister>(number)));
        auto arena = std::pmr::monotonic_buffer_resource {};
        auto buffer = isoline::compiler::machine::CodeBuffer { arena };
        auto assembler = arm64::BufferAssembler { buffer, {} };
        auto const operandOf = [](isoline::compiler::machine::PhysicalRegister reg) {
            return MachineOperand { isoline::compiler::machine::RegisterOperand {
                .name = isoline::compiler::machine::RegisterName::of(reg) } };
        };
        auto const general = [&](arm64::GeneralRegister reg) {
            return operandOf(arm64::physical(reg));
        };
        auto const at = [](arm64::GeneralRegister base, int64_t displacement) {
            return MachineOperand { isoline::compiler::machine::MemoryOperand {
                .base = isoline::compiler::machine::RegisterName::of(arm64::physical(base)),
                .displacement = displacement } };
        };
        auto const emit = [&](arm64::Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
            assembler.emit(mnemonic, std::span { operands.begin(), operands.size() });
        };
        auto const constant = [&](arm64::GeneralRegister reg, uint64_t value) {
            arm64::expandConstant(assembler, reg, value, arm64::OperandWidth::X64, arena);
        };
        constexpr auto Frame = int64_t { 16 + (18 * 8) };
        emit(arm64::Mnemonic::StpXPreIndex,
             { general(arm64::GeneralRegister::FramePointer),
               general(arm64::GeneralRegister::LinkRegister),
               at(arm64::GeneralRegister::StackPointer, -Frame) });
        emit(arm64::Mnemonic::AddImmediateX,
             { general(arm64::GeneralRegister::FramePointer),
               general(arm64::GeneralRegister::StackPointer),
               isoline::compiler::machine::Immediate { .value = 0 },
               isoline::compiler::machine::Immediate { .value = 0 } });
        for (auto const [index, reg]: core::views::enumerate(_preserved))
            emit(reg.registerClass == isoline::compiler::machine::RegisterClass::Float
                     ? arm64::Mnemonic::StrD
                     : arm64::Mnemonic::StrX,
                 { operandOf(reg),
                   at(arm64::GeneralRegister::StackPointer, 16 + (8 * static_cast<int64_t>(index))) });
        // x0–x4 are the trampoline's arguments: x16 and x17 carry the sentinels and the addresses.
        for (auto const reg: _preserved)
        {
            if (reg.registerClass == isoline::compiler::machine::RegisterClass::General)
            {
                constant(static_cast<arm64::GeneralRegister>(reg.number), sentinelOf(reg));
                continue;
            }
            constant(arm64::GeneralRegister::X16, sentinelOf(reg));
            emit(arm64::Mnemonic::FmovDX, { operandOf(reg), general(arm64::GeneralRegister::X16) });
        }
        constant(arm64::GeneralRegister::X16, reinterpret_cast<std::uintptr_t>(trampoline));
        emit(arm64::Mnemonic::Blr, { general(arm64::GeneralRegister::X16) });
        constant(arm64::GeneralRegister::X16, reinterpret_cast<std::uintptr_t>(_observed.data()));
        for (auto const [index, reg]: core::views::enumerate(_preserved))
            emit(reg.registerClass == isoline::compiler::machine::RegisterClass::Float
                     ? arm64::Mnemonic::StrD
                     : arm64::Mnemonic::StrX,
                 { operandOf(reg), at(arm64::GeneralRegister::X16, 8 * static_cast<int64_t>(index)) });
        for (auto const [index, reg]: core::views::enumerate(_preserved))
            emit(reg.registerClass == isoline::compiler::machine::RegisterClass::Float
                     ? arm64::Mnemonic::LdrD
                     : arm64::Mnemonic::LdrX,
                 { operandOf(reg),
                   at(arm64::GeneralRegister::StackPointer, 16 + (8 * static_cast<int64_t>(index))) });
        emit(arm64::Mnemonic::LdpXPostIndex,
             { general(arm64::GeneralRegister::FramePointer),
               general(arm64::GeneralRegister::LinkRegister),
               at(arm64::GeneralRegister::StackPointer, Frame) });
        emit(arm64::Mnemonic::Ret, {});
        REQUIRE(buffer.resolve().has_value());
        auto padded = std::vector<std::byte>(16, std::byte { 0 });
        std::ranges::copy(std::as_bytes(buffer.bytes()), std::back_inserter(padded));
        auto sealed = isoline::execution::PortableCodeMemory {}.seal(padded);
        REQUIRE(sealed.has_value());
        _sealed = std::move(*sealed);
    }

    SentinelThunk(SentinelThunk const&) = delete;
    SentinelThunk(SentinelThunk&&) = delete;
    SentinelThunk& operator=(SentinelThunk const&) = delete;
    SentinelThunk& operator=(SentinelThunk&&) = delete;
    ~SentinelThunk() = default;

    /// The thunk.
    [[nodiscard]] isoline::compiler::EntryTrampoline entry() const noexcept
    {
        return reinterpret_cast<isoline::compiler::EntryTrampoline>(
            reinterpret_cast<std::uintptr_t>(_sealed->code().data() + 16));
    }

    /// Checks that every register held its sentinel after the trampoline (a Float one its low 64 bits, all
    /// AAPCS64 preserves), and clears what it observed.
    void checkRestored()
    {
        for (auto const [index, reg]: core::views::enumerate(_preserved))
        {
            INFO((reg.registerClass == isoline::compiler::machine::RegisterClass::Float ? "d" : "x")
                 << int { reg.number });
            CHECK(_observed[static_cast<std::size_t>(index)] == sentinelOf(reg));
        }
        _observed.fill(0);
    }

  private:
    std::vector<isoline::compiler::machine::PhysicalRegister> _preserved;
    std::array<uint64_t, 18> _observed {};
    std::unique_ptr<isoline::execution::ISealedCode> _sealed;
};

} // namespace

TEST_CASE("Arm64Trampoline.trapExitRestoresCalleeSaved")
{
    // A function that uses every callee-saved register the allocator may (values live across a call), and one
    // that traps from below such a frame: both ways out of the trampoline leave x19–x28 and d8–d15 as they
    // found them. The eight f64 parameters arrive in v0–v7 and are read after the call, so they live in
    // d8–d15 (or their slots) when the trap leaves the function's own epilogue unrun.
    constexpr auto Wat = std::string_view { R"((module
  (func $leaf)
  (func (param i64 f64 f64 f64 f64 f64 f64 f64 f64) (result i64)
    (local i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (local.set 9 (i64.add (local.get 0) (i64.const 1))) (local.set 10 (i64.add (local.get 0) (i64.const 2)))
    (local.set 11 (i64.add (local.get 0) (i64.const 3))) (local.set 12 (i64.add (local.get 0) (i64.const 4)))
    (local.set 13 (i64.add (local.get 0) (i64.const 5))) (local.set 14 (i64.add (local.get 0) (i64.const 6)))
    (local.set 15 (i64.add (local.get 0) (i64.const 7))) (local.set 16 (i64.add (local.get 0) (i64.const 8)))
    (local.set 17 (i64.add (local.get 0) (i64.const 9))) (local.set 18 (i64.add (local.get 0) (i64.const 10)))
    (call $leaf)
    (if (i64.eqz (local.get 0)) (then (unreachable)))
    (i64.add (i64.extend_i32_u (i32.add (i32.add (i32.add (f64.lt (local.get 1) (f64.const 0))
                                                          (f64.lt (local.get 2) (f64.const 0)))
                                                 (i32.add (f64.lt (local.get 3) (f64.const 0))
                                                          (f64.lt (local.get 4) (f64.const 0))))
                                        (i32.add (i32.add (f64.lt (local.get 5) (f64.const 0))
                                                          (f64.lt (local.get 6) (f64.const 0)))
                                                 (i32.add (f64.lt (local.get 7) (f64.const 0))
                                                          (f64.lt (local.get 8) (f64.const 0))))))
    (i64.add (local.get 9) (i64.add (local.get 10) (i64.add (local.get 11) (i64.add (local.get 12)
      (i64.add (local.get 13) (i64.add (local.get 14) (i64.add (local.get 15) (i64.add (local.get 16)
      (i64.add (local.get 17) (local.get 18)))))))))))))
)" };
    // i64 n, then eight positive f64s: no f64.lt is true, so the sum is the i64 locals' alone.
    auto const argumentsOf = [](uint64_t first) {
        auto arguments = std::vector<Value> { I64 { first } };
        for (auto const index: std::views::iota(1, 9))
            arguments.emplace_back(F64 { std::bit_cast<uint64_t>(0.5 * index) });
        return arguments;
    };
    auto instance = compiled(Wat);
    auto thunk = SentinelThunk { instance->code().trampoline() };
    auto const returned = instance->callThrough(thunk.entry(), 1, argumentsOf(1));
    CHECK(returned == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { 65 } } });
    thunk.checkRestored();
    CHECK(trapOf(instance->callThrough(thunk.entry(), 1, argumentsOf(0))) == TrapCode::Unreachable);
    thunk.checkRestored();
}

TEST_CASE("Arm64Frame.spillsBeyondTheImmediateRange")
{
    // 5'000 values live at once, each spilled (40'000 bytes of slots): slots past the scaled 12-bit offset's
    // 32'760 bytes are reached through x16 (add x16, sp, #hi, lsl #12); the sum is the reference's.
    constexpr auto Values = 5'000;
    auto wat = std::string { "(module (func (param i64) (result i64)" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, Values))
        wat += std::format(" (i64.add (local.get 0) (i64.const {}))", index);
    for ([[maybe_unused]] auto const index: std::views::iota(1, Values))
        wat += " (i64.add)";
    wat += "))";
    auto const module = moduleOf(wat);
    // On every host: some slot is reached through add x16, sp, #hi, lsl #12.
    auto const code = compileModule(*module, configFor(Architecture::Arm64, Deterministic, {}));
    REQUIRE(code.has_value());
    auto const& bytes = (*code)->compiled().code;
    auto reachesPast = false;
    for (auto const offset: std::views::iota(std::size_t { 0 }, bytes.size() / 4))
    {
        auto word = uint32_t { 0 };
        std::memcpy(&word, bytes.data() + (offset * 4), sizeof(word));
        // add (immediate), 64-bit, shifted by 12: sf 1, op 0, S 0, sh 1; Rn sp (31), Rd x16.
        reachesPast =
            reachesPast
            || ((word & 0xFFC0'0000U) == 0x9140'0000U && ((word >> 5) & 31) == 31 && (word & 31) == 16);
    }
    CHECK(reachesPast);
    auto limits = HarnessLimits;
    limits.maxStackValues = uint64_t { 2 } * Values;
    auto instance = compiled(wat, InstanceOptions { .limits = limits });
    auto const arguments = std::vector<Value> { I64 { 3 } };
    CHECK(instance->call(0, arguments)
          == runReference(module, 0, arguments, InstanceOptions { .limits = limits }).outcome);
}
