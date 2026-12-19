// SPDX-License-Identifier: Apache-2.0
//
// isoline-calls-runner <kind> <calls>, a kind of KindTable
//
// Isoline's side of the host call benchmark (docs/design/typed-host-calls.md): the time of one call of
// IdentityModule on the compiled engine, through api::Store::call() (checked) and through api::TypedCall, on
// the main thread (typed) and on one of its own (typed-thread); and the time of one step that every call has
// to make and no handle can make ahead, in the same loop: reading the thread's key (thread-key) and the
// floating-point control register (float-control). The typed calls of ShapesModule's signatures are published
// beside them (typed-none, typed-mixed, typed-swap, typed-vector). And the other direction
// (docs/design/typed-host-functions.md): a guest's call of GuestCallsModule's import, made by
// makeHostFunction() (guest-generic) and by makeTypedHostFunction() (guest-typed), and the same loop in C++
// through a function pointer, the floor (guest-floor). Prints `<kind> <ns> <checksum>`.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>

#include <CallGuest.hpp>
#include <GuestRun.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

using isoline::benchmarks::CallTime;

/// Ends the process with @p step named: a benchmark has nothing to recover.
[[noreturn]] void fail(std::string_view step)
{
    std::println(stderr, "isoline-calls-runner: {} failed", step);
    std::_Exit(EXIT_FAILURE);
}

/// The compiled engine with a guest in a store, made on the thread that calls it.
class Subject
{
  public:
    /// @param guest The guest's bytes.
    /// @param imports What it imports.
    explicit Subject(std::span<uint8_t const> guest = isoline::benchmarks::IdentityModule,
                     isoline::api::Imports const& imports = isoline::api::Imports {}):
        _engine { isoline::benchmarks::configuredForEngine(
            isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled },
            isoline::api::HostCpuFeatureProbe {}.features()) },
        _allocator { _engine.defaultMemoryAllocator() },
        _store { _engine, *_allocator }
    {
        if (!_engine.prepareThread())
            fail("preparing the thread");
        auto const module = _engine.load(std::as_bytes(guest));
        if (!module)
            fail("loading the guest");
        auto const instance = _store.instantiate(*module, imports);
        if (!instance)
            fail("instantiating the guest");
        _instance.emplace(*instance);
    }

    [[nodiscard]] isoline::api::Store& store() noexcept { return _store; }
    [[nodiscard]] isoline::api::Instance const& instance() const noexcept { return *_instance; }

  private:
    isoline::api::Engine _engine;
    std::unique_ptr<isoline::api::IMemoryAllocator> _allocator;
    isoline::api::Store _store;
    std::optional<isoline::api::Instance> _instance;
};

/// api::Store::call(): every argument and result a tagged value, checked against the function's type.
CallTime timeChecked(uint32_t calls)
{
    auto subject = Subject {};
    auto const run = subject.instance().function(isoline::benchmarks::IdentityExport);
    if (!run)
        fail("finding the guest's export");
    return isoline::benchmarks::timeCalls(calls, [&](uint32_t value) {
        auto const arguments = std::array { isoline::api::Value { isoline::api::I32 { value } } };
        auto results = std::array { isoline::api::Value { isoline::api::I32 {} } };
        if (!subject.store().call(*run, arguments, results))
            fail("a checked call");
        auto const* const result = std::get_if<isoline::api::I32>(results.data());
        if (result == nullptr)
            fail("a checked call");
        return result->bits;
    });
}

/// api::TypedCall: the arguments and the result in registers, the signature checked once.
CallTime timeTyped(uint32_t calls)
{
    auto subject = Subject {};
    auto const run = subject.instance().typed<uint32_t(uint32_t)>(isoline::benchmarks::IdentityExport);
    if (!run)
        fail("making the typed call");
    return isoline::benchmarks::timeCalls(calls, [&](uint32_t value) {
        auto const result = run->call(subject.store(), value);
        if (!result) [[unlikely]]
            fail("a typed call");
        return *result;
    });
}

/// The typed calls of ShapesModule's export @p name, of the C++ signature @p Signature, each made and read by
/// @p once: given the call, the store and the last result plus one, it returns what the call gave back.
template <typename Signature, typename Once>
CallTime timeShape(std::string_view name, uint32_t calls, Once const& once)
{
    auto subject = Subject { isoline::benchmarks::ShapesModule };
    auto const run = subject.instance().typed<Signature>(name);
    if (!run)
        fail("making the typed call");
    return isoline::benchmarks::timeCalls(calls, [&](uint32_t value) {
        auto const result = once(*run, subject.store(), value);
        if (!result) [[unlikely]]
            fail("a typed call");
        return *result;
    });
}

CallTime timeNone(uint32_t calls)
{
    return timeShape<void()>("none", calls, [](auto const& run, auto& store, uint32_t value) {
        return run.call(store).transform([&] { return value; });
    });
}

