// SPDX-License-Identifier: Apache-2.0
#pragma once
// The key-directory guard (P14a D9, Task 16): no preopen may be, contain or lie beneath the directory that
// holds the tool's per-user key, decided on the opened handles by the file system's real parents, never by
// path text.

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>

#include <array>
#include <expected>
#include <optional>

#include <isoline/wasi/WasiContext.hpp>

namespace isoline::wasi::policy
{

/// What the guard answers for one relation of a grant to the key directory.
struct RelationRefusalRow
{
    core::fs::Relation relation;         ///< How the opened grant relates to the key directory.
    std::optional<GrantRefusal> refusal; ///< Why it is refused; none where the grant is kept.
};

/// Every relation and the guard's answer: only Unrelated is kept (D9). Any error the file system answers is
/// IdentityUnavailable, which no row lists: the guard fails closed.
inline constexpr auto RelationRefusalRows = std::to_array<RelationRefusalRow>({
    { .relation = core::fs::Relation::Same, .refusal = GrantRefusal::IsKeyDirectory },
    { .relation = core::fs::Relation::FirstContainsSecond, .refusal = GrantRefusal::ContainsKeyDirectory },
    { .relation = core::fs::Relation::SecondContainsFirst, .refusal = GrantRefusal::InsideKeyDirectory },
    { .relation = core::fs::Relation::Unrelated, .refusal = std::nullopt },
});

/// The guard's answer for @p relation.
/// @return Nothing to keep the grant; or why it is refused (IdentityUnavailable for a relation no row lists).
[[nodiscard]] std::expected<void, GrantRefusal> verdictOf(core::fs::Relation relation) noexcept;

/// Refuses a preopen that is, contains or lies beneath the key directory, by
/// IDescriptorFileSystem::relation() on the opened handles; any error refuses (D9).
class KeyDirectoryGuard final: public IPreopenGuard
{
  public:
    /// @param fileSystem The file system every preopen is opened by: a descriptor of another instance is
    ///        CrossDevice to relation(), which refuses. Outlives the guard.
    /// @param keyDirectory The key directory, opened by @p fileSystem. Outlives the guard.
    KeyDirectoryGuard(core::fs::IDescriptorFileSystem& fileSystem,
                      core::fs::IDescriptor const& keyDirectory) noexcept:
        _fileSystem { &fileSystem }, _keyDirectory { &keyDirectory }
    {
    }

    /// @param opened The preopen as opened; refused (IdentityUnavailable) when null.
    /// @return Nothing; or why the grant is refused.
    [[nodiscard]] core::async::Task<std::expected<void, GrantRefusal>> check(
        core::fs::IDescriptor const* opened) const override;

  private:
    core::fs::IDescriptorFileSystem* _fileSystem;
    core::fs::IDescriptor const* _keyDirectory;
};

} // namespace isoline::wasi::policy
