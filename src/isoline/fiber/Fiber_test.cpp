// SPDX-License-Identifier: Apache-2.0
// The fiber's behaviour on every backend this build compiles that runs fibers (D18): the entry and its
// Suspensions, the stack it runs on, what a switch keeps (the callee-saved registers) and leaves alone (the
// FP environment, the thread's), deep recursion, a resume on another thread (D7), many fibers at once, fibers
// that resume fibers, exceptions inside a fiber, and the stack given back.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <numeric>
#include <ranges>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/testing/CalleeSavedProbe.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::fiber::backendOf;
using isoline::fiber::Fiber;
using isoline::fiber::FiberGuardBytes;
using isoline::fiber::FiberState;
using isoline::fiber::IFiberBackend;
using isoline::fiber::ResumeSignal;
using isoline::fiber::testing::calleeSavedPattern;
using isoline::fiber::testing::CalleeSavedValues;
using isoline::fiber::testing::coveredSlots;
using isoline::fiber::testing::probeCalleeSaved;
using isoline::fiber::testing::requireFiberBackends;
using isoline::fiber::testing::runningFiberBackends;
using isoline::fiber::testing::SystemFiberStacks;

namespace
{

/// The usable size most cases run on: room for the sanitizers' larger frames.
constexpr auto CaseStackBytes = uint64_t { 256 } * 1024;

/// A fiber on @p backend running @p entry, which must be made.
[[nodiscard]] std::unique_ptr<Fiber> fiberOn(IFiberBackend& backend,
                                             SystemFiberStacks& stacks,
                                             std::function<void(Fiber&)> entry,
                                             uint64_t usableBytes = CaseStackBytes)
{
    auto fiber = Fiber::create(backend, stacks.stack(usableBytes), std::move(entry));
    REQUIRE(fiber.has_value());
    return std::move(*fiber);
}

/// Recurses @p depth times through frames of 4 KiB, each written whole, and returns the lowest stack address
/// a frame reached. The frame is read after the recursion, so that no call is a tail call.
ISOLINE_TEST_NOINLINE std::uintptr_t recurseThroughFrames(std::size_t depth)
{
    auto frame = std::array<std::byte, 4096> {};
    auto* const bytes = static_cast<std::byte volatile*>(frame.data());
    for (auto const index: std::views::iota(std::size_t { 0 }, frame.size()))
        bytes[index] = static_cast<std::byte>(index);
    auto const here = isoline::execution::currentStackAddress();
    auto const deeper = depth == 0 ? here : recurseThroughFrames(depth - 1);
    return std::min(here, deeper) + std::to_integer<std::uintptr_t>(bytes[0]);
}

/// Calls @p action @p depth calls deep.
ISOLINE_TEST_NOINLINE void callDeep(std::size_t depth, std::function<void()> const& action)
{
    if (depth == 0)
    {
        action();
        return;
    }
    callDeep(depth - 1, action);
}

/// The calling thread's id, read through a volatile pointer so that no call of it is merged with another:
/// glibc declares pthread_self() const, so an optimizer reuses one read across a fiber switch in the same
/// function, the hazard D7 names (and the first build of this test, at -O2, showed it).
std::thread::id (*volatile readThreadId)() = [] {
    return std::this_thread::get_id();
};

/// Restores the FP environment it found when it goes.
class FloatEnvironmentScope
{
  public:
    FloatEnvironmentScope() noexcept { std::ignore = std::fegetenv(&_saved); }
    FloatEnvironmentScope(FloatEnvironmentScope const&) = delete;
    FloatEnvironmentScope(FloatEnvironmentScope&&) = delete;
    FloatEnvironmentScope& operator=(FloatEnvironmentScope const&) = delete;
    FloatEnvironmentScope& operator=(FloatEnvironmentScope&&) = delete;
    ~FloatEnvironmentScope() { std::ignore = std::fesetenv(&_saved); }

  private:
    std::fenv_t _saved {};
};

} // namespace

