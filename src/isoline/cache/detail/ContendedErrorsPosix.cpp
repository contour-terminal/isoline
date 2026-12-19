// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <span>

#include <isoline/cache/detail/ContendedErrors.hpp>

namespace isoline::cache::detail
{

namespace
{
    /// EBUSY: the entry is in use (a mount point, an NFS silly-rename in progress).
    constexpr auto ContendedErrorRows = std::to_array<core::fs::FsErrorCode>({
        core::fs::FsErrorCode::Busy,
    });
} // namespace

std::span<core::fs::FsErrorCode const> contendedErrors() noexcept
{
    return ContendedErrorRows;
}

} // namespace isoline::cache::detail
