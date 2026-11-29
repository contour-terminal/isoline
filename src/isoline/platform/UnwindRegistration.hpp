// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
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
    /// @param table The table, inside @p code: RUNTIME_FUNCTION entries, then their unwind blobs, the first
    ///              blob right after the last entry (functionTableEntryCount()).
    /// @return The registration, which owns it; null where the platform registers nothing. Or the system's
    ///         error code.
    [[nodiscard]] virtual std::expected<std::unique_ptr<IUnwindHandle>, int> registerTable(
        Region code, std::span<std::byte const> table) noexcept = 0;
};

/// The bytes of one x64 RUNTIME_FUNCTION entry: BeginAddress, EndAddress, UnwindData, each a 32-bit RVA.
inline constexpr auto X64FunctionEntryBytes = uint32_t { 12 };

/// How many RUNTIME_FUNCTION entries @p table holds: the entries come first, and the first one's unwind blob
/// (its third word, an RVA from @p code's base) follows the last, so their bytes are that blob's offset less
/// the table's.
/// @param code The code the table describes, its RVAs' base.
/// @param table The table, inside @p code at a DWORD-aligned offset.
/// @param entryBytes The bytes of one entry.
/// @return The count; none for a table too short for one entry, or whose first blob lies before its end, past
///         the table, or not on an entry boundary.
[[nodiscard]] inline std::optional<uint32_t> functionTableEntryCount(Region code,
                                                                     std::span<std::byte const> table,
                                                                     uint32_t entryBytes) noexcept
{
    if (entryBytes < 3 * sizeof(uint32_t) || table.size() < entryBytes || table.data() < code.base)
        return std::nullopt;
    auto const tableOffset = static_cast<uint64_t>(table.data() - code.base);
    auto firstBlob = uint32_t { 0 };
    for (auto const index: { 0U, 1U, 2U, 3U })
        firstBlob |= std::to_integer<uint32_t>(table[(2 * sizeof(uint32_t)) + index]) << (8 * index);
    if (firstBlob < tableOffset + entryBytes || firstBlob >= tableOffset + table.size())
        return std::nullopt;
    auto const entriesBytes = firstBlob - tableOffset;
    if (entriesBytes % entryBytes != 0)
        return std::nullopt;
    return static_cast<uint32_t>(entriesBytes / entryBytes);
}

/// A platform whose unwinders need no registration (UnwindRegistrationKind::None, and Windows arm64 until
/// P7 Task 5): frame-pointer chains serve every walker, and registering succeeds with no handle.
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
/// UnwindRegistration{None,Windows}.cpp).
/// @return It.
[[nodiscard]] std::unique_ptr<IUnwindRegistration> makeSystemUnwindRegistration();

} // namespace isoline::platform
