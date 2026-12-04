// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include <isoline/interpreter/DispatchKind.hpp>

namespace isoline::interpreter
{

/// A dispatch and how command lines and test names spell it (DispatchNames).
struct DispatchName
{
    Dispatch dispatch;     ///< The dispatch.
    std::string_view name; ///< Its name: switch, threaded or tailcall.
};

/// The dispatches this build compiled, from the most portable to the fastest: Switch first, always.
///
/// Which compiled is decided when the project is configured (interpreter/CMakeLists.txt).
/// @return The available dispatches.
[[nodiscard]] std::span<Dispatch const> availableDispatches() noexcept;

/// The fastest dispatch this build compiled: TailCall where it is available, otherwise Threaded where that
/// is, otherwise Switch.
/// @return The last of availableDispatches().
[[nodiscard]] Dispatch bestDispatch() noexcept;

/// Whether this build compiled @p dispatch: whether it is one of availableDispatches().
/// @param dispatch The dispatch; any value of the type.
/// @return Whether code lowered for it can run.
[[nodiscard]] bool isAvailable(Dispatch dispatch) noexcept;

/// The dispatch named @p name, compiled or not.
/// @param name A name, as DispatchNames spells it.
/// @return The dispatch, or nothing when no dispatch has that name.
[[nodiscard]] std::optional<Dispatch> dispatchNamed(std::string_view name) noexcept;

} // namespace isoline::interpreter
