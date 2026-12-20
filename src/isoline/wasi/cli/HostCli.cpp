// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/cli/HostCli.hpp>

#include <algorithm>
#include <new>
#include <utility>

#include <isoline/wasi/HostFailures.hpp>

namespace isoline::wasi::cli
{

namespace
{
    /// The failure of a call whose stream or future the store refused.
    [[nodiscard]] isoline::api::HostFailure endRefused() noexcept
    {
        return hostFailure(WasiHostFailure::HostEndRefused);
    }

    /// The pump of the stream the guest passed (@p data) into @p output.
    [[nodiscard]] typed::HostResult<CliFuture> pumpOutput(
        typed::HostCall& call,
        core::net::EventLoop& loop,
        component::api::typed::PassedStream<uint8_t> const& data,
        core::net::IOutputStream& output,
        std::size_t maxChunk) noexcept
    {
        try
        {
            auto future = pumpFromGuest<ErrorCode>(
                call.context().store(), loop, data, std::make_shared<OutputStreamSink>(output), maxChunk);
            if (!future)
                return std::unexpected { endRefused() };
            return std::move(*future);
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
        }
    }

    /// A handle of @p Object as an own of @p type when @p presence says Present; none otherwise.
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
            return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
        }
    }
} // namespace

StandardInputSource::StandardInputSource(std::shared_ptr<StandardInputState> state,
                                         core::net::IInputStream& input) noexcept:
    _state { std::move(state) }, _input { &input }
{
}

StandardInputSource::~StandardInputSource()
{
    _state->release();
}

core::async::Task<std::expected<ByteChunk, ErrorCode>> StandardInputSource::read(std::size_t maxBytes)
{
    // The pump reads no further ahead than the remainder kept for the next stream may hold.
    auto const limit = std::max<std::size_t>(std::min(maxBytes, _state->maxRemainder()), 1);
    if (auto kept = _state->takeRemainder(limit); !kept.empty())
        co_return ByteChunk { .bytes = std::move(kept), .end = ChunkEnd::More };
    auto read = co_await _input->read(limit);
    if (!read)
        co_return std::unexpected { cliErrorOf(read.error()) };
    co_return ByteChunk { .bytes = std::move(read->bytes),
                          .end = read->end == core::net::InputEnd::Reached ? ChunkEnd::Reached
                                                                           : ChunkEnd::More };
}

void StandardInputSource::unread(std::vector<std::byte> bytes) noexcept
{
    try
    {
        _state->giveBack(std::move(bytes));
    }
    catch (std::bad_alloc const&)
    {
        // The bytes are lost: the host had no room to keep them.
        static_cast<void>(bytes);
    }
}

core::async::Task<std::expected<std::size_t, ErrorCode>> OutputStreamSink::write(std::vector<std::byte> bytes)
{
    auto written = co_await _output->write(std::move(bytes));
    if (!written)
        co_return std::unexpected { cliErrorOf(written.error()) };
    co_return *written;
}

core::async::Task<std::expected<void, ErrorCode>> OutputStreamSink::finish()
{
    co_return std::expected<void, ErrorCode> {};
}

typed::HostResult<std::vector<std::tuple<std::string, std::string>>> HostEnvironment::getEnvironment(
    typed::HostCall& call) noexcept
{
    try
    {
        auto environment = std::vector<std::tuple<std::string, std::string>> {};
        for (auto const& variable: call.state<WasiContext>().grants().environment)
            environment.emplace_back(variable.name, variable.value);
        return environment;
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
    }
}

typed::HostResult<std::vector<std::string>> HostEnvironment::getArguments(typed::HostCall& call) noexcept
{
    try
    {
        return call.state<WasiContext>().grants().arguments;
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
    }
}

typed::HostResult<std::optional<std::string>> HostEnvironment::getInitialCwd(typed::HostCall& call) noexcept
{
    try
    {
        return call.state<WasiContext>().grants().initialWorkingDirectory;
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
    }
}

typed::HostResult<void> HostExit::exit(typed::HostCall& call,
                                       std::expected<typed::Unit, typed::Unit> status) noexcept
{
    return exitWithCode(call, status ? uint8_t { 0 } : uint8_t { 1 });
}

typed::HostResult<void> HostExit::exitWithCode(typed::HostCall& call, uint8_t statusCode) noexcept
{
    call.state<WasiContext>().requestExit(ExitRequest { .code = statusCode });
    return std::unexpected { hostFailure(WasiHostFailure::ExitRequested) };
}

HostStdin::HostStdin(WasiServices const& services, WasiLimits const& limits) noexcept:
    _loop { &services.loop }, _input { &services.standardInput }, _maxChunk { limits.maxReadChunk }
{
}

typed::HostResult<std::tuple<component::api::HostStream<uint8_t>, CliFuture>> HostStdin::readViaStream(
    typed::HostCall& call) noexcept
{
    try
    {
        auto& store = call.context().store();
        auto const& state = call.state<WasiContext>().standardInput();
        auto streams =
            state->claim() == StdinClaim::Claimed
                ? pumpToGuest<ErrorCode>(
                      store, *_loop, std::make_shared<StandardInputSource>(state, *_input), _maxChunk)
                : failedToGuest<ErrorCode>(store, *_loop, ErrorCode::Io);
        if (!streams)
            return std::unexpected { endRefused() };
        return std::move(*streams);
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
    }
}

HostStdout::HostStdout(WasiServices const& services, WasiLimits const& limits) noexcept:
    _loop { &services.loop }, _output { &services.standardOutput }, _maxChunk { limits.maxReadChunk }
{
}

typed::HostResult<CliFuture> HostStdout::writeViaStream(
    typed::HostCall& call, component::api::typed::PassedStream<uint8_t> data) noexcept
{
    return pumpOutput(call, *_loop, data, *_output, _maxChunk);
}

HostStderr::HostStderr(WasiServices const& services, WasiLimits const& limits) noexcept:
    _loop { &services.loop }, _output { &services.standardError }, _maxChunk { limits.maxReadChunk }
{
}

typed::HostResult<CliFuture> HostStderr::writeViaStream(
    typed::HostCall& call, component::api::typed::PassedStream<uint8_t> data) noexcept
{
    return pumpOutput(call, *_loop, data, *_output, _maxChunk);
}

HostTerminals::HostTerminals(WasiServices const& services, generated::ResourceTypes const& types) noexcept:
    _presence { services.terminals }, _types { &types }
{
}

typed::HostResult<std::optional<typed::Own<generated::cli::terminalInput::ITerminalInput>>> HostTerminals::
    getTerminalStdin(typed::HostCall& call) noexcept
{
    return terminalOf<generated::cli::terminalInput::ITerminalInput, TerminalInput>(
        call, _types->cliTerminalInputTerminalInput, _presence.input);
}

typed::HostResult<std::optional<typed::Own<generated::cli::terminalOutput::ITerminalOutput>>> HostTerminals::
    getTerminalStdout(typed::HostCall& call) noexcept
{
    return output(call, _presence.output);
}

typed::HostResult<std::optional<typed::Own<generated::cli::terminalOutput::ITerminalOutput>>> HostTerminals::
    getTerminalStderr(typed::HostCall& call) noexcept
{
    return output(call, _presence.error);
}

typed::HostResult<std::optional<typed::Own<generated::cli::terminalOutput::ITerminalOutput>>> HostTerminals::
    output(typed::HostCall& call, Terminal presence) const noexcept
{
    return terminalOf<generated::cli::terminalOutput::ITerminalOutput, TerminalOutput>(
        call, _types->cliTerminalOutputTerminalOutput, presence);
}

} // namespace isoline::wasi::cli
