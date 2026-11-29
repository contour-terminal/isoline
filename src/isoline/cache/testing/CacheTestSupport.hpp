// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// What the cache's test cases share: a counting random source, and fixtures that drive core::fs tasks
/// to completion on the calling thread, over the in-memory model or the native file system.

#include <core/Random.hpp>
#include <core/async/Task.hpp>
#include <core/async/testing/ManualExecutor.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/testing/InMemoryDescriptorFileSystem.hpp>
#include <core/platform/Clock.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

namespace isoline::cache::testing
{

/// An IRandom that hands out a counter's bytes, starting at a seed, and counts what it was asked for.
class CountingRandom final: public core::IRandom
{
  public:
    /// @param seed The first byte it hands out.
    explicit CountingRandom(std::uint8_t seed) noexcept: _next { seed } {}

    /// Fills @p out with the next bytes of the counter.
    /// @param out The bytes to fill.
    void fill(std::span<std::byte> out) override;

    /// @return How many fills were asked for.
    [[nodiscard]] std::size_t fills() const noexcept { return _fills; }

    /// @return How many bytes were handed out.
    [[nodiscard]] std::size_t bytes() const noexcept { return _bytes; }

  private:
    std::uint8_t _next;     ///< The next byte handed out.
    std::size_t _fills = 0; ///< How many fills were asked for.
    std::size_t _bytes = 0; ///< How many bytes were handed out.
};

/// @return A task that completes at once, for a hook with nothing to await.
[[nodiscard]] core::async::Task<void> completedTask();

/// Throws what driveToCompletion() throws for a task that cannot complete.
[[noreturn]] void throwStillSuspended();

/// Drives @p task to completion on the calling thread, draining @p blocking and @p home in turn.
/// @param task The task; it may await only work queued on the two executors.
/// @param home The executor the file system resumes on.
/// @param blocking The executor the file system runs its calls on.
/// @return The task's result.
/// @throws std::logic_error Where the task is still suspended once both executors are idle.
template <typename T>
[[nodiscard]] T driveToCompletion(core::async::Task<T> task,
                                  core::async::testing::ManualExecutor& home,
                                  core::async::testing::ManualExecutor& blocking)
{
    task.handle().resume();
    while (!task.done() && blocking.drain() + home.drain() != 0)
    {
    }
    if (!task.done())
        throwStillSuspended();
    // What the task queued on its way out, the closes of the descriptors it held among them: on Windows a
    // file still open cannot be renamed over.
    while (blocking.drain() + home.drain() != 0)
    {
    }
    return task.result();
}

/// The in-memory model on executors this thread drains, with a clock the case moves.
class MemoryFileSystemFixture
{
  public:
    MemoryFileSystemFixture();

    /// @param task A task over this fixture's file system.
    /// @return Its result, once it completed.
    template <typename T>
    [[nodiscard]] T run(core::async::Task<T> task)
    {
        return driveToCompletion(std::move(task), _home, _blocking);
    }

    /// Runs one piece of queued work, the blocking executor's first.
    /// @return Whether there was any.
    bool step() { return _blocking.runOne() || _home.runOne(); }

    /// @param flags The rights the root carries.
    /// @return The model's root.
    [[nodiscard]] std::unique_ptr<core::fs::IDescriptor> root(
        core::fs::DescriptorFlags flags = core::fs::DescriptorFlags::Read
                                          | core::fs::DescriptorFlags::MutateDirectory);

    /// @return The model, for a case's setup.
    [[nodiscard]] core::fs::testing::InMemoryDescriptorFileSystem& model() noexcept { return _fileSystem; }

    /// @return The clock the model's times and a case's "now" read.
    [[nodiscard]] core::platform::ManualWallClock& clock() noexcept { return _clock; }

    /// Makes @p path read as owned by the current user and reachable by no one else.
    /// @param path Relative to the root.
    /// @param mode Its POSIX mode, 0600 or 0700 for an owner-only one.
    void makeOwnerOnly(std::string_view path, std::uint32_t mode);

  private:
    core::async::testing::ManualExecutor _home;     ///< Where every operation resumes.
    core::async::testing::ManualExecutor _blocking; ///< Where every operation runs.
    core::platform::ManualWallClock _clock;         ///< The model's clock, at the epoch until moved.
    core::fs::testing::InMemoryDescriptorFileSystem _fileSystem; ///< The model.
};

/// The native file system, on executors this thread drains. One per thread: two threads that race on
/// one directory each open it through a file system of their own.
class NativeFileSystemFixture
{
  public:
    NativeFileSystemFixture();

    /// @param task A task over this fixture's file system.
    /// @return Its result, once it completed.
    template <typename T>
    [[nodiscard]] T run(core::async::Task<T> task)
    {
        return driveToCompletion(std::move(task), _home, _blocking);
    }

    /// @param hostDirectory The directory to open.
    /// @return It, opened with Read and MutateDirectory.
    [[nodiscard]] std::unique_ptr<core::fs::IDescriptor> open(std::filesystem::path const& hostDirectory);

    /// @return The system's wall clock.
    [[nodiscard]] core::platform::IWallClock const& clock() const noexcept { return _clock; }

    /// @return The native file system.
    [[nodiscard]] core::fs::IDescriptorFileSystem& fileSystem() noexcept { return *_fileSystem; }

  private:
    core::async::testing::ManualExecutor _home;                   ///< Where every operation resumes.
    core::async::testing::ManualExecutor _blocking;               ///< Where every system call runs.
    core::platform::SystemWallClock _clock;                       ///< The wall clock.
    std::unique_ptr<core::fs::IDescriptorFileSystem> _fileSystem; ///< The native file system.
};

} // namespace isoline::cache::testing
