// SPDX-License-Identifier: Apache-2.0
//
// The runtime stubs out of host memory: under an allocator that refuses everything (AllocationCounter.cpp,
// whose replaced operator new is the whole program's, hence this binary), a stub that allocates refuses with
// a trap left pending, as CallHost does, and never ends the process: every stub is noexcept, so a
// std::bad_alloc that left one would terminate. Nothing is asserted inside a refusal: Catch2 allocates.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::compiler::ExecutionState;
using isoline::compiler::InstanceContext;
using isoline::compiler::RuntimeStub;
using isoline::execution::StubStatus;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::InstanceOptions;
using isoline::runtime::TrapCode;
using isoline::testing::AllocationLimit;

namespace
{

/// The instance the stubs are called in: no code of its own is run.
constexpr auto StubModule = std::string_view { "(module (func))" };

/// The trap @p instance's record holds for the stub that returned Pending last.
[[nodiscard]] std::optional<TrapCode> pendingTrapOf(CompiledInstance& instance)
{
    auto const& abrupt = instance.record().abrupt;
    if (!abrupt)
        return std::nullopt;
    auto const* trap = std::get_if<isoline::runtime::Trap>(&*abrupt);
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

} // namespace

TEST_CASE("RuntimeStubs.throwRefusesHostMemoryWithATrap", "[host-memory]")
{
    // A tag with a payload, whose values the stub copies out of the scratch first, and one without, for which
    // the store's exception arena is the first allocation: either refused, the throw traps
    // CallStackExhausted (a resource exhausted, as the spec allows), as CallHost's refusal does.
    auto tags = std::array<isoline::runtime::TagAddr, 2> {};
    auto options = InstanceOptions {};
    options.imports = [&tags](isoline::runtime::Store& store) {
        auto const empty = store.internType(isoline::binary::FuncType {});
        auto const pair = store.internType(isoline::binary::FuncType {
            .params = { isoline::binary::I32, isoline::binary::I64 }, .results = {} });
        tags = { store.addTag(empty).value(), store.addTag(pair).value() };
        return std::vector<isoline::runtime::ExternValue> {};
    };
    auto created = CompiledInstance::create(
        isoline::execution::testing::moduleOf(StubModule),
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {}),
        std::move(options));
    REQUIRE(created.has_value());
    auto& instance = **created;
    REQUIRE(instance.state().hostScratchCapacity >= 2);
    auto const entry = isoline::execution::rowOf(RuntimeStub::Throw).entry;
    for (auto const tag: { uint64_t { 1 }, uint64_t { 0 } })
    {
        INFO("tag " << tag);
        auto status = uint64_t { 0 };
        instance.lent([&](ExecutionState& state, InstanceContext const& context) {
            auto withTags = context;
            withTags.tags = tags.data();
            auto const words = std::array { tag };
            auto const refuseAll = AllocationLimit { 0 };
            status = isoline::execution::testing::callStub(entry, state, withTags, words).status;
        });
        CHECK(status == std::to_underlying(StubStatus::Pending));
        CHECK(pendingTrapOf(instance) == TrapCode::CallStackExhausted);
        CHECK(instance.store().liveExceptions() == 0);
        instance.record().abrupt.reset();
    }
}

TEST_CASE("RuntimeStubs.callHostRefusesHostMemoryWithATrap", "[host-memory]")
{
    // CallHost lays a call's values out in InlineCells, which draws on the heap past its 16 inline cells: a
    // host function of 12 parameters and 8 results, and one of 20 parameters and none, each wider than that.
    // Either refused, the call traps CallStackExhausted (a resource exhausted, as the spec allows) left
    // pending, the host never runs, and the process lives: the stub is noexcept, so a bad_alloc leaving it
    // would end it.
    auto const i32s = [](std::size_t count) {
        return std::vector(count, isoline::binary::I32);
    };
    auto calls = std::size_t { 0 };
    auto functions = std::array<isoline::runtime::FuncAddr, 2> {};
    auto options = InstanceOptions {};
    options.imports = [&](isoline::runtime::Store& store) {
        auto const counted =
            isoline::runtime::makeHostFunction([&calls](isoline::runtime::HostContext&,
                                                        std::span<isoline::runtime::Value const>,
                                                        std::span<isoline::runtime::Value>) noexcept
                                                   -> std::expected<void, isoline::runtime::Abrupt> {
                ++calls;
                return {};
            });
        functions = {
            store
                .addHostFunction(isoline::binary::FuncType { .params = i32s(12), .results = i32s(8) },
                                 counted)
                .value(),
            store.addHostFunction(isoline::binary::FuncType { .params = i32s(20), .results = {} }, counted)
                .value(),
        };
        return std::vector<isoline::runtime::ExternValue> {};
    };
    auto created = CompiledInstance::create(
        isoline::execution::testing::moduleOf(StubModule),
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {}),
        std::move(options));
    REQUIRE(created.has_value());
    auto& instance = **created;
    REQUIRE(instance.state().hostScratchCapacity >= 20);
    auto const entry = isoline::execution::rowOf(RuntimeStub::CallHost).entry;
    for (auto const function: functions)
    {
        INFO("function " << function);
        auto status = uint64_t { 0 };
        instance.lent([&](ExecutionState& state, InstanceContext const& context) {
            auto const words = std::array { uint64_t { function } };
            auto const refuseAll = AllocationLimit { 0 };
            status = isoline::execution::testing::callStub(entry, state, context, words).status;
        });
        CHECK(status == std::to_underlying(StubStatus::Pending));
        CHECK(pendingTrapOf(instance) == TrapCode::CallStackExhausted);
        CHECK(calls == 0);
        instance.record().abrupt.reset();
    }
}

TEST_CASE("RuntimeStubs.allocateObjectRefusesHostMemoryWithATrap", "[host-memory]")
{
    // AllocateObject decodes its operands' types, then their values, into vectors of the host's heap: either
    // refused (struct.new's types of its one field, struct.new_default's room for the new object's reference,
    // its types being none), the allocation traps CallStackExhausted (a resource exhausted, as the spec
    // allows) left pending, as CallHost's refusal does, and the process lives.
    auto created = CompiledInstance::create(
        isoline::execution::testing::moduleOf("(module (type $s (struct (field i32))) (func))"),
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {}),
        InstanceOptions {});
    REQUIRE(created.has_value());
    auto& instance = **created;
    auto const entry = isoline::execution::rowOf(RuntimeStub::AllocateObject).entry;
    for (auto const opcode: { isoline::binary::Opcode::StructNew, isoline::binary::Opcode::StructNewDefault })
    {
        INFO("opcode " << std::to_underlying(opcode));
        auto status = uint64_t { 0 };
        instance.lent([&](ExecutionState& state, InstanceContext const& context) {
            auto const words =
                std::array { uint64_t { std::to_underlying(opcode) }, uint64_t { 0 }, uint64_t { 0 } };
            auto const refuseAll = AllocationLimit { 0 };
            status = isoline::execution::testing::callStub(entry, state, context, words).status;
        });
        CHECK(status == std::to_underlying(StubStatus::Pending));
        CHECK(pendingTrapOf(instance) == TrapCode::CallStackExhausted);
        instance.record().abrupt.reset();
    }
}
