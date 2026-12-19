// SPDX-License-Identifier: Apache-2.0
// The fiber switch's cost (P12 D20): round trips on the host backend, after a warm-up, timed five times; each
// row's median nanoseconds per round trip print as `fiber-switch <backend> <row> <shadow stack> <ns>`, the
// shadow stack `shadow-stack` where the process runs on one (glibc's GLIBC_TUNABLES=glibc.cpu.hwcaps=SHSTK on
// a CET build) and `no-shadow-stack` elsewhere. A round trip is two switches, one in and one back out. Rows:
//
// - fiber: Fiber::resume() and Fiber::suspend(), with the Fiber bookkeeping, its checked preconditions and
// the
//   sanitizer hooks of the build around the switch: what a caller pays.
// - raw: the Switch backend's assembly alone (SwitchFiberAbi.hpp), two isolineFiberSwitch calls ping-ponging
//   between two stacks: the floor under the fiber row. Only where the Switch backend is the host's.
//
// Usage: isoline-benchmark-fiber-switch [--iterations <round trips>] [--row fiber|raw]
// (default 10 000 000 round trips, both rows; one row alone is for a counter tool such as `perf stat`); exit
// status 77 on a target without a fiber backend, or asked for the raw row where the Switch backend is not the
// host's.
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberSanitizerChoice.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/fiber/SwitchFiberAbi.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace
{

using isoline::fiber::Fiber;
using isoline::fiber::FiberBackend;
using isoline::fiber::FiberSanitizerHooks;
using isoline::fiber::FiberStack;
using isoline::fiber::FiberState;
using isoline::fiber::HostFiberSanitizerHooks;
using isoline::fiber::ResumeSignal;
using isoline::fiber::SwitchEntry;
using isoline::fiber::SwitchFrame;

/// The round trips before the timed runs.
constexpr auto WarmUpRoundTrips = uint64_t { 100'000 };

/// The timed runs, of which the median is reported.
constexpr auto TimedRuns = std::size_t { 5 };

/// The round trips of one timed run, unless --iterations says otherwise.
constexpr auto DefaultRoundTrips = uint64_t { 10'000'000 };

/// The exit status of a run on a target without a fiber backend.
constexpr auto SkipStatus = 77;

/// The median nanoseconds per round trip of @p run, after a warm-up.
/// @param run Runs the round trips it is given; answers whether they all went as expected.
/// @param count The round trips of one timed run.
/// @return The median; or nothing where a round trip went wrong.
[[nodiscard]] std::optional<double> medianOf(std::invocable<uint64_t> auto&& run, uint64_t count)
{
    auto timings = std::array<double, TimedRuns> {};
    auto wentRight = run(WarmUpRoundTrips);
    for (auto& timing: timings)
    {
        auto const start = std::chrono::steady_clock::now();
        wentRight = run(count) && wentRight;
        auto const elapsed =
            std::chrono::duration<double, std::nano> { std::chrono::steady_clock::now() - start };
        timing = elapsed.count() / static_cast<double>(count);
    }
    if (!wentRight)
        return std::nullopt;
    std::ranges::sort(timings);
    return timings[TimedRuns / 2];
}

/// Resumes @p fiber @p count times.
/// @return Whether it stayed suspended throughout.
[[nodiscard]] bool roundTrips(Fiber& fiber, uint64_t count)
{
    for ([[maybe_unused]] auto const trip: std::views::iota(uint64_t { 0 }, count))
        if (fiber.resume(ResumeSignal::Continue) != FiberState::Suspended)
            return false;
    return true;
}

/// The fiber row: Fiber::resume() into a fiber that suspends right back.
/// @param stack The fiber's stack.
/// @param count The round trips of one timed run.
/// @return The median; or why there is none.
[[nodiscard]] std::expected<double, std::string> timeFiber(FiberStack stack, uint64_t count)
{
    auto stop = false;
    auto fiber = Fiber::create(std::move(stack), [&stop](Fiber& self) {
        while (!stop)
            std::ignore = self.suspend();
    });
    if (!fiber)
        return std::unexpected { std::format("no fiber: {}", describe(fiber.error())) };
    auto const median = medianOf([&fiber](uint64_t trips) { return roundTrips(**fiber, trips); }, count);
    stop = true;
    if (!median || (*fiber)->resume(ResumeSignal::Continue) != FiberState::Finished)
        return std::unexpected { std::string { "the fiber finished early" } };
    return *median;
}

/// The raw row's two executions: the timing loop's and the fiber's, which switch to each other bare.
struct RawPingPong
{
    SwitchFrame resumer;     ///< The timing loop's execution, while the fiber runs.
    SwitchFrame fiber;       ///< The fiber's, while the timing loop runs.
    bool isStopping = false; ///< Whether the fiber's next arrival ends it.
};

/// The raw row's fiber: switches right back, until it is stopped. A template for the reason timeRawSwitch()
/// is one.
/// @param argument Its RawPingPong.
template <FiberBackend Backend>
void rawFiberMain(void* argument) noexcept
{
    auto& pingPong = *static_cast<RawPingPong*>(argument);
    while (!pingPong.isStopping)
        isolineFiberSwitch(&pingPong.fiber, &pingPong.resumer);
}

/// Switches into the raw row's fiber @p count times.
/// @return True: a bare switch has nothing to report.
template <FiberBackend Backend>
[[nodiscard]] bool rawRoundTrips(RawPingPong& pingPong, uint64_t count)
{
    for ([[maybe_unused]] auto const trip: std::views::iota(uint64_t { 0 }, count))
        isolineFiberSwitch(&pingPong.resumer, &pingPong.fiber);
    return true;
}

/// The raw row: the Switch backend's assembly alone. A template so that a build whose host backend is another
/// never instantiates it, and never names the assembly's symbols, which it lacks.
/// @param stack The fiber's stack.
/// @param count The round trips of one timed run.
/// @return The median.
template <FiberBackend Backend>
[[nodiscard]] double timeRawSwitch(FiberStack const& stack, uint64_t count)
{
    static_assert(Backend == FiberBackend::Switch, "the raw row times the Switch backend's assembly");
    auto pingPong = RawPingPong {};
    pingPong.fiber = SwitchFrame {
        .stackPointer = stack.top(),
        .shadowStackPointer = stack.shadowStack()
                                  ? isoline::fiber::initialShadowStackPointer(
                                        *stack.shadowStack(), isoline::platform::ThisPlatform.architecture)
                                  : 0,
    };
    auto const entry = SwitchEntry { .main = &rawFiberMain<Backend>,
                                     .argument = &pingPong,
                                     .fiber = &pingPong.fiber,
                                     .resumer = &pingPong.resumer };
    isolineFiberStart(&pingPong.resumer, &pingPong.fiber, &entry);
    auto const median =
        medianOf([&pingPong](uint64_t trips) { return rawRoundTrips<Backend>(pingPong, trips); }, count);
    // The fiber's main returns, and isolineFiberMain's last switch comes back here.
    pingPong.isStopping = true;
    isolineFiberSwitch(&pingPong.resumer, &pingPong.fiber);
    return *median;
}

/// Which rows a run times.
enum class RowSelection : uint8_t
{
    All,   ///< Every row.
    Fiber, ///< The fiber row alone.
    Raw,   ///< The raw row alone.
};

/// What --row names.
struct RowName
{
    std::string_view name;  ///< Its spelling.
    RowSelection selection; ///< What it selects.
};

/// Every --row value.
constexpr auto RowNames = std::to_array<RowName>({
    { .name = "fiber", .selection = RowSelection::Fiber },
    { .name = "raw", .selection = RowSelection::Raw },
});

/// A run's options.
struct Options
{
    uint64_t count = DefaultRoundTrips;    ///< The round trips of one timed run.
    RowSelection rows = RowSelection::All; ///< The rows it times.
};

/// The options @p arguments spell: `--iterations <round trips>` and `--row <name>`, each at most once.
/// @param arguments The command line after the program's name.
/// @return They; or nothing where an argument is no option, or a value is not one.
[[nodiscard]] std::optional<Options> parseOptions(std::span<char const* const> arguments)
{
    if (arguments.size() % 2 != 0)
        return std::nullopt;
    auto options = Options {};
    for (auto const pair: std::views::iota(std::size_t { 0 }, arguments.size() / 2))
    {
        auto const name = std::string_view { arguments[2 * pair] };
        auto const value = std::string_view { arguments[(2 * pair) + 1] };
        if (name == "--iterations")
        {
            if (std::from_chars(value.data(), value.data() + value.size(), options.count).ec != std::errc {}
                || options.count == 0)
                return std::nullopt;
        }
        else if (name == "--row")
        {
            auto const row = std::ranges::find(RowNames, value, &RowName::name);
            if (row == RowNames.end())
                return std::nullopt;
            options.rows = row->selection;
        }
        else
            return std::nullopt;
    }
    return options;
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const options = parseOptions(std::span { argv, static_cast<std::size_t>(argc) }.subspan(1));
    if (!options)
    {
        std::cerr << "usage: isoline-benchmark-fiber-switch [--iterations <round trips>] [--row fiber|raw]\n";
        return 2;
    }

    auto memory = isoline::platform::SystemVirtualMemory {};
    auto shadowStacks = isoline::fiber::SystemShadowStackAllocator {
        isoline::platform::makeSystemShadowStackStatus()->enforcement()
    };
    constexpr auto Backend = isoline::fiber::hostFiberBackend();
    auto allocator = isoline::fiber::SystemFiberStackAllocator {
        memory, shadowStacks, isoline::fiber::fiberBackendRow(Backend).stackPlacement
    };
    auto const backendName = isoline::fiber::fiberBackendRow(Backend).name;
    auto fiberStack = allocator.allocate({ .usableBytes = uint64_t { 64 } * 1024 });
    auto rawStack = allocator.allocate({ .usableBytes = uint64_t { 64 } * 1024 });
    if (!fiberStack || !rawStack)
    {
        auto const error = fiberStack ? rawStack.error() : fiberStack.error();
        std::cerr << std::format("fiber-switch {}: no stack: {}\n", backendName, describe(error));
        return 1;
    }
    auto const shadowStack = fiberStack->shadowStack() ? "shadow-stack" : "no-shadow-stack";

    if (options->rows != RowSelection::Raw)
    {
        auto const fiber = timeFiber(std::move(*fiberStack), options->count);
        if (!fiber)
        {
            // A target without a backend is a visible skip (its smoke test's SKIP_RETURN_CODE), not a
            // failure.
            std::cerr << std::format("fiber-switch {}: {}\n", backendName, fiber.error());
            return Backend == FiberBackend::None ? SkipStatus : 1;
        }
        std::cout << std::format("fiber-switch {} fiber {} {:.2f}\n", backendName, shadowStack, *fiber);
    }
    if (options->rows != RowSelection::Fiber)
    {
        if constexpr (Backend == FiberBackend::Switch
                      && HostFiberSanitizerHooks == FiberSanitizerHooks::Absent)
        {
            auto const raw = timeRawSwitch<Backend>(*rawStack, options->count);
            std::cout << std::format("fiber-switch {} raw {} {:.2f}\n", backendName, shadowStack, raw);
        }
        else
        {
            std::cerr << std::format(
                "fiber-switch {}: no raw row: the Switch backend is not the host's, or "
                "the build is sanitized (bare switches bypass the sanitizer's fiber hooks)\n",
                backendName);
            if (options->rows == RowSelection::Raw)
                return SkipStatus;
        }
    }
    return 0;
}
