// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/WasmSymbols.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>
#include <isoline/symbols/testing/FakeStack.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/SourceText.hpp>
#include <isoline/symbols/testing/TestModule.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace api = isoline::api;
namespace debug = isoline::debug;
using debug::PausedGuest;
using debug::ResumeKind;
using debug::testing::DebuggedGuest;
using isoline::dwarf::testing::Bytes;

namespace
{

using Texts = std::vector<std::string>;

/// The contents of a name section that names functions.
[[nodiscard]] std::vector<std::byte> nameSection(std::vector<std::pair<uint32_t, std::string>> const& names)
{
    auto functions = Bytes {};
    functions.uleb(names.size());
    for (auto const& [function, name]: names)
    {
        functions.uleb(function).uleb(name.size());
        for (auto const character: name)
            functions.u8(static_cast<uint8_t>(character));
    }
    auto section = Bytes {};
    section.u8(1).uleb(functions.size()).append(functions);
    return { section.view().begin(), section.view().end() };
}

/// The code of a module of @p count functions, some of them named.
[[nodiscard]] debug::CodeMap namedFunctions(std::size_t count,
                                            std::vector<std::pair<uint32_t, std::string>> const& names)
{
    return codeMapOf(
        moduleOf(std::vector(count, std::vector<uint8_t> { 0x01 }), { { "name", nameSection(names) } }));
}

/// The functions of the places of a name.
[[nodiscard]] std::vector<uint32_t> functionsOf(WasmSymbols& symbols, std::string_view name)
{
    auto functions = std::vector<uint32_t> {};
    if (auto const places = symbols.placesOfFunction(name); places.has_value())
        for (auto const& place: places->places)
            functions.push_back(place.location.function);
    return functions;
}

/// All values of a scope, each as `name: type = text`.
[[nodiscard]] Texts textsOf(WasmSymbols& symbols,
                            LogicalFrame const& frame,
                            IGuest& guest,
                            std::string_view scope)
{
    auto texts = Texts {};
    for (auto const& each: symbols.scopes(frame))
        if (each.name == scope)
            for (auto const& value: symbols.variables(frame, each, guest, 0, 1000).values)
                texts.push_back(std::format("{}: {} = {}", value.name(), value.typeName(), value.text()));
    return texts;
}

/// Loads a module of the test's own into the engine of a guest.
[[nodiscard]] api::Module loadText(LiveGuest const& live, std::string_view wat)
{
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return live.load(*bytes);
}

/// What a module keeps of its custom sections.
enum class Customs : uint8_t
{
    None,
    NoDwarf, ///< All but the debug information.
    All,
};

/// A number of LEB128 at @p at, which is moved behind it.
[[nodiscard]] std::size_t lebAt(std::string_view bytes, std::size_t& at)
{
    auto value = std::size_t { 0 };
    auto shift = 0U;
    auto isMore = true;
    while (isMore)
    {
        auto const byte = static_cast<uint8_t>(bytes.at(at));
        value |= std::size_t { byte & 0x7FU } << shift;
        shift += 7;
        ++at;
        isMore = (byte & 0x80U) != 0;
    }
    return value;
}

/// A module without some of its custom sections.
[[nodiscard]] std::string stripped(std::string_view module, Customs kept)
{
    auto result = std::string { module.substr(0, 8) };
    auto at = std::size_t { 8 };
    while (at < module.size())
    {
        auto const begin = at++;
        auto const size = lebAt(module, at);
        auto const end = at + size;
        auto isKept = true;
        if (module[begin] == 0)
        {
            auto const length = lebAt(module, at);
            isKept = kept == Customs::All
                     || (kept == Customs::NoDwarf && !module.substr(at, length).starts_with(".debug_"));
        }
        if (isKept)
            result += module.substr(begin, end - begin);
        at = end;
    }
    return result;
}

} // namespace

