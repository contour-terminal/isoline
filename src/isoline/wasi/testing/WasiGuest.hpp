// SPDX-License-Identifier: Apache-2.0
#pragma once
// A guest of the WASI host in a test (P14a Task 13): its component, the host defined on a linker, a store
// with its WasiContext, and calls the test drives to their end on one thread, turning the store's loop, the
// event loop and the file system's executors in turn.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

namespace isoline::wasi::testing
{

/// How a driven call ended.
enum class CallEnd : uint8_t
{
    Blocked,  ///< Nothing can move it on: the guest waits for something the test has not given it yet.
    Returned, ///< It returned.
    Failed,   ///< It failed (a trap, a host failure), and the store locked down.
};

/// What a driven call came to.
struct DrivenCall
{
    CallEnd end = CallEnd::Blocked;   ///< How it ended.
    std::optional<uint32_t> value {}; ///< Its u32 result, when it returned one.
};

/// The bytes of the component @p source gives as text (REQUIREd to compile).
[[nodiscard]] inline std::vector<std::byte> componentBytes(std::string_view source)
{
    auto bytes =
        isoline::text::compileText(source, isoline::text::TextLimits {}, isoline::component::text::Forms);
    if (!bytes)
        UNSCOPED_INFO(std::format("{}:{}", bytes.error().position.line, bytes.error().position.column));
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// One guest over a WasiFixture's services.
class GuestRig
{
  public:
    /// Instantiates @p guest over a WasiHost of @p fixture's services, its store's context of @p grants, in a
    /// store of @p storeConfig (its caps: the memory tests' lower handle cap).
    GuestRig(WasiFixture& fixture,
             std::string_view guest,
             Grants grants = {},
             WasiLimits limits = {},
             isoline::component::api::ComponentConfig storeConfig = {}):
        _fixture { &fixture }, _host { fixture.services(), limits }
    {
        namespace api = isoline::component::api;
        namespace fixtures = isoline::component::runtime::testing;
        _component.emplace(_harness.load(
            componentBytes(guest),
            api::ComponentConfig {
                .features = fixtures::asyncOptions(isoline::api::ExecutionEngine::Reference)
                                .features.with(isoline::component::ComponentFeature::MoreAsyncBuiltins) }));
        REQUIRE(_host.define(_linker).has_value());
        auto context =
            fixture.run(WasiContext::create(fixture.services(), std::move(grants), limits, nullptr));
        REQUIRE(context.has_value());
        _context = context->get();
        _store = std::make_unique<api::ComponentStore>(
            _harness.engine, _harness.allocator, storeConfig, std::move(*context));
        _instance.emplace(api::testing::instanceOf(_store->instantiate(*_component, _linker)));
    }

    /// Starts @p name with the u32 @p args and drives it until it ends or blocks.
    [[nodiscard]] DrivenCall call(std::string_view name, std::vector<uint32_t> const& args = {})
    {
        return callWith(name, [&args](isoline::component::canonical::ValueBuilder& builder) {
            for (auto const arg: args)
                builder.scalar(arg);
        });
    }

    /// Starts @p name with the arguments @p build writes and drives it until it ends or blocks.
    [[nodiscard]] DrivenCall callWith(
        std::string_view name, std::function<void(isoline::component::canonical::ValueBuilder&)> const& build)
    {
        namespace api = isoline::component::api;
        auto const function = api::testing::lookup(*_instance, name);
        REQUIRE(function.has_value());
        auto builder = _instance->argumentsFor(*function);
        REQUIRE(builder.has_value());
        build(*builder);
        auto const built = builder->finish();
        REQUIRE(built.has_value());
        auto pending = _store->callAsync(*function, *built);
        if (!pending)
            return DrivenCall { .end = CallEnd::Failed };
        _pending.emplace(std::move(*pending));
        return resume();
    }

    /// Drives the call started last on, until it ends or blocks again.
    [[nodiscard]] DrivenCall resume()
    {
        namespace api = isoline::component::api;
        REQUIRE(_pending.has_value());
        drive();
        switch (_pending->state())
        {
            case api::PendingState::Running: return DrivenCall { .end = CallEnd::Blocked };
            case api::PendingState::Returned: break;
            case api::PendingState::Cancelled:
            case api::PendingState::Failed: return DrivenCall { .end = CallEnd::Failed };
        }
        auto results = _pending->takeResults();
        REQUIRE(results.has_value());
        auto driven = DrivenCall { .end = CallEnd::Returned };
        if (results->rootCount() == 1)
            driven.value = results->root(0).scalar<uint32_t>();
        return driven;
    }

    /// Turns the store's loop, the event loop and the file system's executors until none moves.
    void drive()
    {
        auto idleRounds = 0;
        // Bounded: a guest that spins forever fails the test rather than hang it.
        for ([[maybe_unused]] auto const round: std::views::iota(0, 100'000))
        {
            auto moved = std::size_t { 0 };
            auto const ticked = _store->tick();
            if (ticked && *ticked == isoline::component::api::TickResult::Ran)
                ++moved;
            moved += _fixture->eventLoop().runUntilIdle();
            while (_fixture->files().step())
                ++moved;
            idleRounds = moved == 0 ? idleRounds + 1 : 0;
            if (idleRounds >= 3)
                return;
        }
        FAIL("the store and the loops kept moving");
    }

    /// The store.
    [[nodiscard]] isoline::component::api::ComponentStore& store() noexcept { return *_store; }

    /// The store's WASI context.
    [[nodiscard]] WasiContext& context() noexcept { return *_context; }

    /// The host.
    [[nodiscard]] WasiHost const& host() const noexcept { return _host; }

    /// Ends the store now (its host ends, its pumps abandoned).
    void endStore()
    {
        _pending.reset();
        _instance.reset();
        _store.reset();
    }

  private:
    WasiFixture* _fixture;
    isoline::component::api::testing::ApiHarness _harness {};
    WasiHost _host;
    isoline::component::api::Linker _linker { isoline::component::api::ComponentConfig {} };
    std::optional<isoline::component::api::Component> _component {};
    WasiContext* _context = nullptr;
    std::unique_ptr<isoline::component::api::ComponentStore> _store {};
    std::optional<isoline::component::api::ComponentInstance> _instance {};
    std::optional<isoline::component::api::PendingCall> _pending {};
};

} // namespace isoline::wasi::testing
