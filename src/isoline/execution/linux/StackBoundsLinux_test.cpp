// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <sys/resource.h>

#include <algorithm>
#include <cstdint>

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
    CHECK(known.lowestUsableAddress(isoline::runtime::testing::stackAddress()) == first);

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
        CHECK(known.lowestUsableAddress(isoline::runtime::testing::stackAddress()) == raised);
    }
    CHECK(bounds.lowestUsableAddress() == first);
    CHECK(known.lowestUsableAddress(isoline::runtime::testing::stackAddress()) == first);
}
