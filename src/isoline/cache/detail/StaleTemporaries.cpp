// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/detail/StaleTemporaries.hpp>

#include <cstdint>
#include <expected>
#include <string>

namespace isoline::cache::detail
{

core::async::Task<std::expected<std::uint32_t, core::fs::FsError>> removeStaleTemporaries(
    core::fs::IDescriptor* directory, core::fs::FileTime cutoff, TemporaryNamePredicate isTemporary)
{
    auto stream = co_await directory->readDirectory();
    if (!stream)
        co_return std::unexpected { std::move(stream).error() };
    auto removed = std::uint32_t { 0 };
    while (true)
    {
        auto next = co_await (*stream)->next();
        if (!next && next.error().code == core::fs::FsErrorCode::IllegalByteSequence)
            continue;
        if (!next)
            co_return std::unexpected { std::move(next).error() };
        if (!*next)
            break;
        auto const& name = (*next)->name;
        if (!isTemporary(name))
            continue;
        auto opened = co_await directory->openAt(core::fs::SymlinkPolicy::NoFollow,
                                                 name,
                                                 core::fs::OpenFlags::None,
                                                 core::fs::DescriptorFlags::Read);
        if (!opened)
            continue;
        auto const stat = co_await (*opened)->stat();
        opened->reset();
        if (!stat || !stat->modified || !(*stat->modified < cutoff))
            continue;
        if (auto const unlinked = co_await directory->unlinkFileAt(name); unlinked)
            ++removed;
    }
    co_return removed;
}

} // namespace isoline::cache::detail
