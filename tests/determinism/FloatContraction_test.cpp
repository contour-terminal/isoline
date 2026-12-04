// SPDX-License-Identifier: Apache-2.0
// The floating-point contraction row (cmake/IsolinePedantic.cmake) takes effect: a * b + c compiled with
// Isoline's compile options rounds twice, where the same expression compiled with contraction allowed rounds
// once on a host with a fused multiply-add. Without the row, the compiler's own floats (spill weights,
// constant folding) could differ between an x86-64-built and an arm64-built compiler, and the cross-host
// goldens with them.

#include <catch2/catch_test_macros.hpp>

#include "FloatContraction.hpp"

namespace
{

/// (1 + 2^-30) * (1 - 2^-30) - 1: the product is 1 - 2^-60, which rounds to 1, so two roundings give 0 and
/// one gives -2^-60.
constexpr auto Epsilon = 0x1p-30;
constexpr auto Multiplicand = 1.0 + Epsilon;
constexpr auto Multiplier = 1.0 - Epsilon;
constexpr auto Addend = -1.0;
constexpr auto TwoRoundings = 0.0;
constexpr auto OneRounding = -0x1p-60;

} // namespace

TEST_CASE("CrossHost.floatContractionIsOff")
{
    CHECK(isoline::testing::multiplyAddUnderThePolicy(Multiplicand, Multiplier, Addend) == TwoRoundings);
    // The control, where contraction is allowed: fused (GCC and Clang where the target has the instruction)
    // the expression rounds once, so the policy's TU agreeing with two roundings is the policy's doing.
    // Whether this host's compiler fuses is measured by the control itself, not named by its macros: MSVC's
    // control is compiled under the policy (CMakeLists.txt), and a target without the instruction never
    // fuses.
    auto const contracted = isoline::testing::multiplyAddContracted(Multiplicand, Multiplier, Addend);
    REQUIRE((contracted == TwoRoundings || contracted == OneRounding));
    if (contracted == TwoRoundings)
        SKIP("this host's compiler did not fuse the control's multiply and add: the control cannot show the "
             "policy matters");
}
