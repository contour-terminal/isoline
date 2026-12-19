// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>

using isoline::api::FaultHandlerResult;
using isoline::cli::FaultHandlerProvider;
using isoline::execution::FaultHandlerConfig;
using isoline::execution::FaultHandlerError;
using isoline::platform::InterceptionError;
using isoline::platform::testing::FakeFaultInterception;

TEST_CASE("FaultHandlerProvider.installsOnce")
{
    // The registers are given, so the handler installs on any host, the fake intercepting nothing.
    auto const config = FaultHandlerConfig { .roles = isoline::compiler::x86_64::X64RegisterRoles };
    SECTION("no request installs nothing")
    {
        auto interception = FakeFaultInterception {};
        {
            auto provider = FaultHandlerProvider { config, interception };
        }
        CHECK(interception.installs() == 0);
    }
    SECTION("two requests install one handler, and answer it twice")
    {
        auto interception = FakeFaultInterception {};
        {
            auto provider = FaultHandlerProvider { config, interception };
            auto const first = provider.handler();
            auto const second = provider.handler();
            REQUIRE(first.has_value());
            REQUIRE(second.has_value());
            CHECK(*first == *second);
            CHECK(interception.installs() == 1);
        }
        CHECK(interception.uninstalls() == 1);
    }
    SECTION("a refused install is answered again, not retried")
    {
        auto interception = FakeFaultInterception { InterceptionError::InstallRefused };
        auto provider = FaultHandlerProvider { config, interception };
        auto const first = provider.handler();
        auto const second = provider.handler();
        REQUIRE_FALSE(first.has_value());
        REQUIRE_FALSE(second.has_value());
        CHECK(first.error() == FaultHandlerError::InstallRefused);
        CHECK(second.error() == FaultHandlerError::InstallRefused);
        CHECK(interception.installs() == 1);
    }
}

TEST_CASE("FaultHandlerProvider.answersEveryThreadWithOneInstall", "[threading]")
{
    auto const config = FaultHandlerConfig { .roles = isoline::compiler::x86_64::X64RegisterRoles };
    auto interception = FakeFaultInterception {};
    auto answers = std::vector<FaultHandlerResult>(8, std::unexpected { FaultHandlerError::InstallRefused });
    {
        auto provider = FaultHandlerProvider { config, interception };
        // std::thread joined below: Apple's libc++ has no std::jthread.
        auto threads = std::vector<std::thread> {};
        for (auto& answer: answers)
            threads.emplace_back([&provider, &answer] { answer = provider.handler(); });
        for (auto& thread: threads)
            thread.join();
        CHECK(interception.installs() == 1);
        for (auto const& answer: answers)
        {
            REQUIRE(answer.has_value());
            CHECK(*answer == *answers.front());
        }
    }
    answers.clear(); // the last holder of the handler uninstalls it
    CHECK(interception.uninstalls() == 1);
}
