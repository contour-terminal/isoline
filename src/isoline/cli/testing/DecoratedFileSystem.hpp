// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <isoline/testing/FailingDescriptor.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

namespace isoline::cli::testing
{

/// An IDescriptorFileSystem whose every root is an isoline::testing::FailingDescriptor over another file
/// system's: the faults it injects, and the reads it sees (counted in @c reads), apply to every file
/// opened beneath them. The faults' paths are relative to the root a call opened.
class DecoratedFileSystem final: public core::fs::IDescriptorFileSystem
{
  public:
    /// @param inner The file system every call goes to; it must outlive this one.
    explicit DecoratedFileSystem(core::fs::IDescriptorFileSystem& inner):
        _inner { inner }, _faults { std::make_shared<isoline::testing::DescriptorFaults>() }
    {
        _faults->hook = [this](isoline::testing::FaultMoment moment, std::string const&) {
            if (moment != isoline::testing::FaultMoment::BeforeRead)
                return isoline::testing::completedTask();
            ++reads;
            return beforeRead ? beforeRead() : isoline::testing::completedTask();
        };
    }

    /// @return What every root injects; a case adds its faults here.
    [[nodiscard]] isoline::testing::DescriptorFaults& faults() noexcept { return *_faults; }

    [[nodiscard]] core::async::Task<core::fs::FsResult<std::unique_ptr<core::fs::IDescriptor>>> openPreopen(
        std::filesystem::path hostDirectory, core::fs::DescriptorFlags flags) override
    {
        auto root = co_await _inner.openPreopen(std::move(hostDirectory), flags);
        if (!root)
            co_return std::unexpected { std::move(root).error() };
        co_return std::make_unique<isoline::testing::FailingDescriptor>(std::move(*root), _faults);
    }

    /// Opens @p hostPath through the inner file system, decorated as a root is: its faults' path is
    /// @p hostPath itself, `/`-separated, as the case named it. @c hostOpenFailure, once set, answers the
    /// next call instead, and is cleared.
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::unique_ptr<core::fs::IDescriptor>>> openHostFile(
        std::filesystem::path hostPath, core::fs::OpenFlags open) override
    {
        if (auto const failure = std::exchange(hostOpenFailure, std::nullopt))
            co_return std::unexpected { core::fs::FsError {
                .code = *failure, .systemCode = 0, .context = {} } };
        auto path = hostPath.generic_string();
        auto file = co_await _inner.openHostFile(std::move(hostPath), open);
        if (!file)
            co_return std::unexpected { std::move(file).error() };
        co_return std::make_unique<isoline::testing::FailingDescriptor>(
            std::move(*file), _faults, std::move(path));
    }

    [[nodiscard]] core::async::Task<core::fs::FsResult<core::fs::Relation>> relation(
        core::fs::IDescriptor const& first, core::fs::IDescriptor const& second) override
    {
        if (relationFailure)
            return refusedRelation(*relationFailure);
        return _inner.relation(*undecorated(first), *undecorated(second));
    }

    std::size_t reads = 0; ///< How many reads any descriptor opened through it was asked for.
    /// What the next openHostFile answers without reaching the inner file system; empty for nothing.
    std::optional<core::fs::FsErrorCode> hostOpenFailure;
    /// What every relation() answers instead of the inner file system's, while set: a file system that
    /// cannot tell how two directories relate.
    std::optional<core::fs::FsErrorCode> relationFailure;
    /// What runs before each read, where a case changes the file under it; empty for nothing.
    std::function<core::async::Task<void>()> beforeRead;

  private:
    /// @param code What the answer is.
    /// @return A relation() that fails with @p code.
    [[nodiscard]] static core::async::Task<core::fs::FsResult<core::fs::Relation>> refusedRelation(
        core::fs::FsErrorCode code)
    {
        co_return std::unexpected { core::fs::FsError { .code = code, .systemCode = 0, .context = {} } };
    }

    /// @param descriptor A descriptor this file system opened, or one of the inner file system's.
    /// @return The inner file system's own descriptor: the inner one answers CrossDevice for a decorated one.
    [[nodiscard]] static core::fs::IDescriptor const* undecorated(
        core::fs::IDescriptor const& descriptor) noexcept
    {
        auto const* const decorated = dynamic_cast<isoline::testing::FailingDescriptor const*>(&descriptor);
        return decorated != nullptr ? decorated->inner() : &descriptor;
    }

    core::fs::IDescriptorFileSystem& _inner;                     ///< Where every call goes.
    std::shared_ptr<isoline::testing::DescriptorFaults> _faults; ///< What every root injects.
};

} // namespace isoline::cli::testing
