// SPDX-License-Identifier: Apache-2.0
// The fiber switch's cost (P12 D20): suspend/resume round trips on the host backend, after a warm-up, timed
// five times; the median's nanoseconds per round trip print as `fiber-switch <backend> <ns>`. A round trip is
// two switches: the resume into the fiber and its suspend back out, with the Fiber bookkeeping and the
// sanitizer hooks of the build around them.
//
// Usage: isoline-benchmark-fiber-switch [--iterations <round trips>]   (default 10 000 000); exit status 77
// on a target without a fiber backend.
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace
{

using isoline::fiber::Fiber;
using isoline::fiber::FiberState;
using isoline::fiber::ResumeSignal;

/// The round trips before the timed runs.
constexpr auto WarmUpRoundTrips = uint64_t { 100'000 };

/// The timed runs, of which the median is reported.
constexpr auto TimedRuns = std::size_t { 5 };

/// The round trips of one timed run, unless --iterations says otherwise.
constexpr auto DefaultRoundTrips = uint64_t { 10'000'000 };

/// The exit status of a run on a target without a fiber backend.
constexpr auto SkipStatus = 77;

/// Resumes @p fiber @p roundTrips times.
/// @return Whether it stayed suspended throughout.
[[nodiscard]] bool roundTrips(Fiber& fiber, uint64_t count)
{
    for ([[maybe_unused]] auto const trip: std::views::iota(uint64_t { 0 }, count))
        if (fiber.resume(ResumeSignal::Continue) != FiberState::Suspended)
            return false;
    return true;
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto count = DefaultRoundTrips;
    if (arguments.size() == 3 && std::string_view { arguments[1] } == "--iterations")
    {
        auto const text = std::string_view { arguments[2] };
        if (std::from_chars(text.data(), text.data() + text.size(), count).ec != std::errc {} || count == 0)
            count = 0;
    }
    else if (arguments.size() != 1)
        count = 0;
    if (count == 0)
    {
        std::cerr << "usage: isoline-benchmark-fiber-switch [--iterations <round trips>]\n";
        return 2;
    }

    auto memory = isoline::platform::SystemVirtualMemory {};
    auto shadowStacks = isoline::fiber::SystemShadowStackAllocator {
        isoline::platform::makeSystemShadowStackStatus()->enforcement()
    };
    auto allocator = isoline::fiber::SystemFiberStackAllocator { memory, shadowStacks };
    auto stack = allocator.allocate({ .usableBytes = uint64_t { 64 } * 1024 });
    auto const backendName = isoline::fiber::fiberBackendRow(isoline::fiber::hostFiberBackend()).name;
    if (!stack)
    {
        std::cerr << std::format("fiber-switch {}: no stack: {}\n", backendName, describe(stack.error()));
        return 1;
    }
    auto stop = false;
    auto fiber = Fiber::create(std::move(*stack), [&stop](Fiber& self) {
        while (!stop)
            std::ignore = self.suspend();
    });
    if (!fiber)
    {
        // A target without a backend is a visible skip (its smoke test's SKIP_RETURN_CODE), not a failure.
        std::cerr << std::format("fiber-switch {}: no fiber: {}\n", backendName, describe(fiber.error()));
        return fiber.error() == isoline::fiber::FiberError::Unsupported ? SkipStatus : 1;
    }

    auto timings = std::array<double, TimedRuns> {};
    auto suspended = roundTrips(**fiber, WarmUpRoundTrips);
    for (auto& timing: timings)
    {
        auto const start = std::chrono::steady_clock::now();
        suspended = suspended && roundTrips(**fiber, count);
        auto const elapsed =
            std::chrono::duration<double, std::nano> { std::chrono::steady_clock::now() - start };
        timing = elapsed.count() / static_cast<double>(count);
    }
    stop = true;
    if (!suspended || (*fiber)->resume(ResumeSignal::Continue) != FiberState::Finished)
    {
        std::cerr << std::format("fiber-switch {}: the fiber finished early\n", backendName);
        return 1;
    }
    std::ranges::sort(timings);
    std::cout << std::format("fiber-switch {} {:.2f}\n", backendName, timings[TimedRuns / 2]);
    return 0;
}
