// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <ranges>
#include <string>
#include <utility>

#include <isoline/execution/testing/ShadowStacks.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>

using isoline::execution::testing::ShadowStackBuild;
using isoline::execution::testing::ShadowStackCase;
using isoline::execution::testing::shadowStackDecisionOf;
using isoline::platform::CapabilityState;
using isoline::platform::ShadowStackEnforcement;
using isoline::platform::ShadowStackRequirement;
using isoline::platform::ShadowStackRequirementTable;

namespace
{

/// A runner that meets exactly the requirements it is given, and a process of the enforcement it is given.
class FakeShadowStackStatus final: public isoline::platform::IShadowStackStatus
{
  public:
    FakeShadowStackStatus(std::array<CapabilityState, ShadowStackRequirementTable.size()> supported,
                          ShadowStackEnforcement enforcement) noexcept:
        _supported { supported }, _enforcement { enforcement }
    {
    }

    [[nodiscard]] CapabilityState supports(ShadowStackRequirement requirement) const noexcept override
    {
        return _supported[std::to_underlying(requirement)];
    }

    [[nodiscard]] ShadowStackEnforcement enforcement() const noexcept override { return _enforcement; }

  private:
    std::array<CapabilityState, ShadowStackRequirementTable.size()> _supported;
    ShadowStackEnforcement _enforcement;
};

/// Every requirement met.
constexpr auto AllMet =
    std::array { CapabilityState::Supported, CapabilityState::Supported, CapabilityState::Supported };

/// Every requirement met but @p missing.
[[nodiscard]] constexpr std::array<CapabilityState, ShadowStackRequirementTable.size()> allBut(
    ShadowStackRequirement missing) noexcept
{
    auto supported = AllMet;
    supported[std::to_underlying(missing)] = CapabilityState::Unsupported;
    return supported;
}

} // namespace

TEST_CASE("ShadowStackStatus.probeRows")
{
    // Each requirement missing alone makes the runner unable to enforce, naming it; all met, it can.
    for (auto const& row: ShadowStackRequirementTable)
    {
        CAPTURE(std::to_underlying(row.requirement));
        auto const status = FakeShadowStackStatus { allBut(row.requirement), ShadowStackEnforcement::Off };
        auto const enforceable = isoline::platform::enforceability(status);
        REQUIRE_FALSE(enforceable.has_value());
        CHECK(enforceable.error() == row.requirement);
        CHECK(isoline::platform::describeMissing(row.requirement) == row.missing);
        CHECK_FALSE(row.missing.empty());
    }
    CHECK(isoline::platform::enforceability(FakeShadowStackStatus { AllMet, ShadowStackEnforcement::Off })
              .has_value());
    // Several missing: the first in the table's order is named, the processor before the kernel.
    auto none = AllMet;
    none.fill(CapabilityState::Unsupported);
    auto const nothing =
        isoline::platform::enforceability(FakeShadowStackStatus { none, ShadowStackEnforcement::Off });
    REQUIRE_FALSE(nothing.has_value());
    CHECK(nothing.error() == ShadowStackRequirement::Processor);
    // A platform without a probe meets none.
    auto const unprobed = isoline::platform::enforceability(isoline::platform::NoShadowStackStatus {});
    REQUIRE_FALSE(unprobed.has_value());
    CHECK(unprobed.error() == ShadowStackRequirement::Processor);
    CHECK(isoline::platform::NoShadowStackStatus {}.enforcement() == ShadowStackEnforcement::Off);
}

TEST_CASE("ShadowStackStatus.caseDecisionRows")
{
    // A [shadow-stack] case runs where the process is enforced; fails where the runner could enforce and the
    // build asks for it, but the process is not; and skips, with the missing requirement's text or the
    // build's, everywhere else.
    struct Row
    {
        std::array<CapabilityState, ShadowStackRequirementTable.size()> supported;
        ShadowStackEnforcement enforcement;
        ShadowStackBuild build;
        ShadowStackCase action;
    };
    auto const rows = std::to_array<Row>({
        { AllMet, ShadowStackEnforcement::Enforced, ShadowStackBuild::Requested, ShadowStackCase::Runs },
        { AllMet, ShadowStackEnforcement::Enforced, ShadowStackBuild::Unrequested, ShadowStackCase::Runs },
        { AllMet, ShadowStackEnforcement::Off, ShadowStackBuild::Requested, ShadowStackCase::Fails },
        { AllMet, ShadowStackEnforcement::Off, ShadowStackBuild::Unrequested, ShadowStackCase::Skips },
        { allBut(ShadowStackRequirement::Kernel),
          ShadowStackEnforcement::Off,
          ShadowStackBuild::Requested,
          ShadowStackCase::Skips },
    });
    for (auto const [index, row]: core::views::enumerate(rows))
    {
        CAPTURE(index);
        auto const decision =
            shadowStackDecisionOf(FakeShadowStackStatus { row.supported, row.enforcement }, row.build);
        CHECK(decision.action == row.action);
        CHECK(decision.reason.empty() == (row.action == ShadowStackCase::Runs));
    }
    auto const lacking = shadowStackDecisionOf(
        FakeShadowStackStatus { allBut(ShadowStackRequirement::Library), ShadowStackEnforcement::Off },
        ShadowStackBuild::Requested);
    CHECK(lacking.reason
          == "shadow stacks not enforceable on this runner: "
                 + std::string { isoline::platform::describeMissing(ShadowStackRequirement::Library) });
}

TEST_CASE("ShadowStackStatus.systemAnswersConsistently")
{
    // This system's status: a process on a shadow stack runs on a runner that can enforce one.
    auto const status = isoline::platform::makeSystemShadowStackStatus();
    REQUIRE(status != nullptr);
    if (status->enforcement() == ShadowStackEnforcement::Enforced)
        CHECK(isoline::platform::enforceability(*status).has_value());
    else
        SUCCEED("this process runs without a shadow stack");
}
