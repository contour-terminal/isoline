// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <sys/resource.h>

#include <array>
#include <cstddef>
#include <cstdint>

#include <pthread.h>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/runtime/testing/StackAddress.hpp>

namespace
{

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

/// Restores RLIMIT_STACK's limits at the scope's end.
class StackLimitRestored
{
  public:
    StackLimitRestored() { REQUIRE(::getrlimit(RLIMIT_STACK, &_before) == 0); }
    StackLimitRestored(StackLimitRestored const&) = delete;
    StackLimitRestored(StackLimitRestored&&) = delete;
    StackLimitRestored& operator=(StackLimitRestored const&) = delete;
    StackLimitRestored& operator=(StackLimitRestored&&) = delete;
    ~StackLimitRestored() { ::setrlimit(RLIMIT_STACK, &_before); }

    /// The limits at the scope's start.
    [[nodiscard]] rlimit const& before() const noexcept { return _before; }

  private:
    rlimit _before {};
};

} // namespace

TEST_CASE("StackBounds.theMainThreadsStackSurvivesALoweredLimit")
{
    // What ThreadStackBounds::settle() relies on: the main thread's stack is mapped whole, pthread answers
    // its size whatever RLIMIT_STACK is, and a lowered limit takes none of it away. A kernel that protected
    // what lies past the new limit would end the process here.
    REQUIRE(::pthread_main_np() == 1);
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto const lowest = bounds.lowestUsableAddress();
    REQUIRE(lowest.has_value());
    auto const here = isoline::runtime::testing::stackAddress();
    CHECK(bounds.settle(here, *lowest) == std::uintptr_t { 0 });
    auto const limits = StackLimitRestored {};
    auto lowered = limits.before();
    lowered.rlim_cur = rlim_t { 1 } << 20U;
    REQUIRE(here - *lowest > lowered.rlim_cur * 2);
    REQUIRE(::setrlimit(RLIMIT_STACK, &lowered) == 0);
    CHECK(bounds.lowestUsableAddress() == lowest);
    auto const deep = *lowest + (std::uintptr_t { 256 } << 10U);
    CHECK(descendTo(deep) <= deep);
}
