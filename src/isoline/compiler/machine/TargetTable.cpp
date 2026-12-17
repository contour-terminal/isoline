// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/TargetTable.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Target.hpp>

namespace isoline::compiler::machine
{

namespace
{
    constexpr auto TargetTable = std::to_array<TargetRow>({
        { .architecture = Architecture::X64,
          .engine = EngineOffer::Offered,
          .guardPages = GuardPageOffer::Offered,
          .frameRule = x86_64::X64FrameRule,
          .registerRoles = x86_64::X64RegisterRoles,
          .loopRegisterMargin = x86_64::LoopRegisterMargin,
          .tailEntries = TailEntries::EveryFunction,
          .create = [](TargetDescription const& description) -> TargetOutcome {
              return x86_64::X64Target::create(description).transform([](x86_64::X64Target target) {
                  return std::unique_ptr<ITarget const> { std::make_unique<x86_64::X64Target>(
                      std::move(target)) };
              });
          } },
        { .architecture = Architecture::Arm64,
          .engine = EngineOffer::Offered,
          .guardPages = GuardPageOffer::Offered,
          .frameRule = arm64::FrameRuleRow,
          .registerRoles = arm64::Arm64RegisterRoles,
          .loopRegisterMargin = arm64::LoopRegisterMargin,
          .tailEntries = TailEntries::EveryFunction,
          .create = [](TargetDescription const& description) -> TargetOutcome {
              return arm64::Arm64Target::create(description).transform([](arm64::Arm64Target target) {
                  return std::unique_ptr<ITarget const> { std::make_unique<arm64::Arm64Target>(
                      std::move(target)) };
              });
          } },
    });

    static_assert(std::ranges::all_of(std::views::iota(std::size_t { 1 }, TargetTable.size()),
                                      [](std::size_t index) {
                                          return TargetTable[index - 1].architecture
                                                 < TargetTable[index].architecture;
                                      }),
                  "TargetTable holds at most one row per Architecture, in enumerator order");
} // namespace

uint32_t loopRegisterBudgetOf(ITarget const& target, TargetRow const& row) noexcept
{
    auto const registers = static_cast<uint32_t>(target.allocatable(RegisterClass::General).size());
    return registers > row.loopRegisterMargin ? registers - row.loopRegisterMargin : 0;
}

std::span<TargetRow const> targetRows() noexcept
{
    return TargetTable;
}

TargetRow const* targetRowOf(std::span<TargetRow const> rows,
                             std::optional<Architecture> architecture) noexcept
{
    if (!architecture)
        return nullptr;
    auto const row = std::ranges::find(rows, *architecture, &TargetRow::architecture);
    return row == rows.end() ? nullptr : &*row;
}

TargetRow const* targetRowOf(std::optional<Architecture> architecture) noexcept
{
    return targetRowOf(TargetTable, architecture);
}

TargetRow const* offeredTargetRowOf(std::span<TargetRow const> rows,
                                    std::optional<Architecture> architecture) noexcept
{
    auto const* const row = targetRowOf(rows, architecture);
    return row != nullptr && row->engine == EngineOffer::Offered ? row : nullptr;
}

TargetRow const* offeredTargetRowOf(std::optional<Architecture> architecture) noexcept
{
    return offeredTargetRowOf(TargetTable, architecture);
}

bool offersGuardPages(std::span<TargetRow const> rows, std::optional<Architecture> architecture) noexcept
{
    auto const* const row = targetRowOf(rows, architecture);
    return row != nullptr && row->guardPages == GuardPageOffer::Offered;
}

bool offersGuardPages(std::optional<Architecture> architecture) noexcept
{
    return offersGuardPages(TargetTable, architecture);
}

TargetRow const& targetRowFor(Architecture architecture) noexcept
{
    // Every Architecture has a row (TargetTable.oneRowPerArchitecture constructs each).
    auto const* const row = targetRowOf(architecture);
    Require(row != nullptr);
    return *row;
}

TargetOutcome createTarget(TargetDescription const& description)
{
    return targetRowFor(description.architecture).create(description);
}

} // namespace isoline::compiler::machine
