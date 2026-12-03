// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>

#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/testing/FakeAuxiliaryVector.hpp>

using namespace isoline::platform;

namespace
{

/// An auxiliary vector with @p hardwareCapabilities2 as its AT_HWCAP2.
[[nodiscard]] testing::FakeAuxiliaryVector withCapabilities2(uint64_t hardwareCapabilities2) noexcept
{
    auto vector = testing::FakeAuxiliaryVector {};
    vector.capabilities2 = hardwareCapabilities2;
    return vector;
}

} // namespace

TEST_CASE("HardwareCapabilities.rowsPerPlatform")
{
    // Linux arm64 reads HWCAP2_BTI, and only that bit, from its auxiliary vector.
    CHECK(AuxiliaryVectorCapabilities { withCapabilities2(LinuxArm64HardwareCapability2Bti) }
              .branchTargetIdentification()
          == CapabilityState::Supported);
    CHECK(AuxiliaryVectorCapabilities { withCapabilities2(~LinuxArm64HardwareCapability2Bti) }
              .branchTargetIdentification()
          == CapabilityState::Unsupported);
    CHECK(AuxiliaryVectorCapabilities { withCapabilities2(0) }.branchTargetIdentification()
          == CapabilityState::Unsupported);
    // Every other row has none.
    CHECK(NoHardwareCapabilities {}.branchTargetIdentification() == CapabilityState::Unsupported);
    // This build's: a platform without a branch-target row never reports the capability.
    auto const system = makeSystemHardwareCapabilities();
    REQUIRE(system != nullptr);
    if (ThisPlatform.branchTargets == BranchTargetProtectionKind::None)
        CHECK(system->branchTargetIdentification() == CapabilityState::Unsupported);
}