CallTime timeMixed(uint32_t calls)
{
    return timeShape<uint32_t(uint32_t, uint64_t, float, double, uint32_t, uint64_t, float, double)>(
        "mixed", calls, [](auto const& run, auto& store, uint32_t value) {
            return run.call(store, 1, 2, 3.0F, 4.0, value, 6, 7.0F, 8.0);
        });
}

CallTime timeSwap(uint32_t calls)
{
    return timeShape<std::tuple<uint64_t, uint32_t>(uint32_t, uint64_t)>(
        "swap", calls, [](auto const& run, auto& store, uint32_t value) {
            return run.call(store, value, 2).transform([](auto const& results) {
                return std::get<1>(results);
            });
        });
}

CallTime timeVector(uint32_t calls)
{
    using isoline::api::V128;
    return timeShape<V128(V128)>("vector", calls, [](auto const& run, auto& store, uint32_t value) {
        return run.call(store, V128 { .lanes = { value, 0 } }).transform([](V128 const& result) {
            return static_cast<uint32_t>(result.lanes[0]);
        });
    });
}

/// timeTyped() on a thread of its own, whose stack every system settles for good: where a main thread's is
/// not, its typed calls take the checked path.
CallTime timeTypedOnAThread(uint32_t calls)
{
    auto measured = CallTime {};
    std::thread { [&] { measured = timeTyped(calls); } }.join();
    return measured;
}

/// The thread's key, which tells a call that its store came from another thread.
CallTime timeThreadKey(uint32_t calls)
{
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto const expected = bounds.threadKey();
    return isoline::benchmarks::timeCalls(
        calls, [&](uint32_t value) { return bounds.threadKey() == expected ? value : 0; });
}

/// The floating-point control register, which tells a call that the host left the defaults.
CallTime timeFloatControl(uint32_t calls)
{
    auto const expected = isoline::runtime::readFloatControl();
    return isoline::benchmarks::timeCalls(
        calls, [&](uint32_t value) { return isoline::runtime::readFloatControl() == expected ? value : 0; });
}

/// The guest-to-host calls of GuestCallsModule, whose import @p function is: n calls per run, timed by
/// timeGuestCalls().
CallTime timeGuestRuns(uint32_t calls, std::shared_ptr<isoline::api::IHostFunction> function)
{
    auto imports = isoline::api::Imports {};
    imports.define(
        std::string { isoline::benchmarks::GuestCallsImportModule },
        std::string { isoline::benchmarks::GuestCallsImportName },
        isoline::api::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        std::move(function));
    auto subject = Subject { isoline::benchmarks::GuestCallsModule, imports };
    auto const run = subject.instance().typed<uint32_t(uint32_t)>(isoline::benchmarks::GuestCallsExport);
    if (!run)
        fail("making the guest's typed call");
    return isoline::benchmarks::timeGuestCalls(calls, [&](uint32_t count) {
        auto const result = run->call(subject.store(), count);
        if (!result)
            fail("a run of the guest");
        return *result;
    });
}

/// A guest's call of a host function made by api::makeHostFunction(): today's path, every argument and result
/// a tagged value.
CallTime timeGuestGeneric(uint32_t calls)
{
    return timeGuestRuns(calls,
                         isoline::api::makeHostFunction([](isoline::api::HostContext& /*context*/,
                                                           std::span<isoline::api::Value const> arguments,
                                                           std::span<isoline::api::Value> results) noexcept
                                                            -> std::expected<void, isoline::runtime::Abrupt> {
                             results[0] = arguments[0];
                             return {};
                         }));
}

/// A guest's call of a typed leaf host function (api::makeTypedHostFunction()), called natively.
CallTime timeGuestTyped(uint32_t calls)
{
    return timeGuestRuns(calls,
                         isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                             [](uint32_t value) noexcept { return value; }));
}

