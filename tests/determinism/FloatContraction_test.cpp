// SPDX-License-Identifier: Apache-2.0
// The floating-point contraction row (cmake/IsolinePedantic.cmake) takes effect: a * b + c compiled with
// Isoline's compile options rounds twice, where the same expression compiled with contraction allowed rounds
// once on a host with a fused multiply-add. Without the row, the compiler's own floats (spill weights,
// constant folding) could differ between an x86-64-built and an arm64-built compiler, and the cross-host
// goldens with them.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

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

/// Whether the control must fuse here (tests/determinism/CMakeLists.txt), or is measured.
enum class ContractionControl : uint8_t
{
    Measured, ///< The control may round once or twice; twice skips.
    MustFuse, ///< Contraction is allowed on arm64: the control rounds once.
};

/// This build's ContractionControl.
constexpr auto ThisBuildsControl =
    ISOLINE_CONTRACTION_MUST_FUSE ? ContractionControl::MustFuse : ContractionControl::Measured;

} // namespace

TEST_CASE("CrossHost.floatContractionIsOff")
{
    CHECK(isoline::testing::multiplyAddUnderThePolicy(Multiplicand, Multiplier, Addend) == TwoRoundings);
    // The control, where contraction is allowed: fused (GCC and Clang where the target has the instruction)
    // the expression rounds once, so the policy's TU agreeing with two roundings is the policy's doing.
    // Where CMake allows contraction on arm64, whose base instruction set fuses, the control must round once
    // (ISOLINE_CONTRACTION_MUST_FUSE); elsewhere whether this host's compiler fuses is measured by the
    // control itself, not named by its macros: MSVC's control is compiled under the policy (CMakeLists.txt),
    // and an x86-64 target without FMA never fuses.
    auto const contracted = isoline::testing::multiplyAddContracted(Multiplicand, Multiplier, Addend);
    if constexpr (ThisBuildsControl == ContractionControl::MustFuse)
        REQUIRE(contracted == OneRounding);
    REQUIRE((contracted == TwoRoundings || contracted == OneRounding));
    if (contracted == TwoRoundings)
        SKIP("this host's compiler did not fuse the control's multiply and add: the control cannot show the "
             "policy matters");
}
