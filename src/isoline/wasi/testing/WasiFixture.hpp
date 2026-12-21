// SPDX-License-Identifier: Apache-2.0
#pragma once
// The WASI host's test world (P14a Task 11): services over the in-memory file system (POSIX names), a test
// loop on a manual clock, deterministic random sources, a fixed wall clock and in-memory standard streams,
// and a network that refuses everything (P14b Task 5) unless a test supplies its own.

#include <core/Random.hpp>
#include <core/async/Task.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IAsyncDatagramSocket.hpp>
#include <core/net/ITcpSocket.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>
#include <core/net/testing/TestLoop.hpp>
#include <core/platform/Clock.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <isoline/testing/FileSystemFixtures.hpp>
#include <isoline/wasi/WasiServices.hpp>

namespace isoline::wasi::testing
{

/// A random source that writes 1, 2, 3, … (wrapping), from @p start, and counts its bytes.
class SequenceRandom final: public core::IRandom
{
  public:
    /// @param start The first byte it writes.
    explicit SequenceRandom(uint8_t start) noexcept: _next { start } {}

    void fill(std::span<std::byte> out) override
    {
        for (auto& byte: out)
            byte = static_cast<std::byte>(_next++);
        _bytes += out.size();
    }

    /// The bytes written so far.
    [[nodiscard]] std::size_t bytes() const noexcept { return _bytes; }

  private:
    uint8_t _next;
    std::size_t _bytes = 0;
};

/// Standard input with fixed contents, read in chunks of at most what is asked.
class MemoryInputStream final: public core::net::IInputStream
{
  public:
    /// @param text What it holds.
    explicit MemoryInputStream(std::string text): _text { std::move(text) } {}

    [[nodiscard]] core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> read(
        std::size_t maxBytes) override
    {
        auto read = core::net::StreamRead {};
        auto const count = std::min(maxBytes, _text.size() - _offset);
        if (count == 0 && maxBytes != 0)
            read.end = core::net::InputEnd::Reached;
        for (auto const character: std::string_view { _text }.substr(_offset, count))
            read.bytes.push_back(static_cast<std::byte>(character));
        _offset += count;
        co_return read;
    }

  private:
    std::string _text;
    std::size_t _offset = 0;
};

/// A standard output stream that keeps what is written, or fails every write once told to.
class MemoryOutputStream final: public core::net::IOutputStream
{
  public:
    [[nodiscard]] core::async::Task<std::expected<std::size_t, core::net::NetError>> write(
        std::vector<std::byte> bytes) override
    {
        if (_failure)
            co_return std::unexpected { *_failure };
        for (auto const byte: bytes)
            _text.push_back(static_cast<char>(byte));
        co_return bytes.size();
    }

    /// What was written.
    [[nodiscard]] std::string const& text() const noexcept { return _text; }

    /// Fails every write from now on with @p failure.
    void failWith(core::net::NetError failure) { _failure = std::move(failure); }

  private:
    std::string _text;
    std::optional<core::net::NetError> _failure {};
};

/// A resolver that refuses every lookup (PermissionDenied) and counts them: a test's network by default.
class RefusingResolver final: public core::net::IAsyncAddressResolver
{
  public:
    [[nodiscard]] core::async::Task<core::net::ResolveResult> resolve(std::string host,
                                                                      std::uint16_t /*port*/,
                                                                      core::net::EventLoop* /*loop*/) override
    {
        ++_lookups;
        co_return std::unexpected { core::net::makeNetError(
            core::net::NetErrorCode::PermissionDenied, 0, "no network in this test: " + host) };
    }

    /// The lookups asked for.
    [[nodiscard]] std::size_t lookups() const noexcept { return _lookups; }

  private:
    std::size_t _lookups = 0;
};

/// A socket factory that opens nothing (PermissionDenied): a test's network by default.
class RefusingSocketFactory final: public policy::ISocketFactory
{
  public:
    [[nodiscard]] std::expected<std::shared_ptr<core::net::ITcpSocket>, core::net::NetError> openTcp(
        core::net::AddressFamily /*family*/) override
    {
        return std::unexpected { refusal() };
    }

    [[nodiscard]] std::expected<std::shared_ptr<core::net::IAsyncDatagramSocket>, core::net::NetError>
    openUdp(core::net::AddressFamily /*family*/) override
    {
        return std::unexpected { refusal() };
    }

  private:
    [[nodiscard]] static core::net::NetError refusal()
    {
        return core::net::makeNetError(
            core::net::NetErrorCode::PermissionDenied, 0, "no network in this test");
    }
};

/// The services of a test, and the doubles behind them.
class WasiFixture
{
  public:
    /// The services over the doubles; standard input holds @p standardInput.
    explicit WasiFixture(std::string standardInput = {}):
        _loop { _clock }, _input { std::move(standardInput) }, _inputStream { &_input }
    {
    }

