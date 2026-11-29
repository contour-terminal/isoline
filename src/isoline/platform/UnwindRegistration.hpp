// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <span>

#include <isoline/platform/VirtualMemory.hpp>

namespace isoline::platform
{

/// One registration of generated code's unwind table, undone when destroyed (RtlDeleteFunctionTable on
/// Windows). It must be destroyed before the code it describes is unmapped.
class IUnwindHandle
{
  public:
    virtual ~IUnwindHandle() = default;
};

/// How the system's unwinders learn the frames of generated code: registering a table of its unwind
/// information (RtlAddFunctionTable on Windows). Reached only through this interface, so that a test can
/// refuse or record a registration.
class IUnwindRegistration
{
  public:
    virtual ~IUnwindRegistration() = default;

    /// Registers @p table, the unwind information of @p code.
    /// @param code The executable pages the table describes.
    /// @param table The table, inside @p code: RUNTIME_FUNCTION entries, then their unwind blobs.
    /// @return The registration, which owns it; null where the platform registers nothing. Or the system's
    ///         error code.
    [[nodiscard]] virtual std::expected<std::unique_ptr<IUnwindHandle>, int> registerTable(
        Region code, std::span<std::byte const> table) noexcept = 0;
};

/// A platform whose unwinders need no registration (UnwindRegistrationKind::None, and every row until
/// Windows' own, P7 Task 4): frame-pointer chains serve every walker, and registering succeeds with no
/// handle.
class NoUnwindRegistration final: public IUnwindRegistration
{
  public:
    /// @copydoc IUnwindRegistration::registerTable
    [[nodiscard]] std::expected<std::unique_ptr<IUnwindHandle>, int> registerTable(
        Region /*code*/, std::span<std::byte const> /*table*/) noexcept override
    {
        return nullptr;
    }
};

/// The system's unwind registration, by this build's platform row (the CMake-selected
/// UnwindRegistration{None}.cpp; Windows' rows are P7 Task 4's).
/// @return It.
[[nodiscard]] std::unique_ptr<IUnwindRegistration> makeSystemUnwindRegistration();

} // namespace isoline::platform
