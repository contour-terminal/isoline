// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>

#include <isoline/platform/VirtualMemory.hpp>

namespace isoline::platform
{

/// Whether the process checks the targets of indirect calls (Windows Control Flow Guard).
enum class ControlFlowGuardEnforcement : uint8_t
{
    Off, ///< Any address may be called indirectly.
    On,  ///< Only valid call targets may be: generated code marks its own (markCallTargets()).
};

/// The last ControlFlowGuardEnforcement enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastControlFlowGuardEnforcement = ControlFlowGuardEnforcement::On;

/// The process's control-flow guard of indirect calls: whether it is enforced, and marking the call targets
/// of generated code valid (GetProcessMitigationPolicy, SetProcessValidCallTargets on Windows). Reached only
/// through this interface, so that a test can enforce it, refuse a marking, or record one.
class IControlFlowGuard
{
  public:
    virtual ~IControlFlowGuard() = default;

    /// Whether the process enforces it, probed once.
    /// @return Its enforcement.
    [[nodiscard]] virtual ControlFlowGuardEnforcement enforcement() const noexcept = 0;

    /// Marks @p offsets of @p code valid indirect-call targets, and no other address of it.
    /// @param code The executable pages, sealed with Protection::ReadExecuteMarkedCallTargets.
    /// @param offsets The call targets, in bytes from @p code's base, each a multiple of 16.
    /// @return Nothing; or the system's error code.
    [[nodiscard]] virtual std::expected<void, int> markCallTargets(
        Region code, std::span<uint32_t const> offsets) noexcept = 0;
};

/// A platform without a control-flow guard (ControlFlowGuardKind::None, and every row until Windows' own,
/// P7 Task 4): enforcement Off, and marking succeeds without effect.
class NoControlFlowGuard final: public IControlFlowGuard
{
  public:
    /// @copydoc IControlFlowGuard::enforcement
    [[nodiscard]] ControlFlowGuardEnforcement enforcement() const noexcept override
    {
        return ControlFlowGuardEnforcement::Off;
    }

    /// @copydoc IControlFlowGuard::markCallTargets
    [[nodiscard]] std::expected<void, int> markCallTargets(
        Region /*code*/, std::span<uint32_t const> /*offsets*/) noexcept override
    {
        return {};
    }
};

/// The process's control-flow guard, by this build's platform row (the CMake-selected
/// ControlFlowGuard{None}.cpp; Windows' row is P7 Task 4's).
/// @return It, probed now.
[[nodiscard]] std::unique_ptr<IControlFlowGuard> makeSystemControlFlowGuard();

} // namespace isoline::platform
