// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:cli (P14a Task 13): the environment and the arguments the guest was granted, its exit, its standard
// streams (pumped through, D10) and its terminals.

#include <core/net/EventLoop.hpp>
#include <core/net/StandardStreams.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/StandardStreams.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/cli/ErrorMapping.hpp>
#include <isoline/wasi/generated/ResourceTypes.hpp>
#include <isoline/wasi/generated/cli/environment.hpp>
#include <isoline/wasi/generated/cli/exit.hpp>
#include <isoline/wasi/generated/cli/stderrInterface.hpp>
#include <isoline/wasi/generated/cli/stdinInterface.hpp>
#include <isoline/wasi/generated/cli/stdoutInterface.hpp>
#include <isoline/wasi/generated/cli/terminalInput.hpp>
#include <isoline/wasi/generated/cli/terminalOutput.hpp>
#include <isoline/wasi/generated/cli/terminalStderr.hpp>
#include <isoline/wasi/generated/cli/terminalStdin.hpp>
#include <isoline/wasi/generated/cli/terminalStdout.hpp>

namespace isoline::wasi::cli
{

/// What a standard stream's pump carries: `future<result<_, error-code>>`.
using CliFuture = PumpFuture<ErrorCode>;

/// Standard input as a pump's source: the bytes an earlier stream left first, then the input stream. It holds
/// the input's claim while it lives, and gives back what the guest never took.
class StandardInputSource final: public IByteSource<ErrorCode>
{
  public:
    /// @param claim Standard input's claim, which the source holds and releases.
    /// @param input The input stream; outlives the source.
    StandardInputSource(StandardInputClaim claim, core::net::IInputStream& input) noexcept;
    StandardInputSource(StandardInputSource const&) = delete;
    StandardInputSource& operator=(StandardInputSource const&) = delete;
    StandardInputSource(StandardInputSource&&) = delete;
    StandardInputSource& operator=(StandardInputSource&&) = delete;

    [[nodiscard]] core::async::Task<std::expected<ByteChunk, ErrorCode>> read(std::size_t maxBytes) override;
    void unread(std::vector<std::byte> bytes) noexcept override;

    /// Nothing: core-cpp's input stream has no way to retire a read, so a read waiting on the input ends
    /// when the input moves, and the input stays claimed until then.
    void abandon() noexcept override {} // uncovered(read-abandoned-in-flight)

  private:
    StandardInputClaim _claim;
    core::net::IInputStream* _input;
};

/// A context's standard output or error as a pump's sink: each chunk queued behind every byte the context's
/// other writers queued (WASI 0.2.9's output-streams among them), and written through before the write
/// completes.
class OutputStreamSink final: public IByteSink<ErrorCode>
{
  public:
    /// @param output The context's stream; the sink holds a share.
    explicit OutputStreamSink(std::shared_ptr<OrderedOutput> output) noexcept: _output { std::move(output) }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<std::size_t, ErrorCode>> write(
        std::vector<std::byte> bytes) override;
    [[nodiscard]] core::async::Task<std::expected<void, ErrorCode>> finish() override;

