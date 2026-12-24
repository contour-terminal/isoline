// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/policy/KeyDirectoryGuard.hpp>

#include <algorithm>

namespace isoline::wasi::policy
{

std::expected<void, GrantRefusal> verdictOf(core::fs::Relation relation) noexcept
{
    auto const row = std::ranges::find(RelationRefusalRows, relation, &RelationRefusalRow::relation);
    if (row == RelationRefusalRows.end())
        return std::unexpected { GrantRefusal::IdentityUnavailable };
    if (row->refusal)
        return std::unexpected { *row->refusal };
    return {};
}

core::async::Task<std::expected<void, GrantRefusal>> KeyDirectoryGuard::check(
    core::fs::IDescriptor const* opened) const
{
    if (opened == nullptr)
        co_return std::unexpected { GrantRefusal::IdentityUnavailable };
    auto const relation = co_await _fileSystem->relation(*opened, *_keyDirectory);
    if (!relation)
        co_return std::unexpected { GrantRefusal::IdentityUnavailable };
    co_return verdictOf(*relation);
}

} // namespace isoline::wasi::policy
