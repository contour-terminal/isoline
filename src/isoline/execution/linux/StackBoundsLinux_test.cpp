// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <sys/resource.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>

#include <pthread.h>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/runtime/testing/StackAddress.hpp>

namespace
{

/// RLIMIT_STACK's soft limit set to a value for the scope, and the one before it restored after.
class SoftStackLimit
{
  public:
    explicit SoftStackLimit(rlim_t softLimit): _before { current() }
    {
        auto limit = _before;
        limit.rlim_cur = softLimit;
        REQUIRE(::setrlimit(RLIMIT_STACK, &limit) == 0);
    }

    SoftStackLimit(SoftStackLimit const&) = delete;
    SoftStackLimit(SoftStackLimit&&) = delete;
    SoftStackLimit& operator=(SoftStackLimit const&) = delete;
    SoftStackLimit& operator=(SoftStackLimit&&) = delete;

    ~SoftStackLimit() { ::setrlimit(RLIMIT_STACK, &_before); }

    /// The limits now.
    [[nodiscard]] static rlimit current()
    {
        auto limit = rlimit {};
        REQUIRE(::getrlimit(RLIMIT_STACK, &limit) == 0);
        return limit;
    }

  private:
    rlimit _before; ///< The limits before the scope.
};

/// Uses the calling thread's stack down to @p address, a frame at a time.
/// @return An address at or below @p address the recursion reached.
[[nodiscard, gnu::noinline]] std::uintptr_t descendTo(std::uintptr_t address)
{
    auto frame = std::array<std::byte, 4096> {};
    auto volatile* const used = frame.data();
    *used = std::byte { 1 };
    auto const here = isoline::runtime::testing::stackAddress();
    auto const reached = here <= address ? here : descendTo(address);
    *used = std::byte { 2 }; // After the call, so that it is no tail call.
    return reached;
}

/// Memory std::aligned_alloc() gave.
using PageAlignedBytes = std::unique_ptr<std::byte, decltype(&std::free)>;

/// The alignment of a thread's stack: a page, on every Linux target (64 KiB at the most).
constexpr auto ThreadStackAlignment = std::size_t { 64 } * 1024;

/// What a thread was told of its stack.
struct Answers
{
    isoline::execution::KnownStackBounds* known;         ///< The kept answers it asks.
    isoline::execution::ThreadStackBounds const* bounds; ///< The system it asks.
    std::uintptr_t kept;                                 ///< What known said.
    std::uintptr_t asked;                                ///< What bounds said.
};

/// Fills in @p answers on a thread whose stack is @p stack, and waits for it.
void runOnStack(std::span<std::byte> stack, Answers& answers)
{
    auto attributes = pthread_attr_t {};
    REQUIRE(::pthread_attr_init(&attributes) == 0);
    REQUIRE(::pthread_attr_setstack(&attributes, stack.data(), stack.size()) == 0);
    auto thread = pthread_t {};
    auto const created = ::pthread_create(
        &thread,
        &attributes,
        [](void* argument) -> void* {
            auto& told = *static_cast<Answers*>(argument);
            constexpr auto Grant = uint64_t { 1 } << 20U;
            auto const here = isoline::runtime::testing::stackAddress();
            told.kept = told.known->lowestUsableAddress(here, Grant).value_or(0);
            told.asked = told.bounds->lowestUsableAddress().value_or(0);
            return nullptr;
        },
        &answers);
    ::pthread_attr_destroy(&attributes);
    REQUIRE(created == 0);
    REQUIRE(::pthread_join(thread, nullptr) == 0);
}

} // namespace