  private:
    std::shared_ptr<OrderedOutput> _output;
};

/// wasi:cli/environment: what the context's grants hold.
class HostEnvironment final: public generated::cli::environment::IHost
{
  public:
    [[nodiscard]] typed::HostResult<std::vector<std::tuple<std::string, std::string>>> getEnvironment(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::vector<std::string>> getArguments(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<std::string>> getInitialCwd(
        typed::HostCall& call) noexcept override;
};

/// wasi:cli/exit: records the exit in the context, then fails the call (ExitRequested), which locks the store
/// down; the embedder reads the request before the failure (D10).
class HostExit final: public generated::cli::exit::IHost
{
  public:
    [[nodiscard]] typed::HostResult<void> exit(
        typed::HostCall& call, std::expected<typed::Unit, typed::Unit> status) noexcept override;
    [[nodiscard]] typed::HostResult<void> exitWithCode(typed::HostCall& call,
                                                       uint8_t statusCode) noexcept override;
};

/// wasi:cli/stdin: a pump of standard input; a second stream while one reads ends at once with `io`.
class HostStdin final: public generated::cli::stdinInterface::IHost
{
  public:
    /// @param services The services (their loop and standard input), which outlive the host.
    /// @param limits The caps.
    HostStdin(WasiServices const& services, WasiLimits const& limits) noexcept;

    [[nodiscard]] typed::HostResult<std::tuple<component::api::HostStream<uint8_t>, CliFuture>> readViaStream(
        typed::HostCall& call) noexcept override;

  private:
    core::net::EventLoop* _loop;
    core::net::IInputStream* _input;
    std::size_t _maxChunk;
};

/// The context's stream a standard output interface writes: WasiContext::standardOutput() or standardError().
using ContextOutput = std::shared_ptr<OrderedOutput> const& (WasiContext::*) () const noexcept;

/// wasi:cli/stdout: pumps into the context's standard output.
class HostStdout final: public generated::cli::stdoutInterface::IHost
{
  public:
    /// @param services The services (their loop), which outlive the host.
    /// @param limits The caps.
    HostStdout(WasiServices const& services, WasiLimits const& limits) noexcept;

    [[nodiscard]] typed::HostResult<CliFuture> writeViaStream(
        typed::HostCall& call, component::api::typed::PassedStream<uint8_t> data) noexcept override;

  private:
    core::net::EventLoop* _loop;
    std::size_t _maxChunk;
};

/// wasi:cli/stderr: pumps into the context's standard error.
class HostStderr final: public generated::cli::stderrInterface::IHost
{
  public:
    /// @param services The services (their loop), which outlive the host.
    /// @param limits The caps.
    HostStderr(WasiServices const& services, WasiLimits const& limits) noexcept;

    [[nodiscard]] typed::HostResult<CliFuture> writeViaStream(
        typed::HostCall& call, component::api::typed::PassedStream<uint8_t> data) noexcept override;

  private:
    core::net::EventLoop* _loop;
    std::size_t _maxChunk;
};

/// A handle of @p Object as an own of @p type when @p presence says Present; none otherwise: what a
/// get-terminal-* function returns, of WASI 0.3.2's terminal types or 0.2.9's.
template <typename Interface, typename Object>
[[nodiscard]] typed::HostResult<std::optional<typed::Own<Interface>>> terminalOf(
    typed::HostCall& call, component::api::HostResourceType const& type, Terminal presence) noexcept
{
    if (presence == Terminal::Absent)
        return std::optional<typed::Own<Interface>> {};
    try
    {
        return call.adopt<Interface>(type, std::make_unique<Object>())
            .transform([](typed::Own<Interface> own) {
                return std::optional<typed::Own<Interface>> { std::move(own) };
            });
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(out-of-memory)
        return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
    }
    // uncovered-end(out-of-memory)
}

/// A terminal-input handle: it carries nothing but its existence.
class TerminalInput final: public generated::cli::terminalInput::ITerminalInput
{
};

/// A terminal-output handle: it carries nothing but its existence.
class TerminalOutput final: public generated::cli::terminalOutput::ITerminalOutput
{
};

/// wasi:cli/terminal-stdin, terminal-stdout and terminal-stderr: a handle for each standard stream that
/// TerminalPresence says is a terminal, none otherwise.
class HostTerminals final:
    public generated::cli::terminalStdin::IHost,
    public generated::cli::terminalStdout::IHost,
    public generated::cli::terminalStderr::IHost
{
  public:
    /// @param services Which standard streams are terminals.
    /// @param types The world's resource types, which outlive the host.
    HostTerminals(WasiServices const& services, generated::ResourceTypes const& types) noexcept;

    [[nodiscard]] typed::HostResult<std::optional<typed::Own<generated::cli::terminalInput::ITerminalInput>>>
    getTerminalStdin(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::optional<typed::Own<generated::cli::terminalOutput::ITerminalOutput>>>
    getTerminalStdout(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::optional<typed::Own<generated::cli::terminalOutput::ITerminalOutput>>>
    getTerminalStderr(typed::HostCall& call) noexcept override;

  private:
    /// An output handle when @p presence says Present.
    [[nodiscard]] typed::HostResult<
        std::optional<typed::Own<generated::cli::terminalOutput::ITerminalOutput>>>
    output(typed::HostCall& call, Terminal presence) const noexcept;

    TerminalPresence _presence;
    generated::ResourceTypes const* _types;
};

} // namespace isoline::wasi::cli