    /// The services; @p recorder sees every bound call when not null.
    [[nodiscard]] WasiServices services(ICallRecorder* recorder = nullptr) noexcept
    {
        return WasiServices { .loop = *_eventLoop,
                              .blocking = _blocking,
                              .fileSystem = _files.model(),
                              .pathPolicy = core::fs::posixPathPolicy(),
                              .random = _random,
                              .insecureRandom = _insecureRandom,
                              .wallClock = _wallClock,
                              .standardInput = *_inputStream,
                              .standardOutput = *_outputStream,
                              .standardError = *_errorStream,
                              .resolver = *_resolver,
                              .sockets = *_sockets,
                              .terminals = _terminals,
                              .recorder = recorder };
    }

    /// Has the services run on @p loop, which outlives them, instead: a loop with real I/O behind it, for the
    /// sockets' loopback tests.
    void useLoop(core::net::EventLoop& loop) noexcept { _eventLoop = &loop; }

    /// The loop the services run on: the test loop unless useLoop() replaced it.
    [[nodiscard]] core::net::EventLoop& eventLoop() noexcept { return *_eventLoop; }

    /// Has the services read standard input from @p input, which outlives them, instead.
    void useInput(core::net::IInputStream& input) noexcept { _inputStream = &input; }

    /// Has the services write standard output to @p output, which outlives them, instead.
    void useOutput(core::net::IOutputStream& output) noexcept { _outputStream = &output; }

    /// Has the services write standard error to @p error, which outlives them, instead.
    void useError(core::net::IOutputStream& error) noexcept { _errorStream = &error; }

    /// Has the services look names up through @p resolver, which outlives them, instead.
    void useResolver(core::net::IAsyncAddressResolver& resolver) noexcept { _resolver = &resolver; }

    /// Has the services open sockets through @p sockets, which outlives them, instead.
    void useSockets(policy::ISocketFactory& sockets) noexcept { _sockets = &sockets; }

    /// The refusing resolver (what the services look names up through unless useResolver() replaced it).
    [[nodiscard]] RefusingResolver& refusingResolver() noexcept { return _refusingResolver; }

    /// Has the services report @p terminals.
    void useTerminals(TerminalPresence terminals) noexcept { _terminals = terminals; }

    /// The in-memory standard output (what the services write to unless useOutput() replaced it).
    [[nodiscard]] MemoryOutputStream& standardOutput() noexcept { return _output; }

    /// The in-memory standard error (what the services write to unless useError() replaced it).
    [[nodiscard]] MemoryOutputStream& standardError() noexcept { return _error; }

    /// Runs @p task over the file system's executors to its end.
    template <typename T>
    [[nodiscard]] T run(core::async::Task<T> task)
    {
        return _files.run(std::move(task));
    }

    /// The in-memory file system and its executors.
    [[nodiscard]] isoline::testing::MemoryFileSystemFixture& files() noexcept { return _files; }

    /// The loop, on the manual monotonic clock.
    [[nodiscard]] core::net::testing::TestLoop& loop() noexcept { return _loop; }

    /// The loop's clock.
    [[nodiscard]] core::platform::ManualClock& clock() noexcept { return _clock; }

    /// The wall clock.
    [[nodiscard]] core::platform::ManualWallClock& wallClock() noexcept { return _wallClock; }

    /// The secure random source.
    [[nodiscard]] SequenceRandom& random() noexcept { return _random; }

    /// The insecure random source.
    [[nodiscard]] SequenceRandom& insecureRandom() noexcept { return _insecureRandom; }

  private:
    isoline::testing::MemoryFileSystemFixture _files {};
    core::platform::ManualClock _clock {};
    core::net::testing::TestLoop _loop;
    core::net::EventLoop* _eventLoop = &_loop;
    core::async::testing::ManualExecutor _blocking {};
    core::platform::ManualWallClock _wallClock {};
    SequenceRandom _random { 1 };
    SequenceRandom _insecureRandom { 101 };
    MemoryInputStream _input;
    core::net::IInputStream* _inputStream;
    MemoryOutputStream _output {};
    MemoryOutputStream _error {};
    core::net::IOutputStream* _outputStream = &_output;
    core::net::IOutputStream* _errorStream = &_error;
    TerminalPresence _terminals {};
    RefusingResolver _refusingResolver {};
    RefusingSocketFactory _refusingSockets {};
    core::net::IAsyncAddressResolver* _resolver = &_refusingResolver;
    policy::ISocketFactory* _sockets = &_refusingSockets;
};

} // namespace isoline::wasi::testing
