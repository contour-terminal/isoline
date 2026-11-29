// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <span>

#include <isoline/cache/detail/ContendedErrors.hpp>

namespace isoline::cache::detail
{

namespace
{
    /// A sharing violation is Busy; a rename onto, or a deletion of, a file a handle holds without
    /// FILE_SHARE_DELETE is Access (STATUS_ACCESS_DENIED), as is every refusal of Wine's.
    constexpr auto ContendedErrorRows = std::to_array<core::fs::FsErrorCode>({
        core::fs::FsErrorCode::Busy,
        core::fs::FsErrorCode::Access,
    });
} // namespace

std::span<core::fs::FsErrorCode const> contendedErrors() noexcept
{
    return ContendedErrorRows;
}

} // namespace isoline::cache::detail
