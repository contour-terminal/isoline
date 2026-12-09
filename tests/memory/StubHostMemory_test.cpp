// SPDX-License-Identifier: Apache-2.0
//
// The runtime stubs out of host memory: under an allocator that refuses everything (AllocationCounter.cpp,
// whose replaced operator new is the whole program's, hence this binary), a stub that allocates refuses with
// a trap left pending, as CallHost does, and never ends the process: every stub is noexcept, so a
// std::bad_alloc that left one would terminate. Nothing is asserted inside a refusal: Catch2 allocates.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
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
