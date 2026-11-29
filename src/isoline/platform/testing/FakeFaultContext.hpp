// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <isoline/platform/FaultContext.hpp>

namespace isoline::platform::testing
{

/// A fault as a test describes it: every field the classification reads, set directly, and the redirect it
/// asked for recorded. What the handler's decisions are tested with, without a signal or a native context.
class FakeFaultContext final: public IFaultContext
{
  public:
    /// The general registers a fake holds: as many as arm64 has (x0 … x30, and sp), more than x86-64's 16.
    static constexpr auto GeneralRegisters = std::size_t { 32 };

    FaultKind faultKind = FaultKind::AccessViolation;          ///< What kind() reports.
    FaultOrigin faultOrigin = FaultOrigin::Kernel;             ///< What origin() reports.
    std::uintptr_t instructionPointer = 0;                     ///< What programCounter() reports.
    std::uintptr_t accessedAddress = 0;                        ///< What faultAddress() reports.
    std::array<std::uintptr_t, GeneralRegisters> registers {}; ///< What generalRegister() reports, by number.
    std::optional<std::uintptr_t> redirectedTo {};             ///< Where redirect() was last asked to resume.

    [[nodiscard]] FaultKind kind() const noexcept override { return faultKind; }
    [[nodiscard]] FaultOrigin origin() const noexcept override { return faultOrigin; }
    [[nodiscard]] std::uintptr_t programCounter() const noexcept override { return instructionPointer; }
    [[nodiscard]] std::uintptr_t faultAddress() const noexcept override { return accessedAddress; }

    [[nodiscard]] std::uintptr_t generalRegister(uint8_t number) const noexcept override
    {
        return number < registers.size() ? registers[number] : 0;
    }

    void redirect(std::uintptr_t programCounter) noexcept override { redirectedTo = programCounter; }
};

} // namespace isoline::platform::testing
