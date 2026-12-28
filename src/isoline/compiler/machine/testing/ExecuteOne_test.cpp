// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/ExecuteOne.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::testing::executeOne;
using isoline::compiler::machine::testing::ExecuteOneError;
using isoline::compiler::machine::testing::MachineState;

namespace
{

/// One instruction per target that copies the first vector register into the fourth: arm64's
/// `mov v3.16b, v0.16b` (orr v3.16b, v0.16b, v0.16b), x86-64's `movdqa xmm3, xmm0`.
struct VectorCopy
{
    Architecture architecture;          ///< The target.
    std::array<uint8_t, 4> instruction; ///< Its bytes.
};

constexpr auto VectorCopies = std::to_array<VectorCopy>({
    { .architecture = Architecture::Arm64, .instruction = { 0x03, 0x1C, 0xA0, 0x4E } },
    { .architecture = Architecture::X64, .instruction = { 0x66, 0x0F, 0x6F, 0xD8 } },
});

} // namespace

TEST_CASE("ExecuteOne.vectorRoundTrip")
{
    // The harness loads four 128-bit vector registers from a MachineState and stores them back: each of its
    // halves goes in and comes out, and an instruction's write to one of them is what comes out of it. Run
    // where the host runs the target; another architecture's case is skipped.
    auto ran = 0;
    for (auto const& [architecture, instruction]: VectorCopies)
    {
        auto input = MachineState {};
        input.registers = { 1, 2, 3, 4 };
        input.vectors = { { { 0x0011'2233'4455'6677, 0x8899'AABB'CCDD'EEFF },
                            { 0x0123'4567'89AB'CDEF, 0xFEDC'BA98'7654'3210 },
                            { 0x1111'2222'3333'4444, 0x5555'6666'7777'8888 },
                            { 0x9999'AAAA'BBBB'CCCC, 0xDDDD'EEEE'FFFF'0000 } } };
        auto const output = executeOne(architecture, instruction, input);
        if (!output && output.error() == ExecuteOneError::AnotherArchitecture)
            continue;
        REQUIRE(output.has_value());
        ++ran;
        CHECK(output->registers == input.registers);
        CHECK(output->vectors[0] == input.vectors[0]);
        CHECK(output->vectors[1] == input.vectors[1]);
        CHECK(output->vectors[2] == input.vectors[2]);
        CHECK(output->vectors[3] == input.vectors[0]);
    }
    if (ran == 0)
        SKIP("the host runs neither arm64 nor x86-64 code");
}
