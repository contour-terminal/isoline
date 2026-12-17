// SPDX-License-Identifier: Apache-2.0
//
// isoline-calls-runner <checked|typed|typed-thread|thread-key|float-control> <calls>
//
// Isoline's side of the host call benchmark (docs/design/typed-host-calls.md): the time of one call of
// IdentityModule on the compiled engine, through api::Store::call() (checked) and through api::TypedCall, on
// the main thread (typed) and on one of its own (typed-thread); and the time of one step that every call has
// to make and no handle can make ahead, in the same loop: reading the thread's key (thread-key) and the
// floating-point control register (float-control). Prints `<kind> <ns> <checksum>`.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <thread>
#include <variant>

#include <CallGuest.hpp>
#include <GuestRun.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>

namespace
{

using isoline::benchmarks::CallTime;

/// Ends the process with @p step named: a benchmark has nothing to recover.
[[noreturn]] void fail(std::string_view step)
{
    std::println(stderr, "isoline-calls-runner: {} failed", step);
    std::_Exit(EXIT_FAILURE);
}

/// The compiled engine with IdentityModule in a store, made on the thread that calls it.
class Subject
{
  public:
    Subject():
        _engine { isoline::benchmarks::configuredForEngine(
            isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled },
            isoline::api::HostCpuFeatureProbe {}.features()) },
        _allocator { _engine.defaultMemoryAllocator() },
        _store { _engine, *_allocator }
    {
        if (!_engine.prepareThread())
            fail("preparing the thread");
        auto const module = _engine.load(std::as_bytes(std::span { isoline::benchmarks::IdentityModule }));
        if (!module)
            fail("loading the guest");
        auto const instance = _store.instantiate(*module, isoline::api::Imports {});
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
    { .name = "thread-key", .time = &timeThreadKey },
    { .name = "float-control", .time = &timeFloatControl },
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
        std::println(
            stderr,
            "usage: isoline-calls-runner <checked|typed|typed-thread|thread-key|float-control> <calls>");
        return EXIT_FAILURE;
    }
    auto const measured = kind->time(arguments->calls);
    std::println("{} {:.4f} {}", kind->name, measured.nanoseconds, measured.checksum);
    return EXIT_SUCCESS;
}
