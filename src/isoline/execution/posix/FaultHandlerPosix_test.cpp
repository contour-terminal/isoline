// SPDX-License-Identifier: Apache-2.0
// The fault handler across fork(): the child starts with no fault in flight.
#include <catch2/catch_test_macros.hpp>

#include <sys/wait.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <memory>
#include <thread>
#include <tuple>

#include <unistd.h>

#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/testing/SlowFaultContext.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>

using isoline::execution::FaultHandler;
using isoline::execution::FaultHandlerConfig;
using isoline::execution::testing::SlowFaultContext;
using isoline::platform::testing::FakeFaultInterception;

TEST_CASE("FaultHandler.forkChildStartsWithNoFaultInFlight")
{
    // A fork while another thread is inside the entry: that thread does not exist in the child, so the
    // child's destructor must not wait for it (platform::runInForkChildren() resets the count). The child
    // destroys its copy of the handler and exits 0; were the count inherited, it would wait forever and be
    // killed at the deadline.
    auto interception = FakeFaultInterception {};
    auto handler = FaultHandler::install(
        FaultHandlerConfig { .roles = isoline::compiler::x86_64::X64RegisterRoles }, interception);
    REQUIRE(handler.has_value());
    auto const context = SlowFaultContext { 0x7000'0000, std::chrono::milliseconds { 2'000 } };
    auto faulting = std::thread { [&interception, &context] {
        auto faultContext = context;
        std::ignore = interception.fault(faultContext);
    } };
    REQUIRE(context.waitUntilEntered());
    auto const child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        handler->reset();
        _exit(0);
    }
    auto status = 0;
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 10 };
    auto ended = false;
    while (!ended && std::chrono::steady_clock::now() < deadline)
    {
        ended = waitpid(child, &status, WNOHANG) == child;
        if (!ended)
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
    }
    if (!ended)
    {
        std::ignore = kill(child, SIGKILL);
        std::ignore = waitpid(child, &status, 0);
    }
    faulting.join();
    CHECK(ended);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
}
