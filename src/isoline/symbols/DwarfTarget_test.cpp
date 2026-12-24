// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>

#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/DwarfTarget.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>

using namespace isoline;
using isoline::symbols::WasmSpace;
using isoline::symbols::detail::DwarfTarget;
using isoline::symbols::testing::FakeGuest;

TEST_CASE("DwarfTarget.readsTheGuestsMemory")
{
    auto guest = FakeGuest { 16 };
    guest.put(12, 0x0403'0201, 4);
    auto target = DwarfTarget { guest };
    auto bytes = std::array<std::byte, 4> {};
    REQUIRE(target.readMemory(12, bytes).has_value());
    CHECK(bytes == std::array { std::byte { 1 }, std::byte { 2 }, std::byte { 3 }, std::byte { 4 } });
    CHECK(target.readMemory(13, bytes) == std::unexpected { dwarf::ReadError::OutsideMemory });
    CHECK(target.readMemory(std::numeric_limits<uint64_t>::max(), bytes)
          == std::unexpected { dwarf::ReadError::OutsideMemory });

    auto without = FakeGuest { 0 };
    CHECK(DwarfTarget { without }.readMemory(0, bytes) == std::unexpected { dwarf::ReadError::NoMemory });
}

TEST_CASE("DwarfTarget.readsEachSpaceOfTheGuest")
{
    auto guest = FakeGuest {};
    guest.setLocal(1, 0x1234, 4);
    guest.wasm[{ WasmSpace::Global, 1 }] = { .bytes = { std::byte { 7 } }, .size = 8 };
    guest.wasm[{ WasmSpace::Operand, 1 }] = { .bytes = { std::byte { 9 } }, .size = 16 };
    auto target = DwarfTarget { guest };

    auto const local = target.readWasm(dwarf::WasmSpace::Local, 1);
    REQUIRE(local.has_value());
    CHECK(local->size == 4);
    CHECK(local->bytes[0] == std::byte { 0x34 });
    CHECK(local->bytes[1] == std::byte { 0x12 });
    auto const global = target.readWasm(dwarf::WasmSpace::Global, 1);
    REQUIRE(global.has_value());
    CHECK(global->size == 8);
    CHECK(global->bytes[0] == std::byte { 7 });
    auto const operand = target.readWasm(dwarf::WasmSpace::Operand, 1);
    REQUIRE(operand.has_value());
    CHECK(operand->size == 16);
    CHECK(operand->bytes[0] == std::byte { 9 });

    CHECK_FALSE(target.readWasm(dwarf::WasmSpace::Local, 0).has_value());
    // What only a machine's program has.
    CHECK_FALSE(target.readRegister(0).has_value());
    CHECK_FALSE(target.callFrameAddress().has_value());
}