TEST_CASE("Fiber.resumeRunsTheEntryUntilItSuspends")
{
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    auto log = std::vector<int> {};
    auto signal = ResumeSignal::Unwind;
    auto fiber = fiberOn(backend, stacks, [&](Fiber& self) {
        log.push_back(1);
        signal = self.suspend();
        log.push_back(2);
    });
    CHECK(fiber->state() == FiberState::Suspended);
    CHECK(log.empty());
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Suspended);
    CHECK(log == std::vector { 1 });
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Finished);
    CHECK(signal == ResumeSignal::Continue);
    CHECK(log == std::vector { 1, 2 });
    CHECK(fiber->state() == FiberState::Finished);
}

TEST_CASE("Fiber.suspendReturnsTheSignalOfTheNextResume")
{
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    auto signals = std::vector<ResumeSignal> {};
    auto fiber = fiberOn(backend, stacks, [&](Fiber& self) {
        signals.push_back(self.suspend());
        signals.push_back(self.suspend());
    });
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Suspended);
    CHECK(fiber->resume(ResumeSignal::Unwind) == FiberState::Suspended);
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Finished);
    CHECK(signals == std::vector { ResumeSignal::Unwind, ResumeSignal::Continue });
}

TEST_CASE("Fiber.entryRunsOnTheFiberStack")
{
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    auto inside = std::uintptr_t { 0 };
    auto afterSuspend = std::uintptr_t { 0 };
    auto fiber = fiberOn(backend, stacks, [&](Fiber& self) {
        inside = isoline::execution::currentStackAddress();
        std::ignore = self.suspend();
        afterSuspend = isoline::execution::currentStackAddress();
    });
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Suspended);
    auto const outside = isoline::execution::currentStackAddress();
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Finished);
    auto const& stack = fiber->stack();
    CHECK(stack.lowest() <= inside);
    CHECK(inside < stack.top());
    CHECK(stack.lowest() <= afterSuspend);
    CHECK(afterSuspend < stack.top());
    CHECK_FALSE((stack.lowest() <= outside && outside < stack.top()));
}

TEST_CASE("Fiber.switchPreservesCalleeSavedRegisters")
{
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    auto const patternA = calleeSavedPattern(0xA);
    auto const patternB = calleeSavedPattern(0xB);
    auto observedA = CalleeSavedValues {};
    auto fiber = fiberOn(backend, stacks, [&](Fiber& self) {
        // The fiber suspends with pattern A in its registers; the resumer continues it with pattern B in its
        // own.
        observedA = probeCalleeSaved(patternA, [&] { std::ignore = self.suspend(); });
    });
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Suspended);
    auto state = FiberState::Suspended;
    auto const observedB = probeCalleeSaved(patternB, [&] { state = fiber->resume(ResumeSignal::Continue); });
    CHECK(state == FiberState::Finished);
    CHECK(std::ranges::equal(coveredSlots(observedA), coveredSlots(patternA)));
    CHECK(std::ranges::equal(coveredSlots(observedB), coveredSlots(patternB)));
}

TEST_CASE("Fiber.leavesFpControlStateAlone")
{
    // The switch saves no FP control state (D3): the thread's environment is what the fiber sees, a flag a
    // fiber raises stays raised for its resumer, and a control change on either side is seen on the other.
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    auto const environment = FloatEnvironmentScope {};
    REQUIRE(std::feclearexcept(FE_ALL_EXCEPT) == 0);
    REQUIRE(std::fesetround(FE_TOWARDZERO) == 0);
    auto roundingOnEntry = -1;
    auto roundingAfterSuspend = -1;
    auto fiber = fiberOn(backend, stacks, [&](Fiber& self) {
        roundingOnEntry = std::fegetround();
        std::ignore = std::feraiseexcept(FE_INEXACT);
        std::ignore = std::fesetround(FE_UPWARD);
        std::ignore = self.suspend();
        roundingAfterSuspend = std::fegetround();
    });
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Suspended);
    CHECK(roundingOnEntry == FE_TOWARDZERO);
    CHECK(std::fetestexcept(FE_INEXACT) != 0);
    CHECK(std::fegetround() == FE_UPWARD);
    REQUIRE(std::fesetround(FE_DOWNWARD) == 0);
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Finished);
    CHECK(roundingAfterSuspend == FE_DOWNWARD);
}

