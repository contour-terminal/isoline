// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>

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
using isoline::debug::OffsetRange;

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
    for (auto const function: { 1U, 2U })
        for (auto const instruction: { 0U, 1U, 2U, 3U, 6U })
        {
            CAPTURE(function, instruction);
            auto const location = map.locationOf(function, instruction).value();
            CHECK(location.function == function);
            CHECK(map.ordinalOf(location) == ((function - 1) * 9) + instruction);
        }
    // The code section's count, the first body's size and its count of local runs take a byte each.
    CHECK(map.locationOf(1, 0).value().offset == map.codeSectionOffset() + 3);
    CHECK(map.locationOf(1, 8).value().offset == map.locationOf(1, 0).value().offset + 11);
}

TEST_CASE("CodeMapping.findsTheFunctionOfAByte")
{
    auto const map = mapOf(guest());
    for (auto const function: { 1U, 2U })
    {
        CAPTURE(function);
        // The count of local runs before the first instruction is the body's first byte.
        auto const begin = map.locationOf(function, 0).value().offset - 1;
        auto const end = map.locationOf(function, 8).value().offset + 1;
        CHECK(map.bodyOf(function) == OffsetRange { .begin = begin, .end = end });
        CHECK(map.functionAt(begin - 1) == std::nullopt); // The body's size.
        CHECK(map.functionAt(begin) == function);
        CHECK(map.functionAt(begin + 1) == function);
        CHECK(map.functionAt(begin + 3) == function); // Not the first byte of an instruction.
        CHECK(map.functionAt(end - 1) == function);
        CHECK(map.functionAt(end) == std::nullopt);
    }
    CHECK(map.functionAt(0) == std::nullopt);
    CHECK(map.functionAt(map.codeSectionOffset()) == std::nullopt);
    CHECK(map.functionAt(std::numeric_limits<uint32_t>::max()) == std::nullopt);

    CHECK(map.bodyOf(0)
          == std::unexpected { BreakpointError { .code = BreakpointErrorCode::ImportedFunction } });
    CHECK(map.bodyOf(3)
          == std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchFunction } });

    CHECK(map.codeOf(1).value().get().body.size() == 9);
    CHECK(map.codeOf(0).error().code == BreakpointErrorCode::ImportedFunction);
    CHECK(map.codeOf(3).error().code == BreakpointErrorCode::NoSuchFunction);

    auto const empty = mapOf(ModuleBuilder {});
    CHECK(empty.functionAt(0) == std::nullopt);
    CHECK(empty.functionAt(8) == std::nullopt);
}

TEST_CASE("CodeMapping.findsBodiesBehindSizesOfAnyLength")
{
    // Bodies whose sizes, 2 more than the instructions here, take one byte up to 127 and then two.
    for (auto const nops: { 124U, 125U, 126U, 127U, 128U, 20'000U })
    {
        CAPTURE(nops);
        auto const body = std::vector<uint8_t>(nops, 0x01);
        auto const map =
            mapOf(ModuleBuilder {}.type(FuncType {}).function(0, {}, body).function(0, {}, body));
        for (auto const function: { 0U, 1U })
        {
            auto const first = map.locationOf(function, 0).value().offset;
            CHECK(map.bodyOf(function) == OffsetRange { .begin = first - 1, .end = first + nops + 1 });
            CHECK(map.functionAt(first - 1) == function);
            CHECK(map.functionAt(first - 2) == std::nullopt);
        }
    }
}

TEST_CASE("CodeMapping.findsBodiesBehindALongCountOfFunctions")
{
    // 128 functions, whose count takes two bytes.
    auto builder = ModuleBuilder {}.type(FuncType {});
    for ([[maybe_unused]] auto const index: std::views::iota(0, 128))
        builder.function(0, {}, {});
    auto const map = mapOf(builder);
    auto const first = map.locationOf(0, 0).value().offset;
    CHECK(map.bodyOf(0) == OffsetRange { .begin = first - 1, .end = first + 1 });
    CHECK(map.functionAt(first - 2) == std::nullopt);
}

TEST_CASE("CodeMapping.namesTheNextStop")
{
    auto const map = mapOf(guest());
    for (auto const function: { 1U, 2U })
    {
        CAPTURE(function);
        auto const start = map.locationOf(function, 0).value();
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
    auto const refused =
        std::unexpected { BreakpointError { .code = BreakpointErrorCode::ImportedFunction } };
    CHECK(map.ordinalOf(CodeLocation { .function = 0, .offset = 0 }) == refused);
    CHECK(map.locationOf(0, 0) == refused);
    CHECK(map.instructionCount(0) == refused);
}

TEST_CASE("CodeMapping.refusesAnUnknownFunction")
{
    auto const map = mapOf(guest());
    auto const refused = std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchFunction } };
    CHECK(map.ordinalOf(CodeLocation { .function = 3, .offset = 0 }) == refused);
    CHECK(map.ordinalOf(CodeLocation { .function = std::numeric_limits<uint32_t>::max(), .offset = 0 })
          == refused);
    for (auto const function: { 3U, std::numeric_limits<uint32_t>::max() })
    {
        CAPTURE(function);
        CHECK(map.locationOf(function, 0) == refused);
        CHECK(map.instructionCount(function) == refused);
    }
    // Nor has a module without code any.
    CHECK(mapOf(ModuleBuilder {}).ordinalOf(CodeLocation {}) == refused);
    CHECK(mapOf(ModuleBuilder {}).locationOf(0, 0) == refused);
    CHECK(mapOf(ModuleBuilder {}).instructionCount(0) == refused);
}

TEST_CASE("CodeMapping.refusesAnInstructionPastTheBody")
{
    // The nine of each, its dead ones and its end included.
    auto const map = mapOf(guest());
    auto const refused =
        std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchInstruction } };
    for (auto const function: { 1U, 2U })
    {
        CAPTURE(function);
        CHECK(map.instructionCount(function) == 9U);
        CHECK(map.locationOf(function, 8).has_value());
        CHECK(map.locationOf(function, 9) == refused);
        CHECK(map.locationOf(function, std::numeric_limits<uint32_t>::max()) == refused);
    }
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
