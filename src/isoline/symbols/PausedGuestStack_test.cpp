// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/Target.hpp>

using namespace isoline::symbols;
using isoline::debug::PausedGuest;
using isoline::debug::Resume;
using isoline::debug::testing::DebuggedGuest;
using isoline::debug::testing::NamedModule;
namespace api = isoline::api;

namespace
{

/// A value of @p size bytes whose low 64 bits are @p low.
[[nodiscard]] WasmBits bits(uint64_t low, uint8_t size, uint64_t high = 0)
{
    auto result = WasmBits { .size = size };
    for (auto const index: std::views::iota(0U, 8U))
    {
        result.bytes[index] = static_cast<std::byte>(low >> (8 * index));
        result.bytes[8 + index] = static_cast<std::byte>(high >> (8 * index));
    }
    return result;
}

/// Whether two values are the same.
[[nodiscard]] bool isSame(std::optional<WasmBits> const& left, WasmBits const& right)
{
    return left.has_value() && left->size == right.size && left->bytes == right.bytes;
}

/// Calls the export "main" of @p module, which has a breakpoint at one of its instructions, with 7.
/// @param look What to do at each stop.
/// @return What it returns (REQUIRE: it does); at each stop @p look was called, at least once.
uint32_t lookAt(DebuggedGuest& debugged,
                NamedModule const& module,
                std::function<void(PausedGuest&)> const& look)
{
    auto stops = 0;
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        ++stops;
        look(guest);
        return Resume {};
    };
    auto const result = debugged.call(debugged.instantiate(module), "main", 7);
    debugged.intercept = {};
    CHECK(stops > 0);
    REQUIRE(result.has_value());
    return *result;
}

constexpr auto OneByte = std::size_t { 1 };

} // namespace

