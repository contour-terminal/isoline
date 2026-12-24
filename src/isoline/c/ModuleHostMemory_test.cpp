// SPDX-License-Identifier: Apache-2.0
//
// What validating a module holds of the host's memory, counted by the replaced operator new (tests/memory/
// AllocationCounter.cpp, whose replacement is the whole program's, hence this binary of its own).
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

#include "AllocationCounter.hpp"
#include <isoline/c/isoline.h>

using isoline::testing::allocationCounts;

namespace
{

/// (module (type (func (param i32))) (import "env" "f" (func (type 0))) (import "env" "m" (memory 1))
///         (export "mem" (memory 0)))
constexpr auto ModuleBytes = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05, 0x01, 0x60, 0x01, 0x7f, 0x00,
    0x02, 0x12, 0x02, 0x03, 0x65, 0x6e, 0x76, 0x01, 0x66, 0x00, 0x00, 0x03, 0x65, 0x6e, 0x76,
    0x01, 0x6d, 0x02, 0x00, 0x01, 0x07, 0x07, 0x01, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00,
});

} // namespace

TEST_CASE("Module.validateDoesNotRetain", "[c-api][host-memory]")
{
    auto* const engine = wasm_engine_new();
    REQUIRE(engine != nullptr);
    // Once first, so that what a load sets up once per process is set up before the count.
    isoline_error_delete(isoline_module_validate(engine, ModuleBytes.data(), ModuleBytes.size()));

    auto const before = allocationCounts().liveBytes;
    auto* const valid = isoline_module_validate(engine, ModuleBytes.data(), ModuleBytes.size());
    auto const afterValid = allocationCounts().liveBytes;
    auto* const invalid = isoline_module_validate(engine, ModuleBytes.data(), 20);
    auto const code = isoline_error_code(invalid);
    isoline_error_delete(invalid);
    auto const afterInvalid = allocationCounts().liveBytes;
    CHECK(valid == nullptr);
    CHECK(afterValid == before);
    CHECK(code == ISOLINE_ERROR_DECODE);
    CHECK(afterInvalid == before);
    wasm_engine_delete(engine);
}
