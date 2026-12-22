// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

// Code locations: the area is CodeMapping, as CodeMap is the compiled engine's.

using isoline::FeatureSet;
using isoline::api::DebugCode;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::Module;
using isoline::binary::FuncType;
using isoline::binary::testing::ModuleBuilder;
using isoline::debug::BreakpointError;
using isoline::debug::BreakpointErrorCode;
using isoline::debug::CodeLocation;
using isoline::debug::CodeMap;

namespace
{

/// The module @p bytes, loaded by an interpreter with debug code or without (REQUIRE: it loads).
[[nodiscard]] Module load(std::span<std::byte const> bytes, DebugCode debugCode = DebugCode::Emitted)
{
    auto const engine = Engine { EngineConfig {
        .features = FeatureSet::all(), .engine = ExecutionEngine::Interpreter, .debugCode = debugCode } };
    auto module = engine.load(bytes);
    REQUIRE(module.has_value());
    return *module;
}

/// The map of the debug code of @p builder's module (REQUIRE: it has one).
[[nodiscard]] CodeMap mapOf(ModuleBuilder const& builder)
{
    auto map = CodeMap::of(load(builder.build()));
    REQUIRE(map.has_value());
    return *map;
}

/// A module of one import, function 0, and two functions alike, 1 and 2, whose dead code comes last.
[[nodiscard]] ModuleBuilder guest()
{
    auto const body = std::vector<uint8_t> {
        0x41, 0x01, // 0: i32.const 1, at +0
        0x1A,       // 1: drop, at +2
        0x02, 0x40, // 2: block, at +3
        0x0C, 0x00, // 3: br 0, at +5
        0x01,       // 4: nop, dead, at +7
        0x0B,       // 5: end, dead, at +8
        0x0F,       // 6: return, at +9
        0x01,       // 7: nop, dead, at +10, and the dead end 8 at +11
    };
    return ModuleBuilder {}
        .type(FuncType {})
        .importFunction("host", "f", 0)
        .function(0, {}, body)
        .function(0, {}, body);
}

/// The refusal of a location that is no stop, whose next stop is @p next.
[[nodiscard]] BreakpointError notAStop(std::optional<CodeLocation> next)
{
    return BreakpointError { .code = BreakpointErrorCode::NotAStop, .nextStop = next };
}

} // namespace

TEST_CASE("CodeMapping.mapsBothWays")
{
    auto const map = mapOf(guest());
    for (auto const codeIndex: { 0U, 1U })
        for (auto const instruction: { 0U, 1U, 2U, 3U, 6U })
        {
            CAPTURE(codeIndex, instruction);
            auto const location = map.locationOf(codeIndex, instruction);
            CHECK(location.function == codeIndex + 1);
            CHECK(map.ordinalOf(location) == (codeIndex * 9) + instruction);
        }
    // The code section's count, the first body's size and its count of local runs take a byte each.
    CHECK(map.locationOf(0, 0).offset == map.codeSectionOffset() + 3);
    CHECK(map.locationOf(0, 8).offset == map.locationOf(0, 0).offset + 11);
}

TEST_CASE("CodeMapping.namesTheNextStop")
{
    auto const map = mapOf(guest());
    for (auto const codeIndex: { 0U, 1U })
    {
        CAPTURE(codeIndex);
        auto const start = map.locationOf(codeIndex, 0);
        auto const at = [&start](uint32_t offset) {
            return CodeLocation { .function = start.function, .offset = start.offset + offset };
        };
        // Before the body, inside an instruction, and in dead code.
        CHECK(map.ordinalOf(CodeLocation { .function = start.function, .offset = 0 })
              == std::unexpected { notAStop(at(0)) });
        CHECK(map.ordinalOf(at(1)) == std::unexpected { notAStop(at(2)) });
        CHECK(map.ordinalOf(at(7)) == std::unexpected { notAStop(at(9)) });
        CHECK(map.ordinalOf(at(8)) == std::unexpected { notAStop(at(9)) });
        // Past the function's last stop: in its dead code, and past its end, where another may follow.
        CHECK(map.ordinalOf(at(10)) == std::unexpected { notAStop(std::nullopt) });
        CHECK(map.ordinalOf(at(12)) == std::unexpected { notAStop(std::nullopt) });
    }
}

TEST_CASE("CodeMapping.refusesAnImportedFunction")
{
    auto const map = mapOf(guest());
    CHECK(map.ordinalOf(CodeLocation { .function = 0, .offset = 0 })
          == std::unexpected { BreakpointError { .code = BreakpointErrorCode::ImportedFunction } });
}

TEST_CASE("CodeMapping.refusesAnUnknownFunction")
{
    auto const map = mapOf(guest());
    auto const refused = std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchFunction } };
    CHECK(map.ordinalOf(CodeLocation { .function = 3, .offset = 0 }) == refused);
    CHECK(map.ordinalOf(CodeLocation { .function = std::numeric_limits<uint32_t>::max(), .offset = 0 })
          == refused);
    // Nor has a module without code any.
    CHECK(mapOf(ModuleBuilder {}).ordinalOf(CodeLocation {}) == refused);
}

TEST_CASE("CodeMapping.refusesProductionCode")
{
    auto const map = CodeMap::of(load(guest().build(), DebugCode::Omitted));
    REQUIRE_FALSE(map.has_value());
    CHECK(map.error() == BreakpointError { .code = BreakpointErrorCode::NoDebugCode });
}

TEST_CASE("CodeMapping.givesTheCodeSectionsStartAndCustomSections")
{
    SECTION("beside a code section")
    {
        // The name "a", then two bytes of payload.
        auto const bytes = guest().rawSectionBeforeCode(0, { 0x01, 0x61, 0x07, 0x08 }).build();
        auto const map = CodeMap::of(load(bytes));
        REQUIRE(map.has_value());
        // The section's contents begin with the count of functions, after its id and its size.
        auto const contents = bytes.begin() + map->codeSectionOffset();
        CHECK(*(contents - 2) == std::byte { 10 });
        CHECK(*contents == std::byte { 2 });
        CHECK(static_cast<std::size_t>(*(contents - 1)) == static_cast<std::size_t>(bytes.end() - contents));
        // The map alone keeps the module they lie in alive.
        auto const customs = map->customSections();
        REQUIRE(customs.size() == 1);
        CHECK(customs[0].name == "a");
        CHECK(customs[0].bytes == std::vector { std::byte { 7 }, std::byte { 8 } });
    }
    SECTION("of a module without either")
    {
        auto const map = mapOf(ModuleBuilder {});
        CHECK(map.codeSectionOffset() == 0);
        CHECK(map.customSections().empty());
    }
}

TEST_CASE("Contract.CodeMapping.locationOfAnInstructionOfTheModule", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = mapOf(guest()).locationOf(0, 9);
    FAIL("SURVIVED: the location of an instruction past its function's body");
}