/// The guest-to-host calls of GuestShapesText's export run_@p name, every import a typed host function: n
/// calls per run, timed by timeGuestCalls().
CallTime timeGuestShape(uint32_t calls, std::string_view name)
{
    using isoline::api::HostContext;
    using isoline::api::V128;
    using isoline::binary::F32;
    using isoline::binary::F64;
    using isoline::binary::I32;
    using isoline::binary::I64;
    auto imports = isoline::api::Imports {};
    imports.define("host",
                   "none",
                   isoline::api::FuncType {},
                   isoline::api::makeTypedHostFunction<void()>([]() noexcept {}));
    imports.define(
        "host",
        "mixed",
        isoline::api::FuncType { .params = { I32, I64, F32, F64, I32, I64, F32, F64 }, .results = { I32 } },
        isoline::api::makeTypedHostFunction<uint32_t(
            uint32_t, uint64_t, float, double, uint32_t, uint64_t, float, double)>(
            [](uint32_t, uint64_t, float, double, uint32_t value, uint64_t, float, double) noexcept {
                return value;
            }));
    imports.define(
        "host",
        "swap",
        isoline::api::FuncType { .params = { I32, I64 }, .results = { I64, I32 } },
        isoline::api::makeTypedHostFunction<std::tuple<uint64_t, uint32_t>(uint32_t, uint64_t)>(
            [](uint32_t first, uint64_t second) noexcept { return std::tuple { second, first }; }));
    imports.define(
        "host",
        "vector",
        isoline::api::FuncType { .params = { isoline::binary::V128 }, .results = { isoline::binary::V128 } },
        isoline::api::makeTypedHostFunction<V128(V128)>([](V128 value) noexcept { return value; }));
    imports.define("host",
                   "context",
                   isoline::api::FuncType { .params = { I32 }, .results = { I32 } },
                   isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                       [](HostContext& context, uint32_t value) noexcept {
                           auto const memory = context.callerMemory(0);
                           auto word = uint32_t { 0 };
                           if (memory)
                               std::memcpy(&word, memory->data(), sizeof(word));
                           return value + word;
                       }));
    auto const text =
        isoline::text::compileText(isoline::benchmarks::GuestShapesText, isoline::text::TextLimits {});
    if (!text)
        fail("compiling the shapes guest");
    auto const bytes = std::span { reinterpret_cast<uint8_t const*>(text->data()), text->size() };
    auto subject = Subject { bytes, imports };
    auto const run =
        subject.instance().typed<uint32_t(uint32_t)>(std::string { "run_" } + std::string { name });
    if (!run)
        fail("making the guest's typed call");
    return isoline::benchmarks::timeGuestCalls(calls, [&](uint32_t count) {
        auto const result = run->call(subject.store(), count);
        if (!result)
            fail("a run of the guest");
        return *result;
    });
}

CallTime timeGuestNone(uint32_t calls)
{
    return timeGuestShape(calls, "none");
}
CallTime timeGuestMixed(uint32_t calls)
{
    return timeGuestShape(calls, "mixed");
}
CallTime timeGuestSwap(uint32_t calls)
{
    return timeGuestShape(calls, "swap");
}
CallTime timeGuestVector(uint32_t calls)
{
    return timeGuestShape(calls, "vector");
}
CallTime timeGuestContext(uint32_t calls)
{
    return timeGuestShape(calls, "context");
}

/// Returns @p value: the floor's callee.
uint32_t floorIdentity(uint32_t value) noexcept
{
    return value;
}

/// The floor (docs/design/typed-host-functions.md): GuestCallsModule's loop in C++, its call through a
/// function pointer that no compiler can see through, so that the callee is never inlined.
CallTime timeGuestFloor(uint32_t calls)
{
    uint32_t (*const volatile callee)(uint32_t) noexcept = &floorIdentity;
    return isoline::benchmarks::timeGuestCalls(calls, [&](uint32_t count) {
        auto value = uint32_t { 0 };
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
            value = callee(value + 1);
        return value;
    });
}

/// A kind of call, or of a call's step, this runner times.
struct KindRow
{
    std::string_view name;            ///< As the command line names it.
    CallTime (*time)(uint32_t calls); ///< Times it.
};

constexpr auto KindTable = std::to_array<KindRow>({
    { .name = "checked", .time = &timeChecked },
    { .name = "typed", .time = &timeTyped },
    { .name = "typed-thread", .time = &timeTypedOnAThread },
    { .name = "typed-none", .time = &timeNone },
    { .name = "typed-mixed", .time = &timeMixed },
    { .name = "typed-swap", .time = &timeSwap },
    { .name = "typed-vector", .time = &timeVector },
    { .name = "thread-key", .time = &timeThreadKey },
    { .name = "float-control", .time = &timeFloatControl },
    { .name = "guest-generic", .time = &timeGuestGeneric },
    { .name = "guest-floor", .time = &timeGuestFloor },
    { .name = "guest-typed", .time = &timeGuestTyped },
    { .name = "guest-typed-none", .time = &timeGuestNone },
    { .name = "guest-typed-mixed", .time = &timeGuestMixed },
    { .name = "guest-typed-swap", .time = &timeGuestSwap },
    { .name = "guest-typed-vector", .time = &timeGuestVector },
    { .name = "guest-typed-context", .time = &timeGuestContext },
});

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments =
        isoline::benchmarks::callArgumentsOf(std::span { argv, static_cast<std::size_t>(argc) });
    auto const* const kind =
        arguments ? std::ranges::find(KindTable, arguments->kind, &KindRow::name) : KindTable.end();
    if (kind == KindTable.end())
    {
        std::print(stderr, "usage: isoline-calls-runner <kind> <calls>; the kinds:");
        for (auto const& row: KindTable)
            std::print(stderr, " {}", row.name);
        std::println(stderr);
        return EXIT_FAILURE;
    }
    auto const measured = kind->time(arguments->calls);
    std::println("{} {:.4f} {}", kind->name, measured.nanoseconds, measured.checksum);
    return EXIT_SUCCESS;
}
