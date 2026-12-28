// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/StandardStreams.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include <isoline/dap/Debuggee.hpp>

// The standard streams of a guest that `isoline debug` runs: the process's own carry the protocol, so the
// guest has files the launch names, and else the client's console.
namespace isoline::cli
{

/// Tells the guest's writers, on the loop's thread, that the session has room again.
class RoomSignal
{
  public:
    /// There is room again. From any thread.
    void raise() noexcept { _count.fetch_add(1, std::memory_order_release); }

    /// How often there was.
    [[nodiscard]] uint64_t count() const noexcept { return _count.load(std::memory_order_acquire); }

  private:
    std::atomic<uint64_t> _count { 0 };
};

/// The guest's output as `output` events. A write completes once the session has room again, as one to a full
/// pipe does, and holds no thread meanwhile.
class SinkOutputStream final: public core::net::IOutputStream
{
  public:
    /// @param loop Where a write waits. @param sink Takes the output. Both outlive the stream.
    /// @param room Raised by @p sink's onRoom(); not null.
    /// @param category What the output is.
    SinkOutputStream(core::net::EventLoop& loop,
                     dap::IOutputSink& sink,
                     std::shared_ptr<RoomSignal const> room,
                     dap::OutputCategory category) noexcept;

    [[nodiscard]] core::async::Task<std::expected<std::size_t, core::net::NetError>> write(
        std::vector<std::byte> bytes) override;

  private:
    core::net::EventLoop* _loop;
    dap::IOutputSink* _sink;
    std::shared_ptr<RoomSignal const> _room; ///< Shared: a sink need not keep the function that raises it.
    dap::OutputCategory _category;
};

/// A file's bytes from its start to its end, as standard input.
class FileInputStream final: public core::net::IInputStream
{
  public:
    /// @param file The file, opened for reading.
    explicit FileInputStream(std::unique_ptr<core::fs::IDescriptor> file) noexcept;

    [[nodiscard]] core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> read(
        std::size_t maxBytes) override;

  private:
    std::unique_ptr<core::fs::IDescriptor> _file;
    uint64_t _offset = 0; ///< Where the next read begins.
};

/// A file for the guest's output, whose stream is made before it is opened: a program is prepared with its
/// streams, and a launch that fails must change no file.
struct OutputFile
{
    std::unique_ptr<core::fs::IDescriptor> descriptor {}; ///< It, opened for writing before the guest runs.
};

/// Standard output or error into a file, each write behind the last one.
class FileOutputStream final: public core::net::IOutputStream
{
  public:
    /// @param file The file, opened before the first write; the other stream may write to it, too.
    explicit FileOutputStream(std::shared_ptr<OutputFile const> file) noexcept;

    [[nodiscard]] core::async::Task<std::expected<std::size_t, core::net::NetError>> write(
        std::vector<std::byte> bytes) override;

  private:
    std::shared_ptr<OutputFile const> _file;
};

/// Opens the file a launch names for the guest's standard input. What cannot be read from its start, as a
/// pipe or a terminal, is refused.
/// @param files The file system; outlives the task and the stream.
/// @param path The file.
/// @return The stream; or a sentence saying why not.
[[nodiscard]] core::async::Task<std::expected<std::unique_ptr<core::net::IInputStream>, std::string>>
openInputFile(core::fs::IDescriptorFileSystem* files, std::string path);

/// What becomes of what is in a file that is opened for output.
enum class OldContents : uint8_t
{
    Kept,    ///< It stays.
    Emptied, ///< It goes.
};

/// Opens the file a launch names for the guest's output, made where it is missing.
/// @param files The file system; outlives the task and the file.
/// @param path The file.
/// @param old What becomes of what is in it.
/// @return It; or a sentence saying why not.
[[nodiscard]] core::async::Task<std::expected<std::unique_ptr<core::fs::IDescriptor>, std::string>>
openOutputFile(core::fs::IDescriptorFileSystem* files, std::string path, OldContents old);

} // namespace isoline::cli
