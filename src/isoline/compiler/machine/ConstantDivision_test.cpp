// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <ranges>
#include <vector>

#include <isoline/compiler/machine/ConstantDivision.hpp>

using isoline::compiler::machine::quotientOf;
using isoline::compiler::machine::remainderOf;
using isoline::compiler::machine::unsignedDivision32;
using isoline::compiler::machine::UnsignedDivision32;
using isoline::compiler::machine::UnsignedDivisionKind;

namespace
{

/// One divisor and the plan it must get.
struct PlanRow
{
    uint32_t divisor;                          ///< The divisor.
    std::optional<UnsignedDivision32> plan {}; ///< Its plan; none for zero.
};

/// One row per plan kind and edge: zero keeps its divide; powers of two shift; the smallest exact 32-bit
/// multiplier (Cranelift's for 139'968, and one at p = 32); a 33-bit multiplier; the largest shifts.
constexpr auto Plans = std::to_array<PlanRow>({
    { 0 },
    { 1, UnsignedDivision32 { .kind = UnsignedDivisionKind::Shift, .divisor = 1, .shift = 0 } },
    { 8, UnsignedDivision32 { .kind = UnsignedDivisionKind::Shift, .divisor = 8, .shift = 3 } },
    { 0x8000'0000,
      UnsignedDivision32 { .kind = UnsignedDivisionKind::Shift, .divisor = 0x8000'0000, .shift = 31 } },
    { 139'968,
      UnsignedDivision32 { .kind = UnsignedDivisionKind::Multiply,
                           .divisor = 139'968,
                           .multiplier = 502'748'801,
                           .shift = 46 } },
    { 641,
      UnsignedDivision32 {
          .kind = UnsignedDivisionKind::Multiply, .divisor = 641, .multiplier = 6'700'417, .shift = 32 } },
    { 10,
      UnsignedDivision32 {
          .kind = UnsignedDivisionKind::Multiply, .divisor = 10, .multiplier = 3'435'973'837, .shift = 35 } },
    { 7,
      UnsignedDivision32 {
          .kind = UnsignedDivisionKind::MultiplyAdd, .divisor = 7, .multiplier = 613'566'757, .shift = 3 } },
    { 0xffff'ffff,
      UnsignedDivision32 { .kind = UnsignedDivisionKind::Multiply,
                           .divisor = 0xffff'ffff,
                           .multiplier = 0x8000'0001,
                           .shift = 63 } },
});

static_assert(quotientOf(*unsignedDivision32(139'968), 0xffff'ffff) == 0xffff'ffffU / 139'968);
static_assert(remainderOf(*unsignedDivision32(7), 0xffff'ffff) == 0xffff'ffffU % 7);

/// The dividends where a quotient by @p divisor changes, and the edges of 32 bits.
[[nodiscard]] std::vector<uint32_t> dividendsOf(uint32_t divisor)
{
    auto dividends = std::vector<uint32_t> { 0, 1, 0x7fff'ffff, 0x8000'0000, 0xffff'fffe, 0xffff'ffff };
    auto const largest = uint64_t { 0xffff'ffff } / divisor;
    for (auto const multiple: { uint64_t { 1 }, uint64_t { 2 }, largest / 2, largest - 1, largest })
    {
        auto const product = multiple * divisor;
        for (auto const delta: { uint64_t { 0 }, uint64_t { 1 } })
            if (product >= delta && product - delta <= 0xffff'ffff)
                dividends.push_back(static_cast<uint32_t>(product - delta));
    }
    return dividends;
}

} // namespace

TEST_CASE("ConstantDivision.plansAreTheSmallestExactOnes")
{
    for (auto const& row: Plans)
    {
        CAPTURE(row.divisor);
        CHECK(unsignedDivision32(row.divisor) == row.plan);
    }
}

TEST_CASE("ConstantDivision.everyPlanIsExact")
{
    // Every divisor up to 2^12, every 2^k − 1, 2^k + 1 and 2^k, and a sweep through the large ones, against
    // the divide, at the dividends where their quotients change.
    auto divisors = std::vector<uint32_t> {};
    for (auto const divisor: std::views::iota(uint32_t { 1 }, uint32_t { 4'097 }))
        divisors.push_back(divisor);
    for (auto const power: std::views::iota(uint32_t { 2 }, uint32_t { 32 }))
        for (auto const divisor:
             { (uint32_t { 1 } << power) - 1, uint32_t { 1 } << power, (uint32_t { 1 } << power) + 1 })
            divisors.push_back(divisor);
    for (auto const step: std::views::iota(uint32_t { 1 }, uint32_t { 4'096 }))
        divisors.push_back(step * 1'048'573U);
    divisors.push_back(0xffff'ffff);
    auto mismatches = 0;
    for (auto const divisor: divisors)
    {
        auto const plan = unsignedDivision32(divisor);
        REQUIRE(plan.has_value());
        for (auto const dividend: dividendsOf(divisor))
            if (quotientOf(*plan, dividend) != dividend / divisor
                || remainderOf(*plan, dividend) != dividend % divisor)
            {
                UNSCOPED_INFO("divisor " << divisor << ", dividend " << dividend);
                ++mismatches;
            }
    }
    CHECK(mismatches == 0);
}