TEST_CASE("WasmSymbols.namesFunctionsAsTheModuleDoes")
{
    auto const longest = std::string(16'384, 'x');
    auto symbols = WasmSymbols { namedFunctions(6,
                                                { { 0, "geometry::Point::length(int) const" },
                                                  { 2, "a\nb\x1b[31m" },
                                                  { 3, longest },
                                                  { 4, longest + "y" } }) };
    auto const names = [&] {
        auto result = Texts {};
        for (auto const function: std::views::iota(0U, 6U))
        {
            auto stack = FakeStack { { debug::CodeLocation { .function = function, .offset = 0 } } };
            result.push_back(symbols.stack(stack).front().function);
        }
        return result;
    }();
    CHECK(names
          == Texts { "geometry::Point::length(int) const",
                     "function1",
                     R"(a\x0ab\x1b[31m)",
                     longest,
                     "function4",
                     "function5" });

    // Found as it is shown, and as a person writes it.
    for (auto const* const name:
         { "geometry::Point::length(int) const", "Point::length", "length", "geometry::Point::length" })
        CHECK(functionsOf(symbols, name) == std::vector { 0U });
    CHECK(functionsOf(symbols, R"(a\x0ab\x1b[31m)") == std::vector { 2U });
    CHECK(functionsOf(symbols, "function5") == std::vector { 5U });
    for (auto const* const name: { "", "Line::length", "function6", "function0" })
        CHECK(symbols.placesOfFunction(name).error().code == SymbolErrorCode::NoSuchFunction);
}

TEST_CASE("WasmSymbols.stopsAtTheFirstInstructionOfEachFunctionOfAName")
{
    auto const map = namedFunctions(3, { { 0, "same" }, { 1, "other" }, { 2, "same" } });
    auto symbols = WasmSymbols { map };
    auto const places = symbols.placesOfFunction("same").value();
    REQUIRE(places.places.size() == 2);
    CHECK(places.places[0].location == map.locationOf(0, 0).value());
    CHECK(places.places[1].location == map.locationOf(2, 0).value());
    CHECK(places.position == SourcePosition {});
    CHECK(places.places[0].position == SourcePosition {});
}

TEST_CASE("WasmSymbols.hasNoFilesAndNoLines")
{
    auto const map = namedFunctions(1, {});
    auto symbols = WasmSymbols { map };
    auto const where = map.locationOf(0, 0).value();
    CHECK(symbols.files().empty());
    auto const lines = std::array { 1U, 2U };
    auto const places = symbols.placesOf("a.c", lines);
    REQUIRE(places.size() == 2);
    for (auto const& place: places)
        CHECK(place.error().code == SymbolErrorCode::NoDebugInformation);
    CHECK(symbols.linesWithCode("a.c", 1, 2).error().code == SymbolErrorCode::NoDebugInformation);
    CHECK_FALSE(symbols.positionOf(where).has_value());
    CHECK_FALSE(symbols.prologueAt(where).has_value());
}

TEST_CASE("WasmSymbols.stepsByAnInstruction")
{
    auto const map = namedFunctions(1, {});
    auto symbols = WasmSymbols { map };
    auto const where = map.locationOf(0, 0).value();
    for (auto const kind: { ResumeKind::StepIn, ResumeKind::StepOver, ResumeKind::StepOut })
    {
        auto const plan = symbols.stepPlan({}, where, kind);
        CHECK(plan.kind == kind);
        CHECK(plan.within.empty());
    }
    auto const further = symbols.finishStep(where, ResumeKind::StepIn, SteppedFrame::Stands);
    REQUIRE(further.has_value());
    CHECK(further->kind == ResumeKind::StepIn);
    CHECK(further->within == std::vector { map.bodyOf(0).value() });
    CHECK_FALSE(symbols.finishStep(where, ResumeKind::StepOver, SteppedFrame::Stands).has_value());
    CHECK_FALSE(symbols.finishStep(where, ResumeKind::StepOut, SteppedFrame::Stands).has_value());
    CHECK_FALSE(symbols.finishStep({ .function = 7 }, ResumeKind::StepIn, SteppedFrame::Stands).has_value());
}

TEST_CASE("WasmSymbols.boundsTheNamesOfAStack")
{
    // A recursion of a function with a long name.
    auto const map = namedFunctions(1, { { 0, std::string(16'000, 'x') } });
    auto symbols = WasmSymbols { map };
    auto places = std::vector<std::optional<debug::CodeLocation>>(5'000, map.locationOf(0, 0).value());
    places.emplace_back(std::nullopt);
    auto stack = FakeStack { std::move(places) };
    auto const frames = symbols.stack(stack);
    REQUIRE(frames.size() == 5'001);
    CHECK(frames.front().function.size() == 16'000);
    CHECK(frames[4'999].function == "function0");
    CHECK(frames[4'999].physicalFrame == 4'999);
    CHECK(symbols.scopes(frames[4'999]).size() == 1);
    auto bytes = std::size_t { 0 };
    for (auto const& frame: frames)
        bytes += frame.function.size();
    CHECK(bytes < 17'000'000);
    // One without a location has neither a name nor scopes.
    CHECK(frames.back() == LogicalFrame { .physicalFrame = 5'000 });
    CHECK(symbols.scopes(frames.back()).empty());
}

TEST_CASE("WasmSymbols.knowsNothingOfAFunctionThatTheModuleHasNot")
{
    // Whatever an IStack of one's own says, and a frame that was kept for another module.
    auto const map = namedFunctions(1, {});
    auto symbols = WasmSymbols { map };
    auto stack =
        FakeStack { { debug::CodeLocation { .function = 7, .offset = 0 }, map.locationOf(0, 0).value() } };
    auto const frames = symbols.stack(stack);
    REQUIRE(frames.size() == 2);
    CHECK(frames.front() == LogicalFrame {});
    CHECK(frames.back().function == "function0");
    auto foreign = frames.back();
    foreign.token.first = 8;
    CHECK(symbols.scopes(foreign).empty());
    auto guest = FakeGuest {};
    for (auto const space: { WasmSpace::Local, WasmSpace::Operand, WasmSpace::Global })
        CHECK(symbols.variables(foreign, { .token = { .first = std::to_underlying(space) } }, guest, 0, 10)
                  .values.empty());
}

TEST_CASE("WasmSymbols.makesNoNamesBeyondWhatAStackMayTake")
{
    // Each of the names is shown in four times its bytes: 262 of them fit. The last one alone would, too, but
    // no name is made any more once one did not fit.
    auto names = std::vector<std::pair<uint32_t, std::string>> {};
    for (auto const function: std::views::iota(0U, 300U))
        names.emplace_back(function, std::string(16'000, '\x01'));
    names.emplace_back(300U, "last");
    auto const map = namedFunctions(301, names);
    auto symbols = WasmSymbols { map };
    auto places = std::vector<std::optional<debug::CodeLocation>> {};
    for (auto const function: std::views::iota(0U, 301U))
        places.emplace_back(map.locationOf(function, 0).value());
    auto stack = FakeStack { std::move(places) };
    auto const frames = symbols.stack(stack);
    CHECK(frames[261].function.size() == 64'000);
    CHECK(frames[262].function == "function262");
    CHECK(frames[300].function == "function300");
    CHECK(functionsOf(symbols, "last") == std::vector { 300U });
}

TEST_CASE("WasmSymbols.readsAPageOnce")
{
    // A guest that counts how often it is asked.
    class Counted final: public IGuest
    {
      public:
        [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t /*address*/,
                                                                std::span<std::byte> /*into*/) override
        {
            return std::unexpected { ReadError::NoMemory };
        }
        [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace /*space*/, uint32_t /*index*/) override
        {
            return std::nullopt;
        }
        [[nodiscard]] WasmValues wasmValues(WasmSpace /*space*/, uint32_t first, uint32_t count) override
        {
            ++asked;
            auto result = WasmValues { .values = {}, .end = WasmValuesEnd::Complete };
            for (auto const index: std::views::iota(first, std::min(first + count, 3U)))
                result.values.push_back(
                    { .kind = WasmValueKind::I32,
                      .bits = { .bytes = { static_cast<std::byte>((10 * index) + changed) }, .size = 4 } });
            return result;
        }
        [[nodiscard]] std::expected<void, WriteError> writeMemory(
            uint64_t /*address*/, std::span<std::byte const> /*from*/) override
        {
            return std::unexpected { WriteError::NoMemory };
        }
        [[nodiscard]] std::expected<void, WriteError> writeWasm(WasmSpace /*space*/,
                                                                uint32_t /*index*/,
                                                                WasmBits const& /*value*/) override
        {
            if (refusal.has_value())
                return std::unexpected { *refusal };
            changed = 5;
            return {};
        }
        [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t /*tableIndex*/) override
        {
            return std::nullopt;
        }

        int asked = 0;
        uint32_t changed = 0;
        std::optional<WriteError> refusal {}; ///< What a write fails with; nothing if it does not.
    };

    auto const bytes = isoline::text::compileText(R"((module
        (global (mut i32) (i32.const 0)) (global (mut i32) (i32.const 0)) (global (mut i32) (i32.const 0))
        (func)))",
                                                  isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const map = codeMapOf(*bytes);
    auto symbols = WasmSymbols { map };
    auto stack = FakeStack { { map.locationOf(0, 0).value() } };
    auto const frame = symbols.stack(stack).front();
    auto guest = Counted {};
    for (auto const& scope: symbols.scopes(frame))
    {
        guest.asked = 0;
        guest.changed = 0;
        auto const values = symbols.variables(frame, scope, guest, 1, 10).values;
        REQUIRE(values.size() == 2);
        CHECK(values[0].text() == "10");
        CHECK(values[1].text() == "20");
        CHECK(values[1].typeName() == "i32");
        CHECK(guest.asked == 1);
        if (scope.name != "Globals")
            continue;
        // What is written is what the guest has then.
        CHECK(values[1].write("7").has_value());
        CHECK(values[1].text() == "25");
        CHECK(guest.asked == 2);
        // Of a thread that waits nothing can be changed, whether the global is a constant or not.
        auto const refused = [&](WriteError error) {
            guest.refusal = error;
            return values[1].write("7").error();
        };
        CHECK(refused(WriteError::NotWritable)
              == SymbolError { .code = SymbolErrorCode::NotWritable, .detail = "the global is a constant" });
        CHECK(refused(WriteError::ReadOnly)
              == SymbolError { .code = SymbolErrorCode::NotWritable, .detail = "it cannot be changed here" });
    }
}

TEST_CASE("WasmSymbols.showsWhatTheMachineHas")
{
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const module = debugged.load("a", R"((module
        (type $pair (struct (field i32) (field i32)))
        (type $list (array i8))
        (tag $e)
        (global $counter (mut i64) (i64.const -7))
        (global $fixed f32 (f32.const 1.5))
        (global $target funcref (ref.func 0))
        (func (export "main") (param i32) (result i32)
            (local i64 f32 f64 v128 funcref anyref (ref null $pair) exnref externref anyref)
            (local.set 1 (i64.const -2)) (local.set 2 (f32.const 0.1)) (local.set 3 (f64.const -0.5))
            (local.set 4 (v128.const i64x2 3 4)) (local.set 5 (ref.func 0)) (local.set 6 (ref.i31 (i32.const 1)))
            (local.set 7 (struct.new $pair (i32.const 1) (i32.const 2)))
            (local.set 8 (block $caught (result (ref exn))
                (try_table (catch_all_ref $caught) (throw $e)) unreachable))
            (local.set 10 (array.new $list (i32.const 1) (i32.const 2)))
            (i32.const -100) (f64.const 2.5) (local.get 7) (ref.null extern)
            nop
            drop drop drop drop
            (i32.add (local.get 0) (i32.wrap_i64 (global.get $counter))))))");
    auto const& instructions = module.decoded.code.front().body;
    auto const nop =
        std::ranges::find(instructions, isoline::binary::Opcode::Nop, &isoline::binary::Instruction::opcode);
    static_cast<void>(debugged.breakAt(module, 0, static_cast<uint32_t>(nop - instructions.begin())));
    auto symbols = WasmSymbols { debug::CodeMap::of(module.module).value() };
    auto stops = 0;
    debugged.intercept = [&](PausedGuest& paused) -> std::optional<debug::Resume> {
        ++stops;
        auto stack = PausedGuestStack { paused, module.module };
        auto const frames = symbols.stack(stack);
        REQUIRE(frames.size() == 1);
        auto const& frame = frames.front();
        auto& guest = stack.guest(0);
        auto const show = [&](std::string_view scope) {
            return textsOf(symbols, frame, guest, scope);
        };

        auto names = Texts {};
        for (auto const& scope: symbols.scopes(frame))
            names.push_back(scope.name);
        CHECK(names == Texts { "Locals", "Operands", "Globals" });
        CHECK(show("Locals")
              == Texts { "local0: i32 = 7",
                         "local1: i64 = -2",
                         "local2: f32 = 0.1",
                         "local3: f64 = -0.5",
                         "local4: v128 = 0x00000000000000040000000000000003",
                         "local5: (ref null func) = function",
                         "local6: (ref null any) = i31",
                         "local7: (ref null 0) = struct",
                         "local8: (ref null exn) = exception",
                         "local9: (ref null extern) = null",
                         "local10: (ref null any) = array" });
        CHECK(show("Operands")
              == Texts { "operand0: i32 = -100",
                         "operand1: f64 = 2.5",
                         "operand2: (ref struct) = struct",
                         "operand3: ref = null" });
        CHECK(show("Globals")
              == Texts { "global0: i64 = -7", "global1: f32 = 1.5", "global2: (ref null func) = function" });

        // A page that ends before the last one says so.
        auto const scopes = symbols.scopes(frame);
        auto const page = symbols.variables(frame, scopes[1], guest, 1, 2);
        CHECK(page.values.size() == 2);
        CHECK(page.values.front().name() == "operand1");
        CHECK(page.end == WalkEnd::PageFull);
        CHECK(symbols.variables(frame, scopes[1], guest, 1, 3).end == WalkEnd::Complete);
        CHECK(symbols.variables(frame, scopes[0], guest, 9, 1).end == WalkEnd::PageFull);
        for (auto const& scope: scopes)
            for (auto const first: { uint64_t { 100 }, uint64_t { 1 } << 32U, ~uint64_t { 0 } })
            {
                auto const none = symbols.variables(frame, scope, guest, first, 10);
                CHECK(none.values.empty());
                CHECK(none.end == WalkEnd::Complete);
            }

        auto const write = [&](std::size_t scope, uint64_t index, std::string_view text) {
            auto const value = symbols.variables(frame, scopes[scope], guest, index, 1).values.front();
            auto const written = value.write(text);
            return written.has_value() ? value.text() : std::string { describe(written.error()) };
        };
        // A value is a number, and has a place of its own.
        auto const valueAt = [&](std::size_t scope, uint64_t index) {
            return symbols.variables(frame, scopes[scope], guest, index, 1).values.front();
        };
        CHECK(valueAt(0, 0).place() == valueAt(0, 0).place());
        CHECK(valueAt(0, 0).place() != valueAt(0, 1).place());
        CHECK(valueAt(0, 0).place() != valueAt(2, 0).place());
        for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 6 }))
        {
            auto const value = valueAt(0, index);
            CAPTURE(value.name(), value.typeName(), value.text());
            auto const number = value.number();
            auto const isNumber = value.typeName().starts_with('i') || value.typeName().starts_with('f');
            REQUIRE(number.has_value() == isNumber);
            if (isNumber)
                CHECK(std::visit(core::Overloaded {
                                     [](isoline::symbols::Address address) {
                                         return std::format("{}", address.value);
                                     },
                                     [](auto each) { return std::format("{}", each); },
                                 },
                                 *number)
                      == value.text());
        }
        auto const notWritable = [](std::string_view why) {
            return describe({ .code = SymbolErrorCode::NotWritable, .detail = std::string { why } });
        };
        auto const outOfRange = describe({ .code = SymbolErrorCode::OutOfRange });
        CHECK(write(0, 0, "0xffffffff") == "-1");
        CHECK(write(0, 0, "4294967296") == outOfRange);
        CHECK(write(0, 0, "x") == outOfRange);
        CHECK(write(0, 0, " 50 ") == "50");
        CHECK(write(0, 2, "2.5") == "2.5");
        CHECK(write(0, 3, "-inf") == "-inf");
        // A NaN with data in it, as it is shown.
        CHECK(write(0, 3, "nan 0xfff8000000001234") == "nan 0xfff8000000001234");
        CHECK(write(0, 3, "nan") == "nan 0x7ff8000000000000");
        CHECK(write(0, 2, "nan 0x7fc00001") == "nan 0x7fc00001");
        for (auto const* const text: { "nan 0x3f800000", "nan 0x1ffc00001", "nan 0x7f800000", "nan x" })
            CHECK(write(0, 2, text) == outOfRange);
        CHECK(write(0, 4, "0x10000000000000002") == "0x00000000000000010000000000000002");
        CHECK(write(0, 5, "null") == notWritable("a reference is made by the program alone"));
        CHECK(write(1, 0, "1")
              == notWritable("operands cannot be changed, but the locals that they came from"));
        CHECK(write(2, 0, "8") == "8");
        CHECK(write(2, 1, "8") == notWritable("the global is a constant"));
        CHECK(write(2, 2, "null") == notWritable("a reference is made by the program alone"));
        return debug::Resume {};
    };
    CHECK(debugged.call(debugged.instantiate(module), "main", 7) == 58U);
    CHECK(stops == 1);
}

TEST_CASE("WasmSymbols.showsNoOperandsOfAnInstructionThatTrapped")
{
    auto debugged = DebuggedGuest { api::bestDispatch(), { .traps = debug::StopOnTrap::Yes } };
    auto const module = debugged.load("a", R"((module
        (func $divide (param i32) (result i32) (i32.div_u (i32.const 1) (local.get 0)))
        (func (export "main") (param i32) (result i32) (i32.const 9) (call $divide (i32.const 0)) i32.add)))");
    auto symbols = WasmSymbols { debug::CodeMap::of(module.module).value() };
    auto operands = std::vector<Texts> {};
    auto ends = std::vector<WalkEnd> {};
    debugged.intercept = [&](PausedGuest& paused) -> std::optional<debug::Resume> {
        auto stack = PausedGuestStack { paused, module.module };
        for (auto const& frame: symbols.stack(stack))
        {
            auto& guest = stack.guest(frame.physicalFrame);
            operands.push_back(textsOf(symbols, frame, guest, "Operands"));
            for (auto const& scope: symbols.scopes(frame))
                if (scope.name == "Operands")
                    ends.push_back(symbols.variables(frame, scope, guest, 0, 10).end);
        }
        return debug::Resume {};
    };
    CHECK_FALSE(debugged.call(debugged.instantiate(module), "main", 7).has_value());
    // The caller's are those below the arguments of its call.
    CHECK(operands == std::vector<Texts> { {}, { "operand0: i32 = 9" } });
    CHECK(ends == std::vector { WalkEnd::NotReadable, WalkEnd::Complete });
}

TEST_CASE("WasmSymbols.countsImportsFirst")
{
    // The numbers are those of the module's index spaces, and so are the names.
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const module = debugged.load("a", R"((module
        (func $before (import "host" "before"))
        (global $given (import "host" "given") f64)
        (global $own (mut i32) (i32.const 5))
        (func (export "main") (param i32) (result i32) (block (nop)) (local.get 0))))");
    auto const type = api::GlobalType { .type = isoline::binary::F64 };
    auto const quarter = api::F64 { .bits = std::bit_cast<uint64_t>(0.25) };
    debugged.imports.define("host", "given", debugged.store().defineGlobal(type, quarter).value());
    debugged.imports.define(
        "host",
        "before",
        isoline::binary::FuncType {},
        isoline::runtime::makeHostFunction(
            [](isoline::runtime::HostContext& /*context*/,
               std::span<api::Value const> /*arguments*/,
               std::span<api::Value> /*results*/) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
                return {};
            }));
    auto symbols = WasmSymbols { debug::CodeMap::of(module.module).value() };
    CHECK(symbols.placesOfFunction("function0").error().code == SymbolErrorCode::NoSuchFunction);
    auto const places = symbols.placesOfFunction("function1").value().places;
    REQUIRE(places.size() == 1);
    REQUIRE(debugged.debugger().setBreakpoint(module.module, places.front().location).has_value());
    auto seen = Texts {};
    debugged.intercept = [&](PausedGuest& paused) -> std::optional<debug::Resume> {
        auto stack = PausedGuestStack { paused, module.module };
        auto const frame = symbols.stack(stack).front();
        seen.push_back(frame.function);
        for (auto const& text: textsOf(symbols, frame, stack.guest(0), "Globals"))
            seen.push_back(text);
        for (auto const& scope: symbols.scopes(frame))
            for (auto const& value: symbols.variables(frame, scope, stack.guest(0), 0, 10).values)
            {
                CHECK(value.childCount() == ChildCount { 0 });
                CHECK(value.children(0, 10).values.empty());
                CHECK(value.raw().text() == value.text());
            }
        return debug::Resume {};
    };
    CHECK(debugged.call(debugged.instantiate(module), "main", 7) == 7U);
    CHECK(seen == Texts { "function1", "global0: f64 = 0.25", "global1: i32 = 5" });
}

TEST_CASE("WasmSymbols.givesManyValuesPageByPage")
{
    // 3,000 locals, 1,500 globals and 1,200 operands.
    auto text = std::string { "(module " };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1'500))
        text += "(global (mut i32) (i32.const 1))";
    text += "(func (export \"main\") (param i32) (result i32) (local";
    for ([[maybe_unused]] auto const index: std::views::iota(1, 3'000))
        text += " i32";
    text += ")";
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1'200))
        text += "(local.get 0)";
    text += "nop";
    for ([[maybe_unused]] auto const index: std::views::iota(1, 1'200))
        text += " i32.add";
    text += "))";
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const module = debugged.load("a", text);
    static_cast<void>(debugged.breakAt(module, 0, 1'200));
    auto symbols = WasmSymbols { debug::CodeMap::of(module.module).value() };
    auto counts = std::vector<std::size_t> {};
    debugged.intercept = [&](PausedGuest& paused) -> std::optional<debug::Resume> {
        auto stack = PausedGuestStack { paused, module.module };
        auto const frame = symbols.stack(stack).front();
        for (auto const& scope: symbols.scopes(frame))
        {
            auto first = uint64_t { 0 };
            auto page = Children { .values = {}, .end = WalkEnd::PageFull };
            while (page.end == WalkEnd::PageFull)
            {
                page = symbols.variables(frame, scope, stack.guest(0), first, 100'000);
                REQUIRE_FALSE(page.values.empty());
                CHECK(page.values.size() <= 1'000);
                CHECK(page.values.front().name().ends_with(std::to_string(first)));
                first += page.values.size();
            }
            counts.push_back(first);
        }
        return debug::Resume {};
    };
    CHECK(debugged.call(debugged.instantiate(module), "main", 2) == 2'400U);
    CHECK(counts == std::vector<std::size_t> { 3'000, 1'200, 1'500 });
}

TEST_CASE("WasmSymbols.saysThatAGuestWithoutTheMachinesValuesHasNone")
{
    // An IGuest that a client wrote for a language's source alone.
    auto const map = guestMap("loops-o0-v4");
    auto symbols = WasmSymbols { map };
    auto stack = FakeStack {
        { map.locationOf(static_cast<uint32_t>(map.module().importedCount(isoline::binary::ExternKind::Func)),
                         0)
              .value() }
    };
    auto guest = FakeGuest {};
    auto const frame = symbols.stack(stack).front();
    for (auto const& text: textsOf(symbols, frame, guest, "Globals"))
        CHECK(text.ends_with(" = not available"));
    auto const scopes = symbols.scopes(frame);
    auto const globals =
        std::ranges::find_if(scopes, [](Scope const& each) { return each.name == "Globals"; });
    REQUIRE(globals != scopes.end());
    auto const values = symbols.variables(frame, *globals, guest, 0, 10).values;
    REQUIRE_FALSE(values.empty());
    CHECK_FALSE(values.front().number().has_value());
    auto const written = values.front().write("1");
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error() == SymbolError { .code = SymbolErrorCode::NotWritable, .detail = "not available" });
    CHECK(textsOf(symbols, frame, guest, "Operands").empty());
    CHECK(symbols.variables(frame, { .token = { .first = 3 } }, guest, 0, 1).values.empty());
    CHECK(symbols.variables({}, symbols.scopes(frame).front(), guest, 0, 1).values.empty());
}

TEST_CASE("WasmSymbols.areTheSourceOfEveryGuest")
{
    // With DWARF or without, with names or without: at the first stops in each, the frames are those of the
    // engine, and it has every value.
    auto const customs = GENERATE(Customs::All, Customs::NoDwarf, Customs::None);
    auto const guest = GENERATE(Catch::Generators::from_range(isoline::dwarf::testing::guestNames()));
    CAPTURE(guest, static_cast<int>(customs));
    auto live = LiveGuest { guest, api::bestDispatch(), { .entry = debug::StopAtEntry::Yes } };
    auto const bytes = stripped(isoline::dwarf::testing::readGuestFile(guest + ".wasm"), customs);
    auto const module = live.load(std::as_bytes(std::span { bytes }));
    auto const map = debug::CodeMap::of(module).value();
    CHECK(DwarfSymbols::create(map).has_value() == (customs == Customs::All));
    auto symbols = WasmSymbols { map };
    auto const hasNames =
        std::ranges::any_of(map.customSections(), [](auto const& section) { return section.name == "name"; });
    // One of the guests has no names of its own.
    CHECK((!hasNames || customs != Customs::None));
    auto const globals =
        map.module().importedCount(isoline::binary::ExternKind::Global) + map.module().globals.size();
    auto stops = 0;
    auto values = std::size_t { 0 };
    live.onStopped = [&](PausedGuest& paused) -> debug::Resume {
        auto stack = PausedGuestStack { paused, module };
        auto const frames = symbols.stack(stack);
        REQUIRE(frames.size() == paused.frames().size());
        for (auto const& frame: frames)
        {
            auto const& engine = paused.frames()[frame.physicalFrame];
            if (engine.kind == debug::FrameKind::Host)
                continue;
            CHECK(frame.function.starts_with("function") == !hasNames);
            CHECK(frame.ranges == std::vector { map.bodyOf(engine.location.function).value() });
            auto const count = [&](std::string_view scope) {
                auto const texts = textsOf(symbols, frame, stack.guest(frame.physicalFrame), scope);
                CHECK(std::ranges::none_of(texts,
                                           [](auto const& text) { return text.contains("not available"); }));
                values += texts.size();
                return texts.size();
            };
            CHECK(count("Locals")
                  == std::min<std::size_t>(paused.locals(frame.physicalFrame).value().size(), 1'000));
            CHECK(count("Operands") == paused.operands(frame.physicalFrame).value().size());
            CHECK(count("Globals") == globals);
        }
        return ++stops < 300 ? debug::Resume { .kind = ResumeKind::StepIn } : debug::Resume {};
    };
    // Looking changed nothing.
    auto const instance = live.store().instantiate(module, api::Imports {}).value();
    if (auto const initialize = instance.typed<void()>("_initialize"))
        CHECK(initialize->call(live.store()).has_value());
    auto const result = instance.typed<int32_t()>("run").value().call(live.store());
    CHECK(result.value() == LiveGuest { guest }.run());
    // The shortest guest, an optimised one, is done after 80.
    CHECK(stops > 50);
    CHECK(values > 200);
}

TEST_CASE("WasmSymbols.areAStopOfNoStepFromCodeWithASource")
{
    // As without any source for that module: what the line calls has no lines to show, so that a step in ends
    // at the next one, as one over does. From within the module a step is of one instruction.
    for (auto const kind: { ResumeKind::StepIn, ResumeKind::StepOver })
    {
        CAPTURE(static_cast<int>(kind));
        auto live = LiveGuest { "stack-o0-v5" };
        live.breakAtLineWith("stack.c", "// stop: calls-out");
        auto const foreign = loadText(live, R"((module
            (func $twice (param i32) (result i32) (i32.add (local.get 0) (local.get 0)))
            (func (export "call") (param i32) (result i32) (call $twice (local.get 0)))))");
        auto const map = debug::CodeMap::of(foreign).value();
        auto machine = WasmSymbols { map };
        auto const other = live.store().instantiate(foreign, api::Imports {}).value();
        auto const modules =
            std::to_array<ModuleSymbols>({ { .module = live.module(), .source = live.symbols() },
                                           { .module = foreign, .source = machine } });
        auto driver = StepDriver {};
        auto seen = Texts {};
        live.onStopped = [&](PausedGuest& paused) -> debug::Resume {
            auto program = PausedProgram { paused, modules };
            if (auto plan = driver.stopped(program, paused.reason()))
                return *std::move(plan);
            auto const& frame = driver.shown().front();
            seen.push_back(std::format("{}: {}", simpleName(frame.function), lineOf(frame)));
            if (seen.size() == 2)
                return {};
            auto const function = api::Ref { .kind = api::RefKind::Func,
                                             .heap = { .kind = isoline::binary::AbstractHeapType::Func },
                                             .address = other.function("call").value().address() };
            CHECK(paused.setTableElement(paused.frames().front().instance, 0, 1, function).has_value());
            return driver.step(kind).value();
        };
        CHECK(live.call("callsOut", { 5 }) == 115);
        CHECK(seen
              == Texts { "callsOut: int result = operation(value);", "callsOut: return before + result;" });
    }
}

TEST_CASE("WasmSymbols.stepThroughCodeInstructionByInstruction")
{
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const module = debugged.load("a", R"((module
        (func $twice (param i32) (result i32) (i32.add (local.get 0) (local.get 0)))
        (func (export "main") (param i32) (result i32) (i32.add (call $twice (local.get 0)) (i32.const 1)))))");
    static_cast<void>(debugged.breakAt(module, 1, 1));
    auto symbols = WasmSymbols { debug::CodeMap::of(module.module).value() };
    auto const modules = std::to_array<ModuleSymbols>({ { .module = module.module, .source = symbols } });
    // At the call: into it, one over, out of it to behind the call, and one more.
    auto const kinds = std::to_array({ ResumeKind::StepIn,
                                       ResumeKind::StepOver,
                                       ResumeKind::StepOut,
                                       ResumeKind::StepOver,
                                       ResumeKind::Continue });
    auto driver = StepDriver {};
    auto seen = Texts {};
    debugged.intercept = [&](PausedGuest& paused) -> std::optional<debug::Resume> {
        auto program = PausedProgram { paused, modules };
        CHECK_FALSE(driver.stopped(program, paused.reason()).has_value());
        CHECK(driver.shown().size() == paused.frames().size());
        seen.push_back(module.textOf(paused.frames().front().location));
        return driver.step(kinds.at(seen.size() - 1));
    };
    CHECK(debugged.call(debugged.instantiate(module), "main", 7) == 15U);
    CHECK(seen == Texts { "a1:1", "a0:0", "a0:1", "a1:2", "a1:3" });
}
