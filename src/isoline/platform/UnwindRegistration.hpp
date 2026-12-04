// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>

#include <isoline/platform/Platform.hpp>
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

/// The layout of one architecture's RUNTIME_FUNCTION entry: 32-bit RVAs from the code's base.
struct FunctionEntryLayout
{
    uint32_t bytes = 0; ///< The bytes of one entry.
    /// Where its EndAddress lies; none where the entry has none (arm64's unwind data holds the length).
    std::optional<uint32_t> endAddressOffset {};
    uint32_t unwindDataOffset = 0; ///< Where its UnwindData (the unwind blob's RVA) lies.
};

/// x64's RUNTIME_FUNCTION: BeginAddress, EndAddress, UnwindData.
inline constexpr auto X64FunctionEntry =
    FunctionEntryLayout { .bytes = 12, .endAddressOffset = 4, .unwindDataOffset = 8 };

/// arm64's (ARM64_RUNTIME_FUNCTION): BeginAddress, then UnwindData, an .xdata RVA whose two low bits, the
/// Flag, are 0 (full unwind data, never packed).
inline constexpr auto Arm64FunctionEntry =
    FunctionEntryLayout { .bytes = 8, .endAddressOffset = std::nullopt, .unwindDataOffset = 4 };

/// The RUNTIME_FUNCTION layout of @p architecture: x64's, else arm64's (Windows has no third).
[[nodiscard]] constexpr FunctionEntryLayout functionEntryLayoutOf(Architecture architecture) noexcept
{
    return architecture == Architecture::X64 ? X64FunctionEntry : Arm64FunctionEntry;
}

/// How many RUNTIME_FUNCTION entries @p table holds: the entries come first, and the first one's unwind blob
/// (its UnwindData, an RVA from the code's base) follows the last, so their bytes are that blob's offset less
/// the table's.
/// @param tableOffset Where @p table lies from the code's base, its RVAs' base.
/// @param table The table, at a DWORD-aligned offset of its code.
/// @param layout The layout of one entry.
/// @return The count; none for a table too short for one entry, or whose first blob lies before its end, past
///         the table, or not on an entry boundary.
[[nodiscard]] inline std::optional<uint32_t> functionTableEntryCount(uint64_t tableOffset,
                                                                     std::span<std::byte const> table,
                                                                     FunctionEntryLayout layout) noexcept
{
    if (layout.unwindDataOffset + sizeof(uint32_t) > layout.bytes || table.size() < layout.bytes)
        return std::nullopt;
    auto firstBlob = uint32_t { 0 };
    for (auto const index: { 0U, 1U, 2U, 3U })
        firstBlob |= std::to_integer<uint32_t>(table[layout.unwindDataOffset + index]) << (8 * index);
    if (firstBlob < tableOffset + layout.bytes || firstBlob >= tableOffset + table.size())
        return std::nullopt;
    auto const entriesBytes = firstBlob - tableOffset;
    if (entriesBytes % layout.bytes != 0)
        return std::nullopt;
    return static_cast<uint32_t>(entriesBytes / layout.bytes);
}

/// How many RUNTIME_FUNCTION entries @p table, inside @p code, holds (the offset overload, from @p code's
/// base).
/// @param code The code the table describes, its RVAs' base.
/// @param table The table, inside @p code at a DWORD-aligned offset.
/// @param layout The layout of one entry.
/// @return The count; none for a table before @p code, or as the offset overload refuses it.
[[nodiscard]] inline std::optional<uint32_t> functionTableEntryCount(Region code,
                                                                     std::span<std::byte const> table,
                                                                     FunctionEntryLayout layout) noexcept
{
    if (table.data() < code.base)
        return std::nullopt;
    return functionTableEntryCount(static_cast<uint64_t>(table.data() - code.base), table, layout);
}

/// A platform whose unwinders need no registration (UnwindRegistrationKind::None): frame-pointer chains serve
/// every walker, and registering succeeds with no handle.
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