TEST_CASE("Fiber.recursesThroughTheWholeUsableStack")
{
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    constexpr auto UsableBytes = uint64_t { 1024 } * 1024;
    // Frames of 4 KiB down to 64 KiB above the stack's bottom, with room for each frame's own overhead (a
    // sanitizer's redzones among it).
    constexpr auto Depth = static_cast<std::size_t>((UsableBytes - FiberGuardBytes) / (4096 + 512));
    auto deepest = std::uintptr_t { 0 };
    auto fiber = fiberOn(
        backend, stacks, [&](Fiber& /*self*/) { deepest = recurseThroughFrames(Depth); }, UsableBytes);
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Finished);
    CHECK(fiber->stack().lowest() <= deepest);
    CHECK(deepest < fiber->stack().top());
}

TEST_CASE("Fiber.resumesOnAnotherThread")
{
    // D7: a suspended fiber continues on whichever thread resumes it.
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    auto before = std::thread::id {};
    auto after = std::thread::id {};
    auto fiber = fiberOn(backend, stacks, [&](Fiber& self) {
        before = readThreadId();
        std::ignore = self.suspend();
        after = readThreadId();
    });
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Suspended);
    auto state = FiberState::Suspended;
    auto resumer = std::thread::id {};
    std::thread { [&] {
        resumer = readThreadId();
        state = fiber->resume(ResumeSignal::Continue);
    } }.join();
    CHECK(state == FiberState::Finished);
    CHECK(before == readThreadId());
    CHECK(after == resumer);
    CHECK(before != after);
}

TEST_CASE("Fiber.manyFibersInterleave")
{
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    static constexpr auto FiberCount = 64;
    static constexpr auto Suspensions = 100;
    auto sum = int64_t { 0 };
    auto fibers = std::vector<std::unique_ptr<Fiber>> {};
    for (auto const index: std::views::iota(0, FiberCount))
        fibers.push_back(fiberOn(
            backend,
            stacks,
            [&sum, index](Fiber& self) {
                for ([[maybe_unused]] auto const round: std::views::iota(0, Suspensions))
                {
                    sum += index;
                    std::ignore = self.suspend();
                }
            },
            uint64_t { 64 } * 1024));
    auto finished = 0;
    auto rounds = 0;
    while (finished < FiberCount && rounds++ <= Suspensions)
        for (auto const& fiber: fibers)
            if (fiber->state() != FiberState::Finished
                && fiber->resume(ResumeSignal::Continue) == FiberState::Finished)
                ++finished;
    CHECK(finished == FiberCount);
    CHECK(sum == int64_t { Suspensions } * (FiberCount * (FiberCount - 1) / 2));
}

TEST_CASE("Fiber.fibersResumeFibers")
{
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    auto order = std::vector<std::string> {};
    auto fiberB = fiberOn(backend, stacks, [&](Fiber& self) {
        order.emplace_back("B1");
        std::ignore = self.suspend();
        order.emplace_back("B2");
    });
    auto stateOfB = FiberState::Suspended;
    auto fiberA = fiberOn(backend, stacks, [&](Fiber& self) {
        order.emplace_back("A1");
        std::ignore = fiberB->resume(ResumeSignal::Continue);
        order.emplace_back("A2");
        std::ignore = self.suspend();
        stateOfB = fiberB->resume(ResumeSignal::Continue);
    });
    CHECK(fiberA->resume(ResumeSignal::Continue) == FiberState::Suspended);
    CHECK(order == std::vector<std::string> { "A1", "B1", "A2" });
    CHECK(fiberA->resume(ResumeSignal::Continue) == FiberState::Finished);
    CHECK(stateOfB == FiberState::Finished);
    CHECK(order == std::vector<std::string> { "A1", "B1", "A2", "B2" });
}