TEST_CASE("StackBounds.mainThreadsAnswerFollowsTheSoftLimit")
{
    // The main thread's stack extends to RLIMIT_STACK's soft limit, which glibc reads at every query, with
    // /proc/self/maps, and KnownStackBounds keeps ThreadStackBounds' answer while that limit, its answer key,
    // holds (an outermost entry would otherwise pay some 100'000 instructions for it). A lowered limit raises
    // the lowest usable address, and the limit restored gives the first answer again: a kept answer never
    // outlives the limit it was read under. Under a cross build's emulator (qemu-user) the guest's main stack
    // is the emulator's fixed allocation, which no soft limit moves: nothing to follow there.
    if constexpr (ISOLINE_TEST_EMULATED != 0)
        SKIP("the emulator's guest stack does not follow RLIMIT_STACK");
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto known = isoline::execution::KnownStackBounds { bounds };
    auto const first = bounds.lowestUsableAddress();
    REQUIRE(first.has_value());
    CHECK(bounds.lowestUsableAddress() == first);
    // A grant the stack has no room for is never settled: each entry follows the limit as it is.
    constexpr auto Unbounded = uint64_t { 1 } << 40U;
    auto const ask = [&] {
        return known.lowestUsableAddress(isoline::runtime::testing::stackAddress(), Unbounded);
    };
    CHECK(ask() == first);

    constexpr auto OneMiB = rlim_t { 1 } << 20U;
    auto const before = SoftStackLimit::current().rlim_cur;
    // Half of what the thread has now, but at least a MiB, which the test's own frames stay far within.
    auto const usable = isoline::runtime::testing::stackAddress() - *first;
    auto const lowered = std::max(OneMiB, std::min<rlim_t>(before, usable) / 2);
    REQUIRE(lowered < usable);
    {
        auto const scope = SoftStackLimit { lowered };
        auto const raised = bounds.lowestUsableAddress();
        REQUIRE(raised.has_value());
        CHECK(*raised > *first);
        CHECK(*raised < isoline::runtime::testing::stackAddress());
        CHECK(ask() == raised);
    }
    CHECK(bounds.lowestUsableAddress() == first);
    CHECK(ask() == first);
}

TEST_CASE("StackBounds.aSettledGrantStaysUsableUnderALoweredLimit")
{
    // The main thread's stack is settled down to the end of the first entry's grant: the same entry then
    // takes the kept answer without asking for the limit, and may, since the stack down to there stays usable
    // when the limit is lowered past it. The test uses all of it: a stack the kernel still had to grow would
    // end the process.
    if constexpr (ISOLINE_TEST_EMULATED != 0)
        SKIP("the emulator's guest stack does not follow RLIMIT_STACK");
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto known = isoline::execution::KnownStackBounds { bounds };
    auto const first = bounds.lowestUsableAddress();
    REQUIRE(first.has_value());
    auto const entry = isoline::runtime::testing::stackAddress();
    constexpr auto OneMiB = rlim_t { 1 } << 20U;
    // Past what another case of the process used before, where the limit leaves as much.
    auto const grant = (entry - *first) / 4 * 3;
    REQUIRE(grant > OneMiB);
    CHECK(known.lowestUsableAddress(entry, grant) == first);

    auto const scope = SoftStackLimit { OneMiB };
    REQUIRE(bounds.lowestUsableAddress().value_or(0) > entry - grant);
    CHECK(known.lowestUsableAddress(entry, grant) == first);
    CHECK(descendTo(entry - grant) <= entry - grant);
}

TEST_CASE("StackBounds.aReusedStackIsNotTheFinishedThreads")
{
    // Two threads one after the other, whose stacks end (at their high end) at the same address, the second's
    // a fraction of the first's: the second entry's address lies within the range the first's answer was kept
    // for, which would give the second thread a stack far past its own.
    constexpr auto Large = std::size_t { 8 } << 20U;
    constexpr auto Small = std::size_t { 1 } << 20U;
    auto memory = PageAlignedBytes { static_cast<std::byte*>(std::aligned_alloc(ThreadStackAlignment, Large)),
                                     &std::free };
    REQUIRE(memory != nullptr);
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto known = isoline::execution::KnownStackBounds { bounds };
    for (auto const bytes: { Large, Small })
    {
        INFO("a stack of " << bytes << " bytes");
        auto answers = Answers { .known = &known, .bounds = &bounds, .kept = 0, .asked = 0 };
        runOnStack(std::span { memory.get() + (Large - bytes), bytes }, answers);
        CHECK(answers.asked != 0);
        CHECK(answers.kept == answers.asked);
    }
}