TEST_CASE("PausedGuestStack.readsAndWritesLocals")
{
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const module = debugged.load("a", R"((module
        (func (export "main") (param i32) (result i32)
            (local i64 f32 f64 v128 funcref anyref)
            (local.set 1 (i64.const -2)) (local.set 2 (f32.const 1.5)) (local.set 3 (f64.const -0.5))
            (local.set 4 (v128.const i64x2 3 4)) (local.set 6 (ref.i31 (i32.const 1)))
            (i32.const 100)
            nop
            (i32.add (i32.add (local.get 0) (i32.wrap_i64 (local.get 1))))
            (i32.add (i32.wrap_i64 (i64x2.extract_lane 1 (local.get 4))))
            (i32.add (i32.trunc_f64_s (local.get 3)))
            (i32.add (i32.trunc_f32_s (local.get 2))))))");
    static_cast<void>(debugged.breakAt(module, 0, 13));
    auto const outcome = lookAt(debugged, module, [&](PausedGuest& paused) {
        auto stack = PausedGuestStack { paused, module.module };
        CHECK(stack.count() == 1);
        auto& guest = stack.guest(0);
        CHECK(&guest == &stack.guest(0));
        auto const local = [&guest](uint32_t index) {
            return guest.readWasm(WasmSpace::Local, index);
        };
        CHECK(isSame(local(0), bits(7, 4)));
        CHECK(isSame(local(1), bits(~uint64_t { 1 }, 8)));
        CHECK(isSame(local(2), bits(0x3FC0'0000, 4)));
        CHECK(isSame(local(3), bits(0xBFE0'0000'0000'0000, 8)));
        CHECK(isSame(local(4), bits(3, 16, 4)));
        // No value of a language lies in a reference.
        CHECK_FALSE(local(5).has_value());
        CHECK_FALSE(local(6).has_value());
        CHECK_FALSE(local(7).has_value());
        // The operand is there, but nobody can say that it is the one that was meant.
        REQUIRE(paused.operands(0).value().size() == 1);
        CHECK_FALSE(guest.readWasm(WasmSpace::Operand, 0).has_value());

        auto const write = [&guest](uint32_t index, WasmBits const& value) {
            return guest.writeWasm(WasmSpace::Local, index, value);
        };
        CHECK(write(0, bits(8, 8)).error() == WriteError::WrongSize);
        CHECK(write(1, bits(8, 4)).error() == WriteError::WrongSize);
        CHECK(write(5, bits(8, 4)).error() == WriteError::NoSuchValue);
        CHECK(write(7, bits(8, 4)).error() == WriteError::NoSuchValue);
        CHECK(guest.writeWasm(WasmSpace::Operand, 0, bits(8, 4)).error() == WriteError::NotWritable);
        CHECK(isSame(local(0), bits(7, 4)));
        CHECK(write(0, bits(1'000, 4)).has_value());
        CHECK(write(1, bits(20'000, 8)).has_value());
        CHECK(write(2, bits(0x4040'0000, 4)).has_value());           // 3
        CHECK(write(3, bits(0x4014'0000'0000'0000, 8)).has_value()); // 5
        CHECK(write(4, bits(0, 16, 300'000)).has_value());
        CHECK(isSame(local(4), bits(0, 16, 300'000)));
        // Another stack of the same stop sees it.
        CHECK(isSame(PausedGuestStack { paused, module.module }.guest(0).readWasm(WasmSpace::Local, 0),
                     bits(1'000, 4)));
    });
    CHECK(outcome == 321'108);
}

TEST_CASE("PausedGuestStack.readsAndWritesMemoryAndGlobals")
{
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const module = debugged.load("a", R"((module (memory 1 3) (memory $other 1)
        (global $changes (mut i32) (i32.const 4)) (global $stays i64 (i64.const 5))
        (global $reference (mut externref) (ref.null extern))
        (data (i32.const 65532) "\01\02\03\04")
        (func (export "main") (param i32) (result i32)
            nop
            (drop (memory.grow (i32.const 1)))
            nop
            (i32.add (global.get $changes) (i32.load8_u (i32.const 65536))))))");
    static_cast<void>(debugged.breakAt(module, 0, 0));
    static_cast<void>(debugged.breakAt(module, 0, 4));
    auto stops = 0;
    auto const outcome = lookAt(debugged, module, [&](PausedGuest& paused) {
        auto stack = PausedGuestStack { paused, module.module };
        auto& guest = stack.guest(0);
        auto two = std::array<std::byte, 2> {};
        CHECK(guest.readMemory(65'534, two).has_value());
        CHECK(two == std::array { std::byte { 3 }, std::byte { 4 } });
        CHECK(guest.readMemory(~uint64_t { 0 }, two).error() == ReadError::OutsideMemory);
        // A page more is there behind the first stop.
        auto const past = guest.readMemory(65'535, two);
        CHECK(past.has_value() == (stops > 0));
        auto const one = std::array { std::byte { 9 } };
        auto const written = guest.writeMemory(65'536, one);
        CHECK(written.has_value() == (stops > 0));
        if (stops++ == 0)
        {
            CHECK(past.error() == ReadError::OutsideMemory);
            CHECK(written.error() == WriteError::OutsideMemory);
        }

        CHECK(isSame(guest.readWasm(WasmSpace::Global, 0), bits(stops == 1 ? 4 : 60, 4)));
        CHECK(isSame(guest.readWasm(WasmSpace::Global, 1), bits(5, 8)));
        CHECK_FALSE(guest.readWasm(WasmSpace::Global, 2).has_value());
        CHECK_FALSE(guest.readWasm(WasmSpace::Global, 3).has_value());
        CHECK(guest.writeWasm(WasmSpace::Global, 0, bits(60, 4)).has_value());
        CHECK(guest.writeWasm(WasmSpace::Global, 0, bits(60, 8)).error() == WriteError::WrongSize);
        CHECK(guest.writeWasm(WasmSpace::Global, 1, bits(6, 8)).error() == WriteError::NotWritable);
        CHECK(guest.writeWasm(WasmSpace::Global, 2, bits(6, 4)).error() == WriteError::NoSuchValue);
        CHECK(guest.writeWasm(WasmSpace::Global, 3, bits(6, 4)).error() == WriteError::NoSuchValue);
    });
    CHECK(stops == 2);
    CHECK(outcome == 69);

    auto const bare =
        debugged.load("b", R"((module (func (export "main") (param i32) (result i32) nop (local.get 0))))");
    static_cast<void>(debugged.breakAt(bare, 0, 0));
    static_cast<void>(lookAt(debugged, bare, [&](PausedGuest& paused) {
        auto stack = PausedGuestStack { paused, bare.module };
        auto byte = std::array<std::byte, OneByte> {};
        CHECK(stack.guest(0).readMemory(0, byte).error() == ReadError::NoMemory);
        CHECK(stack.guest(0).writeMemory(0, byte).error() == WriteError::NoMemory);
        CHECK_FALSE(stack.guest(0).functionAt(0).has_value());
    }));
}

TEST_CASE("PausedGuestStack.findsFunctions")
{
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const library = debugged.load("lib", R"((module (func (export "f") (result i32) (i32.const 2))))");
    debugged.imports.define("lib", "f", debugged.instantiate(library).function("f").value());
    debugged.defineHost({});
    auto const module =
        debugged.load("a", R"((module (import "host" "call" (func $host (param i32) (result i32)))
        (import "lib" "f" (func $f (result i32))) (table 5 funcref)
        (func $first (local i32) (local.set 0 (i32.const 1)))
        (func $main (export "main") (param i32) (result i32) nop (local.get 0))
        (elem (i32.const 0) func $host $f $first $main)))");
    static_cast<void>(debugged.breakAt(module, 1, 0));
    auto const map = isoline::debug::CodeMap::of(module.module).value();
    static_cast<void>(lookAt(debugged, module, [&](PausedGuest& paused) {
        auto stack = PausedGuestStack { paused, module.module };
        auto& guest = stack.guest(0);
        CHECK(guest.functionAt(2) == module.at(0, 0).offset - map.codeSectionOffset());
        CHECK(guest.functionAt(3) == module.at(1, 0).offset - map.codeSectionOffset());
        // The host's and another module's have no address here; a null and what is outside are none.
        for (auto const index:
             { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 4 }, uint64_t { 5 }, ~uint64_t { 0 } })
            CHECK_FALSE(guest.functionAt(index).has_value());
    }));

    // Of two tables nobody knows which one a pointer is for.
    auto const two = debugged.load("b", R"((module (table 1 funcref) (table 1 funcref)
        (func $main (export "main") (param i32) (result i32) nop (local.get 0))
        (elem (table 0) (i32.const 0) func $main)))");
    static_cast<void>(debugged.breakAt(two, 0, 0));
    static_cast<void>(lookAt(debugged, two, [&](PausedGuest& paused) {
        auto stack = PausedGuestStack { paused, two.module };
        CHECK_FALSE(stack.guest(0).functionAt(0).has_value());
    }));
}

TEST_CASE("PausedGuestStack.readsAndWritesEachFrameAsItsInstance")
{
    auto debugged = DebuggedGuest { api::bestDispatch() };
    // Each frame's memory, globals and table are its instance's, and its locals its own.
    auto const inner = debugged.load("inner", R"((module (memory 1) (data (i32.const 0) "\0b")
        (global (mut i32) (i32.const 1)) (table 2 funcref) (elem (i32.const 0) func $f)
        (func $f (export "f") (param i32) (result i32) nop (local.get 0))))");
    debugged.imports.define("inner", "f", debugged.instantiate(inner).function("f").value());
    debugged.defineHost({ 1 });
    auto const outer =
        debugged.load("outer", R"((module (import "host" "call" (func $host (param i32) (result i32)))
        (import "inner" "f" (func $f (param i32) (result i32)))
        (memory 1) (data (i32.const 0) "\16") (global $own (mut i32) (i32.const 2))
        (table 2 funcref) (elem (i32.const 1) func $main)
        (func $main (export "main") (param i32) (result i32)
            (i32.add (call $host (i32.const 5))
                (i32.add (local.get 0) (i32.add (global.get $own) (i32.load8_u (i32.const 0))))))))");
    static_cast<void>(debugged.breakAt(inner, 0, 0));
    auto const addressIn = [](NamedModule const& module) {
        return uint64_t { module.at(0, 0).offset }
               - isoline::debug::CodeMap::of(module.module).value().codeSectionOffset();
    };
    auto const outcome = lookAt(debugged, outer, [&](PausedGuest& paused) {
        auto ofInner = PausedGuestStack { paused, inner.module };
        auto ofOuter = PausedGuestStack { paused, outer.module };
        // f, the host, main, and nothing behind them.
        REQUIRE(ofInner.count() == 3);
        REQUIRE(ofOuter.count() == 3);
        CHECK(ofInner.locationOf(0) == inner.at(0, 0));
        CHECK_FALSE(ofInner.locationOf(1).has_value());
        CHECK_FALSE(ofInner.locationOf(2).has_value());
        CHECK_FALSE(ofOuter.locationOf(0).has_value());
        CHECK_FALSE(ofOuter.locationOf(1).has_value());
        CHECK(ofOuter.locationOf(2) == outer.at(0, 1));
        CHECK_FALSE(ofOuter.locationOf(3).has_value());

        // What a frame has: its first byte of memory, its global and its local.
        struct Has
        {
            std::byte byte {};
            uint32_t global = 0;
            uint32_t local = 0;
        };
        auto const check = [](IGuest& guest, Has const& has) {
            auto byte = std::array<std::byte, OneByte> {};
            CHECK(guest.readMemory(0, byte).has_value());
            CHECK(byte[0] == has.byte);
            CHECK(isSame(guest.readWasm(WasmSpace::Global, 0), bits(has.global, 4)));
            auto const globals = guest.wasmValues(WasmSpace::Global, 0, 1).values;
            REQUIRE(globals.size() == 1);
            CHECK(isSame(globals.front().bits, bits(has.global, 4)));
            CHECK(isSame(guest.readWasm(WasmSpace::Local, 0), bits(has.local, 4)));
        };
        auto const change = [](IGuest& guest, Has const& to) {
            CHECK(guest.writeMemory(0, std::array { to.byte }).has_value());
            CHECK(guest.writeWasm(WasmSpace::Global, 0, bits(to.global, 4)).has_value());
            CHECK(guest.writeWasm(WasmSpace::Local, 0, bits(to.local, 4)).has_value());
        };
        auto& newest = ofInner.guest(0);
        auto& oldest = ofOuter.guest(2);
        check(newest, { .byte = std::byte { 11 }, .global = 1, .local = 5 });
        check(oldest, { .byte = std::byte { 22 }, .global = 2, .local = 7 });
        change(oldest, { .byte = std::byte { 50 }, .global = 600, .local = 7'000 });
        check(newest, { .byte = std::byte { 11 }, .global = 1, .local = 5 });
        check(oldest, { .byte = std::byte { 50 }, .global = 600, .local = 7'000 });
        change(newest, { .byte = std::byte { 12 }, .global = 3, .local = 80'000 });
        check(oldest, { .byte = std::byte { 50 }, .global = 600, .local = 7'000 });

        CHECK(newest.functionAt(0) == addressIn(inner));
        CHECK_FALSE(newest.functionAt(1).has_value());
        CHECK(oldest.functionAt(1) == addressIn(outer));
        CHECK_FALSE(oldest.functionAt(0).has_value());
    });
    CHECK(outcome == 87'650);
}

TEST_CASE("PausedGuestStack.mayHaveNoFrame")
{
    // The only function made a tail call of one of the host that traps.
    auto debugged = DebuggedGuest { api::bestDispatch(), { .traps = isoline::debug::StopOnTrap::Yes } };
    debugged.imports.define(
        "host",
        "trap",
        api::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        api::makeHostFunction([](api::HostContext&,
                                 std::span<api::Value const>,
                                 std::span<api::Value>) noexcept -> std::expected<void, api::Abrupt> {
            return std::unexpected { api::Abrupt { api::Trap { api::TrapCode::Unreachable } } };
        }));
    auto const module =
        debugged.load("a", R"((module (import "host" "trap" (func $trap (param i32) (result i32)))
        (func (export "main") (param i32) (result i32) (return_call $trap (local.get 0)))))");
    auto stops = 0;
    debugged.intercept = [&](PausedGuest& paused) -> std::optional<Resume> {
        ++stops;
        auto const stack = PausedGuestStack { paused, module.module };
        CHECK(stack.count() == 0);
        CHECK_FALSE(stack.locationOf(0).has_value());
        CHECK_FALSE(stack.locationOf(~uint32_t { 0 }).has_value());
        return Resume {};
    };
    CHECK_FALSE(debugged.call(debugged.instantiate(module), "main", 7).has_value());
    CHECK(stops == 1);
}

TEST_CASE("PausedGuestStack.takesNoHandlesOfTheStore")
{
    // Each reading of the locals takes a handle for the object, and there are few.
    auto debugged = DebuggedGuest { api::bestDispatch(), {}, api::StoreLimits { .maxHostRoots = 4 } };
    auto const module = debugged.load("a", R"((module (type $box (struct (field i32)))
        (global $kept (mut anyref) (ref.null any))
        (func (export "main") (param i32) (result i32) (local anyref)
            (local.set 1 (struct.new $box (i32.const 3))) (global.set $kept (local.get 1))
            (local.get 1) nop drop (local.get 0))))");
    static_cast<void>(debugged.breakAt(module, 0, 6));
    static_cast<void>(lookAt(debugged, module, [&](PausedGuest& paused) {
        auto stack = PausedGuestStack { paused, module.module };
        for ([[maybe_unused]] auto const each: std::views::iota(0, 20))
        {
            auto& guest = stack.guest(0);
            CHECK(isSame(guest.readWasm(WasmSpace::Local, 0), bits(7, 4)));
            // The object, wherever it is, by its kind alone.
            for (auto const& [space, index]: { std::pair { WasmSpace::Local, 1U },
                                               std::pair { WasmSpace::Global, 0U },
                                               std::pair { WasmSpace::Operand, 0U } })
            {
                auto const [values, end] = guest.wasmValues(space, index, 10);
                CHECK(end == WasmValuesEnd::Complete);
                REQUIRE(values.size() == 1);
                CHECK(values.front().kind == WasmValueKind::Struct);
                CHECK(values.front().bits.size == 0);
            }
        }
        CHECK(paused.locals(0).has_value());
    }));
}

TEST_CASE("PausedGuestStack.isReadAfterACallOfTheGuestAndOnAnotherThread")
{
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const module = debugged.load("a", R"((module (global $calls (mut i32) (i32.const 0)) (memory 1)
        (func $call (param i32) (result i32)
            (global.set $calls (i32.add (global.get $calls) (local.get 0)))
            (memory.grow (i32.const 1)))
        (func (export "main") (param i32) (result i32) nop (local.get 0))))");
    static_cast<void>(debugged.breakAt(module, 1, 0));
    auto const outcome = lookAt(debugged, module, [&](PausedGuest& paused) {
        auto stack = PausedGuestStack { paused, module.module };
        auto& guest = stack.guest(0);
        auto byte = std::array<std::byte, OneByte> {};
        CHECK(guest.readMemory(65'536, byte).error() == ReadError::OutsideMemory);
        auto const function = paused.function(paused.frames()[0].instance, 0).value();
        auto results = std::array<api::Value, 1> {};
        CHECK(paused.call(function, std::array { api::Value { api::I32 { 3 } } }, results, { .steps = 1'000 })
                  .has_value());
        CHECK(isSame(guest.readWasm(WasmSpace::Global, 0), bits(3, 4)));
        CHECK(guest.readMemory(65'536, byte).has_value());

        // The thread that runs the guest waits for a client on another one.
        auto seen = std::optional<WasmBits> {};
        auto written = false;
        auto client = std::thread { [&] {
            auto own = PausedGuestStack { paused, module.module };
            seen = own.guest(0).readWasm(WasmSpace::Local, 0);
            written = stack.guest(0).writeWasm(WasmSpace::Local, 0, bits(41, 4)).has_value();
        } };
        client.join();
        CHECK(isSame(seen, bits(7, 4)));
        CHECK(written);
    });
    CHECK(outcome == 41);
}

TEST_CASE("PausedGuestStack.tellsWhyTheMachinesValuesEnd")
{
    auto text = std::string { "(module " };
    for ([[maybe_unused]] auto const index: std::views::iota(0U, MostWasmValues + 5))
        text += "(global i32 (i32.const 1))";
    text +=
        "(func $trap (param i32) (result i32) (i32.div_u (i32.const 1) (local.get 0)))"
        "(func (export \"main\") (param i32) (result i32) (i32.const 9) (call $trap (i32.const 0)) i32.add))";
    auto debugged = DebuggedGuest { api::bestDispatch(), { .traps = isoline::debug::StopOnTrap::Yes } };
    auto const module = debugged.load("a", text);
    auto stops = 0;
    debugged.intercept = [&](PausedGuest& paused) -> std::optional<Resume> {
        ++stops;
        auto stack = PausedGuestStack { paused, module.module };
        // How many it has from one on, and why they end.
        auto const check = [&](uint32_t frame,
                               WasmSpace space,
                               uint32_t first,
                               uint32_t count,
                               std::size_t given,
                               WasmValuesEnd end) {
            CAPTURE(frame, static_cast<int>(space), first, count);
            auto const values = stack.guest(frame).wasmValues(space, first, count);
            CHECK(values.values.size() == given);
            CHECK(values.end == end);
        };
        constexpr auto Last = std::numeric_limits<uint32_t>::max();
        // The instruction that trapped may have used its operands.
        check(0, WasmSpace::Operand, 0, 10, 0, WasmValuesEnd::NotReadable);
        check(1, WasmSpace::Operand, 0, 10, 1, WasmValuesEnd::Complete);
        check(1, WasmSpace::Operand, 1, 10, 0, WasmValuesEnd::Complete);
        check(1, WasmSpace::Operand, 0, 0, 0, WasmValuesEnd::More);
        check(0, WasmSpace::Local, 0, Last, 1, WasmValuesEnd::Complete);
        check(0, WasmSpace::Local, Last, Last, 0, WasmValuesEnd::Complete);
        check(0, WasmSpace::Global, 0, Last, MostWasmValues, WasmValuesEnd::More);
        check(0, WasmSpace::Global, 5, Last, MostWasmValues, WasmValuesEnd::Complete);
        check(0, WasmSpace::Global, 0, 3, 3, WasmValuesEnd::More);
        check(0, WasmSpace::Global, Last, Last, 0, WasmValuesEnd::Complete);
        return Resume {};
    };
    CHECK_FALSE(debugged.call(debugged.instantiate(module), "main", 7).has_value());
    CHECK(stops == 1);
}

TEST_CASE("PausedGuestStack.saysThatTheMachinesValuesCannotBeRead")
{
    // The store has no handle left for the object of the second global.
    auto debugged = DebuggedGuest { api::bestDispatch(), {}, api::StoreLimits { .maxHostRoots = 1 } };
    auto const module = debugged.load("a", R"((module (type $box (struct (field i32)))
        (global i32 (i32.const 5)) (global $kept (mut anyref) (ref.null any))
        (func (export "main") (param i32) (result i32)
            (global.set $kept (struct.new $box (i32.const 3))) nop (local.get 0))))");
    static_cast<void>(debugged.breakAt(module, 0, 3));
    static_cast<void>(lookAt(debugged, module, [&](PausedGuest& paused) {
        auto stack = PausedGuestStack { paused, module.module };
        auto const read = [&stack] {
            return stack.guest(0).wasmValues(WasmSpace::Global, 0, 10);
        };
        CHECK(read().end == WasmValuesEnd::Complete);
        auto const held = paused.global(paused.frames().front().instance, 1);
        REQUIRE(held.has_value());
        auto const values = read();
        CHECK(values.values.size() == 1);
        CHECK(values.end == WasmValuesEnd::NotReadable);
    }));
}