TEST_CASE("Fiber.exceptionsStayInsideTheFiber")
{
    // A throw and its catch on the fiber's stack, with a suspension inside the try block (no handler is open
    // across it: the catch runs after the resume). Under AddressSanitizer this proves the switch hooks right,
    // since its no-return handling of the throw reads the current stack's bounds.
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};
    auto caught = std::string {};
    auto fiber = fiberOn(backend, stacks, [&](Fiber& self) {
        try
        {
            callDeep(8, [&] {
                std::ignore = self.suspend();
                throw std::runtime_error { "inside the fiber" };
            });
        }
        catch (std::runtime_error const& error)
        {
            caught = error.what();
        }
    });
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Suspended);
    CHECK(caught.empty());
    CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Finished);
    CHECK(caught == "inside the fiber");
}

TEST_CASE("Fiber.retireReturnsTheStack")
{
    requireFiberBackends();
    auto& backend = backendOf(GENERATE(from_range(runningFiberBackends())));
    auto stacks = SystemFiberStacks {};

    SECTION("finished")
    {
        auto fiber = fiberOn(backend, stacks, [](Fiber& /*self*/) {});
        auto const lowestBefore = fiber->stack().lowest();
        CHECK(fiber->resume(ResumeSignal::Continue) == FiberState::Finished);
        auto const stack = Fiber::retire(std::move(fiber));
        CHECK(stack.lowest() == lowestBefore);
    }

    SECTION("never started")
    {
        auto fiber = fiberOn(backend, stacks, [](Fiber& /*self*/) {});
        auto const lowestBefore = fiber->stack().lowest();
        auto const stack = Fiber::retire(std::move(fiber));
        CHECK(stack.lowest() == lowestBefore);
    }
}

TEST_CASE("Fiber.hostBackendIsTheDefault")
{
    requireFiberBackends();
    auto stacks = SystemFiberStacks {};
    auto ran = false;
    auto fiber = Fiber::create(stacks.stack(CaseStackBytes), [&](Fiber& /*self*/) { ran = true; });
    REQUIRE(fiber.has_value());
    CHECK((*fiber)->resume(ResumeSignal::Continue) == FiberState::Finished);
    CHECK(ran);
}

TEST_CASE("Contract.Fiber.resumeOfAFinishedFiber", "[.contract]")
{
    requireFiberBackends();
    isoline::runtime::testing::endAtContractViolation();
    auto stacks = SystemFiberStacks {};
    auto fiber = fiberOn(backendOf(runningFiberBackends().front()), stacks, [](Fiber& /*self*/) {});
    REQUIRE(fiber->resume(ResumeSignal::Continue) == FiberState::Finished);
    std::ignore = fiber->resume(ResumeSignal::Continue);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.Fiber.suspendOfAnotherFiber", "[.contract]")
{
    // B, resumed by A, suspends A: A is running too, but B's registers would land in A's switch frame.
    requireFiberBackends();
    isoline::runtime::testing::endAtContractViolation();
    auto& backend = backendOf(runningFiberBackends().front());
    auto stacks = SystemFiberStacks {};
    auto* outer = static_cast<Fiber*>(nullptr);
    auto inner = fiberOn(backend, stacks, [&](Fiber& /*self*/) { std::ignore = outer->suspend(); });
    auto fiber = fiberOn(
        backend, stacks, [&](Fiber& /*self*/) { std::ignore = inner->resume(ResumeSignal::Continue); });
    outer = fiber.get();
    std::ignore = fiber->resume(ResumeSignal::Continue);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.Fiber.destroyingASuspendedFiber", "[.contract]")
{
    requireFiberBackends();
    isoline::runtime::testing::endAtContractViolation();
    auto stacks = SystemFiberStacks {};
    auto fiber = fiberOn(
        backendOf(runningFiberBackends().front()), stacks, [](Fiber& self) { std::ignore = self.suspend(); });
    REQUIRE(fiber->resume(ResumeSignal::Continue) == FiberState::Suspended);
    fiber.reset();
    FAIL("SURVIVED");
}
