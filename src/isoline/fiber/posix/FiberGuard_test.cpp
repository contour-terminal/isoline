// SPDX-License-Identifier: Apache-2.0
// A fiber's guard region (D4, D5): a host-frame overflow faults on it, and the fault is handled on the
// alternate signal stack. In a child process, since the fault ends it.
#include <catch2/catch_test_macros.hpp>

#include <sys/resource.h>
#include <sys/wait.h>

#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <unistd.h>

#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::fiber::backendOf;
using isoline::fiber::Fiber;
using isoline::fiber::FiberGuardBytes;
using isoline::fiber::ResumeSignal;
using isoline::fiber::testing::requireFiberBackends;
using isoline::fiber::testing::runningFiberBackends;
using isoline::fiber::testing::SystemFiberStacks;

namespace
{

/// The child's exit status when the fault lay in the guard region.
constexpr auto FaultInGuard = 42;

/// The child's exit status when the fault lay elsewhere.
constexpr auto FaultElsewhere = 43;

/// The guard region the child's handler compares the fault address with: [guardBottom, guardTop).
std::uintptr_t guardBottom = 0;
std::uintptr_t guardTop = 0;

/// The child's SIGSEGV and SIGBUS handler, on the alternate signal stack.
void onFault(int /*signal*/, siginfo_t* info, void* /*context*/)
{
    auto const address = reinterpret_cast<std::uintptr_t>(info->si_addr);
    _exit(guardBottom <= address && address < guardTop ? FaultInGuard : FaultElsewhere);
}

/// Recurses through frames of 4 KiB, each written whole, without end: far deeper than any fiber stack.
ISOLINE_TEST_NOINLINE std::size_t recurseWithoutEnd(std::size_t depth)
{
    if (depth == std::numeric_limits<std::size_t>::max())
        return 0;
    auto frame = std::array<std::byte, 4096> {};
    auto* const bytes = static_cast<std::byte volatile*>(frame.data());
    for (auto const index: std::views::iota(std::size_t { 0 }, frame.size()))
        bytes[index] = static_cast<std::byte>(depth);
    return recurseWithoutEnd(depth + 1) + std::to_integer<std::size_t>(bytes[0]);
}

} // namespace

TEST_CASE("Fiber.overflowFaultsOnTheGuardPage")
{
    requireFiberBackends();
    auto stacks = SystemFiberStacks {};
    // The fiber is made in the child, so that nothing of it crosses the fork (ThreadSanitizer would see the
    // parent's writes as another thread's).
    auto stack = stacks.stack(uint64_t { 256 } * 1024);
    guardTop = stack.lowest();
    guardBottom = guardTop - FiberGuardBytes;
    auto const child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        // The POSIX structures are filled field by field: each system declares their fields in an order of
        // its own (macOS's stack_t is ss_sp, ss_size, ss_flags), which designators would have to follow.
        auto noCore = rlimit {};
        noCore.rlim_cur = 0;
        noCore.rlim_max = 0;
        std::ignore = setrlimit(RLIMIT_CORE, &noCore);
        auto alternate = std::vector<std::byte>(std::size_t { 256 } * 1024);
        auto alternateStack = stack_t {};
        alternateStack.ss_sp = alternate.data();
        alternateStack.ss_size = alternate.size();
        alternateStack.ss_flags = 0;
        std::ignore = sigaltstack(&alternateStack, nullptr);
        struct sigaction action {};
        action.sa_sigaction = onFault;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&action.sa_mask);
        std::ignore = sigaction(SIGSEGV, &action, nullptr);
        std::ignore = sigaction(SIGBUS, &action, nullptr);
        auto fiber = Fiber::create(backendOf(runningFiberBackends().front()),
                                   std::move(stack),
                                   [](Fiber& /*self*/) { std::ignore = recurseWithoutEnd(0); });
        if (fiber)
            std::ignore = (*fiber)->resume(ResumeSignal::Continue);
        _exit(0);
    }
    auto status = 0;
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 30 };
    while (waitpid(child, &status, WNOHANG) == 0)
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            std::ignore = kill(child, SIGKILL);
            std::ignore = waitpid(child, &status, 0);
            FAIL("the child did not fault within 30 seconds");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
    }
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == FaultInGuard);
}
