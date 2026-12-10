// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <vector>

#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/testing/SyntheticFrames.hpp>

// The compiled-code index (P5b D18): the module and the part of it a return address lies in.

using isoline::compiler::CompiledCode;
using isoline::compiler::machine::Architecture;
using isoline::execution::CodePart;
using isoline::execution::CompiledCodeIndex;
using isoline::execution::testing::syntheticAdapterReturnOffset;
using isoline::execution::testing::syntheticCode;
using isoline::execution::testing::SyntheticFrame;
using isoline::execution::testing::syntheticSiteOffset;

TEST_CASE("CompiledCodeIndex.findsEveryModule")
{
    // Three modules' code, added out of address order, one of them twice (a second instance): every
    // function's site and every adapter is found in its own module and region; the trampoline is Other;
    // addresses between, below and above the modules, and a module's end, are in none.
    auto const frames = std::vector<SyntheticFrame>(3);
    auto const codes = std::vector<CompiledCode> { syntheticCode(Architecture::X64, frames),
                                                   syntheticCode(Architecture::Arm64, frames),
                                                   syntheticCode(Architecture::X64, frames) };
    auto const bases = std::vector<std::uintptr_t> { 0x5000'0000, 0x1000'0000, 0x3000'0000 };
    auto index = CompiledCodeIndex {};
    for (auto const module: { 0U, 1U, 2U, 1U })
        index.add(codes[module], bases[module]);
    for (auto const module: { 0U, 1U, 2U })
    {
        INFO("module " << module);
        auto const& code = codes[module];
        auto const base = bases[module];
        for (auto const function: { 0U, 1U, 2U })
        {
            auto const site = index.find(base + syntheticSiteOffset(function));
            REQUIRE(site.has_value());
            CHECK(site->code == &code);
            CHECK(site->base == base);
            CHECK(site->part == CodePart::Function);
            CHECK(site->offsetOf(base + syntheticSiteOffset(function)) == syntheticSiteOffset(function));
            auto const adapter = index.find(base + syntheticAdapterReturnOffset(code, function));
            REQUIRE(adapter.has_value());
            CHECK(adapter->code == &code);
            CHECK(adapter->part == CodePart::EntryAdapter);
        }
        auto const trampoline = index.find(base + code.trampolineOffset + 4);
        REQUIRE(trampoline.has_value());
        CHECK(trampoline->part == CodePart::Other);
        CHECK(index.find(base + code.codeBytes - 1).has_value());
        CHECK_FALSE(index.find(base + code.codeBytes).has_value());
        CHECK_FALSE(index.find(base - 1).has_value());
    }
    CHECK_FALSE(index.find(0).has_value());
    CHECK_FALSE(index.find(0x2000'0000).has_value());
    CHECK_FALSE(index.find(0x7000'0000).has_value());
}
