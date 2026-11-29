// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/CacheTestSupport.hpp>

#include <core/Random.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/NativeFileSystem.hpp>

#include <filesystem>
#include <stdexcept>
#include <string>

namespace isoline::cache::testing
{

namespace
{
    [[nodiscard]] std::unique_ptr<core::fs::IDescriptorFileSystem> nativeFileSystemOn(
        core::async::IExecutor& home,
        core::async::IExecutor& blocking,
        core::platform::IWallClock const& clock)
    {
        auto fileSystem =
            core::fs::makeNativeDescriptorFileSystem(home, blocking, clock, core::systemRandom());
        if (!fileSystem)
            throw std::runtime_error { "NativeFileSystemFixture: no native file system: "
                                       + fileSystem.error().toString() };
        return std::move(*fileSystem);
    }
} // namespace

void CountingRandom::fill(std::span<std::byte> out)
{
    ++_fills;
    _bytes += out.size();
    for (auto& byte: out)
        byte = static_cast<std::byte>(_next++);
}

core::async::Task<void> completedTask()
{
    co_return;
}

void throwStillSuspended()
{
    throw std::logic_error {
        "driveToCompletion: the task is still suspended, and nothing is queued to resume it"
    };
}

MemoryFileSystemFixture::MemoryFileSystemFixture(): _fileSystem { _home, _blocking, _clock }
{
}

std::unique_ptr<core::fs::IDescriptor> MemoryFileSystemFixture::root(core::fs::DescriptorFlags flags)
{
    auto opened = run(_fileSystem.openPreopen(std::filesystem::path { "/" }, flags));
    if (!opened)
        throw std::runtime_error { "MemoryFileSystemFixture: the root does not open: "
                                   + opened.error().toString() };
    return std::move(*opened);
}

void MemoryFileSystemFixture::makeOwnerOnly(std::string_view path, std::uint32_t mode)
{
    _fileSystem.setAccessFacts(path,
                               core::fs::AccessFacts { .owner = core::fs::AccessFacts::Owner::CurrentUser,
                                                       .posixMode = mode,
                                                       .acl = core::fs::AccessFacts::AclState::Absent,
                                                       .entries = {} });
}

NativeFileSystemFixture::NativeFileSystemFixture():
    _fileSystem { nativeFileSystemOn(_home, _blocking, _clock) }
{
}

std::unique_ptr<core::fs::IDescriptor> NativeFileSystemFixture::open(
    std::filesystem::path const& hostDirectory)
{
    auto opened = run(_fileSystem->openPreopen(
        hostDirectory, core::fs::DescriptorFlags::Read | core::fs::DescriptorFlags::MutateDirectory));
    if (!opened)
        throw std::runtime_error { "NativeFileSystemFixture: the directory does not open: "
                                   + opened.error().toString() };
    return std::move(*opened);
}

} // namespace isoline::cache::testing
