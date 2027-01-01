// SPDX-License-Identifier: Apache-2.0
//
// wasi.h (plan P17b Task 10): grants, options, the WASI host and its stores, driven on the host's own loop.
#include <isoline/c/detail/Wasi.hpp>

#include <core/Environment.hpp>
#include <core/async/Task.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/ByteReader.hpp>
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/ComponentHandles.hpp>
#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ReentrancyRows.hpp>
#include <isoline/c/isoline.h>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/wasi/CommandRun.hpp>
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/http/HostClient.hpp>

namespace componentApi = isoline::component::api;
namespace detail = isoline::c::detail;

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

/// The REENTRANT_CALL error of entering a WASI host from inside a callback its loop runs.
auto hostReentered() noexcept -> isoline_error_t*
{
    return detail::newError(
        ISOLINE_ERROR_REENTRANT_CALL, 0, "a WASI host is driven only outside the callbacks its loop runs");
}

/// The WASI_SETUP error of @p error: the failure's message, its subject, and the file system's cause.
auto setupError(isoline::wasi::WasiSetupError const& error) -> isoline_error_t*
{
    auto message = std::format("{}: {}", isoline::wasi::messageOf(error.failure), error.subject);
    if (error.cause)
        message += std::format(" ({})", error.cause->toString());
    return detail::newError(ISOLINE_ERROR_WASI_SETUP, 0, message);
}

/// @p text of @p length bytes, checked to be UTF-8.
/// @return It; or null when it is not.
auto utf8Of(char const* text, size_t length) -> std::optional<std::string>
{
    if (length == 0)
        return std::string {};
    auto const bytes = std::span { reinterpret_cast<std::byte const*>(text), length };
    if (!isoline::binary::isValidUtf8(bytes))
        return std::nullopt;
    return std::string { text, length };
}

/// @p timeout as a duration, past its range its largest.
auto durationOf(uint64_t timeout) noexcept -> std::chrono::nanoseconds
{
    using Count = std::chrono::nanoseconds::rep;
    return std::chrono::nanoseconds { static_cast<Count>(
        std::min<uint64_t>(timeout, static_cast<uint64_t>(std::numeric_limits<Count>::max()))) };
}

// --- standard streams ---------------------------------------------------------

/// An input that ends at once (ISOLINE_STDIO_NULL).
class NullInput final: public core::net::IInputStream
{
  public:
    [[nodiscard]] auto read(std::size_t /*maxBytes*/)
        -> core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> override
    {
        co_return core::net::StreamRead { .bytes = {}, .end = core::net::InputEnd::Reached };
    }
};

/// An output that drops what it is given (ISOLINE_STDIO_NULL).
class NullOutput final: public core::net::IOutputStream
{
  public:
    [[nodiscard]] auto write(std::vector<std::byte> bytes)
        -> core::async::Task<std::expected<std::size_t, core::net::NetError>> override
    {
        co_return bytes.size();
    }
};

/// The input of the embedder's read callback (ISOLINE_STDIO_CALLBACK), on the host's loop: a WOULD_BLOCK
/// answer parks the read until isoline_wasi_host_input_ready().
class CallbackInput final: public core::net::IInputStream
{
  public:
    CallbackInput(std::shared_ptr<detail::StdioCallbacks> callbacks,
                  std::shared_ptr<isoline::wasi::ProgressSignal> ready) noexcept:
        _callbacks { std::move(callbacks) }, _ready { std::move(ready) }
    {
    }

    [[nodiscard]] auto read(std::size_t maxBytes)
        -> core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> override
    {
        if (maxBytes == 0)
            co_return core::net::StreamRead { .bytes = {}, .end = core::net::InputEnd::More };
        // maxBytes is never the guest's to choose past a cap: the standard input pump asks at most the
        // embedder's ISOLINE_WASI_LIMIT_STDIN_REMAINDER (wasi::StandardInputSource, StandardStreams).
        while (true)
        {
            auto buffer = std::vector<std::byte>(maxBytes);
            auto length = size_t { 0 };
            auto const answer = _callbacks->read(
                _callbacks->context, reinterpret_cast<uint8_t*>(buffer.data()), buffer.size(), &length);
            switch (answer)
            {
                case ISOLINE_STDIO_READ_DATA:
                    if (length == 0 || length > buffer.size())
                        co_return std::unexpected { failure("the read callback's DATA holds no bytes") };
                    buffer.resize(length);
                    co_return core::net::StreamRead { .bytes = std::move(buffer),
                                                      .end = core::net::InputEnd::More };
                case ISOLINE_STDIO_READ_END:
                    co_return core::net::StreamRead { .bytes = {}, .end = core::net::InputEnd::Reached };
                case ISOLINE_STDIO_READ_WOULD_BLOCK: co_await _ready->next(); continue;
                default: co_return std::unexpected { failure("the read callback failed") };
            }
        }
    }

  private:
    [[nodiscard]] static auto failure(std::string_view what) -> core::net::NetError
    {
        return core::net::NetError { .code = core::net::NetErrorCode::SystemError,
                                     .systemCode = 0,
                                     .context = std::string { what } };
    }

    std::shared_ptr<detail::StdioCallbacks> _callbacks;
    std::shared_ptr<isoline::wasi::ProgressSignal> _ready;
};

/// An output of the embedder's write callback (ISOLINE_STDIO_CALLBACK), on the host's loop.
class CallbackOutput final: public core::net::IOutputStream
{
  public:
    CallbackOutput(std::shared_ptr<detail::StdioCallbacks> callbacks, isoline_stdio_stream_t stream) noexcept:
        _callbacks { std::move(callbacks) }, _stream { stream }
    {
    }

    [[nodiscard]] auto write(std::vector<std::byte> bytes)
        -> core::async::Task<std::expected<std::size_t, core::net::NetError>> override
    {
        _callbacks->write(
            _callbacks->context, _stream, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size());
        co_return bytes.size();
    }

  private:
    std::shared_ptr<detail::StdioCallbacks> _callbacks;
    isoline_stdio_stream_t _stream;
};

/// The standard streams of @p options over @p loop and @p blocking, and which of them are terminals.
auto standardStreamsOf(isoline_wasi_options_t const& options,
                       core::net::EventLoop& loop,
                       core::async::IExecutor& blocking,
                       std::shared_ptr<isoline::wasi::ProgressSignal> const& ready)
    -> std::pair<core::net::StandardStreams, isoline::wasi::TerminalPresence>
{
    auto const inherits =
        std::ranges::any_of(options.stdio, [](auto mode) { return mode == ISOLINE_STDIO_INHERIT; });
    auto const handles = core::net::processStandardHandles();
    auto process =
        inherits ? core::net::openStandardStreams(loop, blocking, handles) : core::net::StandardStreams {};
    auto const isCallback = [&](isoline_stdio_stream_t stream) {
        return options.stdio[stream] == ISOLINE_STDIO_CALLBACK && options.callbacks != nullptr;
    };
    auto const isTerminal = [](core::platform::NativeHandle handle) {
        return core::platform::isTerminal(handle) ? isoline::wasi::Terminal::Present
                                                  : isoline::wasi::Terminal::Absent;
    };
    auto streams = core::net::StandardStreams {};
    auto terminals = isoline::wasi::TerminalPresence {};
    if (options.stdio[ISOLINE_STDIO_INPUT] == ISOLINE_STDIO_INHERIT)
    {
        streams.input = std::move(process.input);
        terminals.input = isTerminal(handles.input);
    }
    else if (isCallback(ISOLINE_STDIO_INPUT) && options.callbacks->read != nullptr)
        streams.input = std::make_unique<CallbackInput>(options.callbacks, ready);
    else
        streams.input = std::make_unique<NullInput>();
    auto const outputOf =
        [&](isoline_stdio_stream_t stream,
            std::unique_ptr<core::net::IOutputStream>& inherited,
            core::platform::NativeHandle handle,
            isoline::wasi::Terminal& terminal) -> std::unique_ptr<core::net::IOutputStream> {
        if (options.stdio[stream] == ISOLINE_STDIO_INHERIT)
        {
            terminal = isTerminal(handle);
            return std::move(inherited);
        }
        if (isCallback(stream) && options.callbacks->write != nullptr)
            return std::make_unique<CallbackOutput>(options.callbacks, stream);
        return std::make_unique<NullOutput>();
    };
    streams.output = outputOf(ISOLINE_STDIO_OUTPUT, process.output, handles.output, terminals.output);
    streams.error = outputOf(ISOLINE_STDIO_ERROR, process.error, handles.error, terminals.error);
    return { std::move(streams), terminals };
}

/// A WASI store's waker: wakes its host's loop, then the embedder's own wake callback, if it gave one.
class WasiStoreWaker final: public componentApi::IStoreWaker
{
  public:
    WasiStoreWaker(std::shared_ptr<detail::LoopWake> loop,
                   std::shared_ptr<componentApi::IStoreWaker> embedder) noexcept:
        _loop { std::move(loop) }, _embedder { std::move(embedder) }
    {
    }

    void wake() noexcept override
    {
        _loop->wake();
        if (_embedder != nullptr)
            _embedder->wake();
    }

  private:
    std::shared_ptr<detail::LoopWake> _loop;
    std::shared_ptr<componentApi::IStoreWaker> _embedder;
};

/// How long a host's end waits for the tasks its stores left on its loop.
constexpr auto HostDrainDeadline = std::chrono::seconds { 5 };

/// The longest a drive waits on the host's loop before it looks at the store's interrupt again.
constexpr auto InterruptSlice = std::chrono::milliseconds { 10 };

/// How many guest threads a drive resumes in a row before the host's loop gets a turn.
constexpr auto RunsPerLoopTurn = 64;

} // namespace

namespace isoline::c::detail
{

/// Resumes the blocking work @p parked, a coroutine that may go on on another thread: a switch site
/// (scripts/check-thread-local.py), never inlined, so that no caller's thread-affine state is live across it.
ISOLINE_FIBER_SWITCH_SITE void runParked(core::async::detail::Parked parked) noexcept
{
    parked.resume();
}

void CallbackBlockingExecutor::submit(std::coroutine_handle<> handle)
{
    submit(core::async::ParkedWork { .resume = handle, .abandon = {} });
}

void CallbackBlockingExecutor::submit(core::async::ParkedWork work)
{
    submit(std::move(work), nullptr);
}

void CallbackBlockingExecutor::submit(core::async::ParkedWork work, std::shared_ptr<BlockingGate> gate)
{
    auto item = std::make_unique<isoline_blocking_work_t>();
    if (gate == nullptr)
        item->work = std::move(work);
    else if (auto const ticket = gate->admit(work))
    {
        item->gate = std::move(gate);
        item->ticket = *ticket;
    }
    else
    {
        // The host ends, and runs its chains dry on its own thread: so does this work, which no embedder
        // would run any more.
        runParked(core::async::detail::Parked { std::move(work) });
        return;
    }
    _submit(_context, item.release());
}

auto WasiHostState::create(isoline_wasi_options_t const& options)
    -> std::expected<std::shared_ptr<WasiHostState>, isoline_error_t*>
{
    auto loop = std::make_unique<core::net::PlatformLoop>();
    auto gated =
        options.executor != nullptr ? std::make_shared<GatedBlockingExecutor>(options.executor) : nullptr;
    auto blocking =
        gated != nullptr
            ? wasi::BlockingExecutor::create(std::ref<core::async::IExecutor>(*gated))
            : wasi::BlockingExecutor::create(wasi::BlockingPool { .threads = options.blockingThreads });
    if (!blocking)
        return std::unexpected { newError(
            ISOLINE_ERROR_WASI_SETUP,
            0,
            std::format("a blocking pool of {} threads is too small: at least {}",
                        blocking.error().given,
                        blocking.error().minimum)) };
    auto host = std::make_shared<WasiHostState>(
        Key {}, options, std::move(loop), std::move(gated), std::move(*blocking));
    auto [streams, terminals] =
        standardStreamsOf(options, *host->_loop, host->_blocking->executor(), host->_inputReady);
    auto native = wasi::makeNativeWasiServices(
        *host->_loop,
        host->_blocking->executor(),
        std::move(streams),
        terminals,
        wasi::NativeNetworkOptions { .policy = networkPolicyOf(options),
                                     .maxInFlightLookups = options.limits.maxInFlightLookups });
    if (!native)
        return std::unexpected { setupError(native.error()) };
    host->_native = std::move(*native);
    host->_host.emplace(host->_native->services(), options.limits);
    if (options.tlsTrust != ISOLINE_TLS_TRUST_NONE && wasi::http::hasTls())
    {
        // uncovered-begin(no-tls-in-coverage)
        auto const files = core::platform::NativeFileSystem {};
        auto const environment = core::LiveEnvironment {};
        auto made = host->_loop->blockOn(wasi::http::makeClientTls(
            wasi::http::TlsSettings { .trust = options.tlsTrust == ISOLINE_TLS_TRUST_FILE
                                                   ? wasi::http::TrustSource::PemFile
                                                   : wasi::http::TrustSource::System,
                                      .pemFile = options.tlsBundle },
            wasi::http::TlsServices { .files = files,
                                      .environment = environment,
                                      .home = *host->_loop,
                                      .blocking = host->_blocking->executor() }));
        if (!made)
            return std::unexpected { newError(
                ISOLINE_ERROR_WASI_SETUP, 0, std::format("cannot trust outgoing https: {}", made.error())) };
        host->_tls = std::move(*made);
        // uncovered-end(no-tls-in-coverage)
    }
    host->_network = std::make_unique<wasi::http::ComponentNetwork>(
        *host->_loop, host->_native->services().resolver, networkPolicyOf(options), host->_tls);
    host->_http.emplace(*host->_host, host->_network->services());
    return host;
}

auto networkPolicyOf(isoline_wasi_options_t const& options) -> wasi::policy::NetworkPolicy
{
    if (options.rules.empty() && options.lookups.empty())
        return wasi::policy::NetworkPolicy::denyAll();
    return wasi::policy::NetworkPolicy { options.rules, options.lookups };
}

WasiHostState::WasiHostState(Key /*key*/,
                             isoline_wasi_options_t const& options,
                             std::unique_ptr<core::net::PlatformLoop> loop,
                             std::shared_ptr<GatedBlockingExecutor> gatedExecutor,
                             std::unique_ptr<wasi::BlockingExecutor> blocking):
    _callbacks { options.callbacks },
    _embedderExecutor { options.executor },
    _gatedExecutor { std::move(gatedExecutor) },
    _loop { std::move(loop) },
    _loopWake { std::make_shared<LoopWake>(_loop->backend()) },
    _inputReady { std::make_shared<wasi::ProgressSignal>(*_loop) },
    _blocking { std::move(blocking) }
{
}

WasiHostState::~WasiHostState()
{
    _loopWake->close();
    // The pumps its stores spawned end once the stores are gone, and must before the services they use.
    auto const deadline = std::chrono::steady_clock::now() + HostDrainDeadline;
    while (_loop->spawnedCount() > 0 && std::chrono::steady_clock::now() < deadline)
        std::ignore = _loop->runOnce(std::chrono::milliseconds { 1 });
    // Work the embedder still holds does nothing from now on; work it runs now ends first, and what it has
    // not run yet runs here, so that the chains waiting for it end.
    if (_gatedExecutor != nullptr)
        for (auto& parked: _gatedExecutor->gate().close())
            runParked(std::move(parked));
    // The pool's work in flight, and what is queued for it, runs to its end; the call chains it resumes come
    // back to the loop, which runs them dry (a blocking call they make now runs here), so that they end, and
    // let go of what they hold, while the services they use live. Left parked, nobody would free them.
    _blocking->finish();
    // Bounded as the drain above is: a chain still running at the deadline is left suspended, never resumed
    // and never freed under itself, and what it holds is leaked with it rather than freed while it uses it.
    auto const dryBy = std::chrono::steady_clock::now() + HostDrainDeadline;
    while (std::chrono::steady_clock::now() < dryBy)
        if (_loop->runOnce(std::chrono::milliseconds { 1 }).idle)
            break;
}

void WasiHostState::inputReady()
{
    _loop->post([ready = std::weak_ptr { _inputReady }] {
        if (auto const signal = ready.lock())
            signal->wake();
    });
}

auto WasiHostState::claim() noexcept -> DriveClaim
{
    auto expected = std::thread::id {};
    auto const self = std::this_thread::get_id();
    if (_driver.compare_exchange_strong(expected, self, std::memory_order_acq_rel))
        return DriveClaim::Claimed;
    return expected == self ? DriveClaim::Here : DriveClaim::Elsewhere;
}

auto WasiHostState::isDrivenElsewhere() const noexcept -> bool
{
    auto const driver = _driver.load(std::memory_order_acquire);
    return (driver != std::thread::id {} && driver != std::this_thread::get_id())
           || wasi::storeThreadOf(*_loop) == wasi::StoreThread::OffLoopThread;
}

auto ComponentStoreContext::isDrivenElsewhere() const noexcept -> bool
{
    return _wasiHost != nullptr && _wasiHost->isDrivenElsewhere();
}

auto drivenElsewhereError() noexcept -> isoline_error_t*
{
    return newError(
        ISOLINE_ERROR_REENTRANT_CALL,
        0,
        "another thread drives the store's WASI host: a WASI store runs on its host's loop thread only");
}

} // namespace isoline::c::detail

// --- grants -------------------------------------------------------------------

isoline_error_t* ISOLINE_CALL isoline_wasi_grants_new(isoline_wasi_grants_t** outGrants) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outGrants == nullptr)
                return invalid("isoline_wasi_grants_new: the out pointer is NULL");
            *outGrants = std::make_unique<isoline_wasi_grants_t>().release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_wasi_grants_delete(isoline_wasi_grants_t* grants) noexcept
{
    std::unique_ptr<isoline_wasi_grants_t> { grants }.reset();
}

isoline_error_t* ISOLINE_CALL isoline_wasi_grants_add_argument(isoline_wasi_grants_t* grants,
                                                               char const* text,
                                                               size_t length) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (grants == nullptr || (text == nullptr && length != 0))
                return invalid("isoline_wasi_grants_add_argument: an argument is NULL");
            auto argument = utf8Of(text, length);
            if (!argument)
                return invalid("an argument is not UTF-8");
            grants->grants.arguments.push_back(std::move(*argument));
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_wasi_grants_add_environment(isoline_wasi_grants_t* grants,
                                                                  char const* name,
                                                                  size_t nameLength,
                                                                  char const* value,
                                                                  size_t valueLength) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (grants == nullptr || name == nullptr || (value == nullptr && valueLength != 0))
                return invalid("isoline_wasi_grants_add_environment: an argument is NULL");
            auto variableName = utf8Of(name, nameLength);
            auto variableValue = utf8Of(value, valueLength);
            if (!variableName || !variableValue)
                return invalid("an environment variable is not UTF-8");
            if (variableName->empty() || variableName->contains('='))
                return invalid("an environment variable's name is empty or holds '='");
            grants->grants.environment.push_back(isoline::wasi::EnvironmentVariable {
                .name = std::move(*variableName), .value = std::move(*variableValue) });
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_wasi_grants_add_directory(isoline_wasi_grants_t* grants,
                                                                char const* hostPath,
                                                                size_t hostPathLength,
                                                                char const* guestPath,
                                                                size_t guestPathLength,
                                                                isoline_directory_access_t access) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (grants == nullptr || hostPath == nullptr || guestPath == nullptr)
                return invalid("isoline_wasi_grants_add_directory: an argument is NULL");
            if (access != ISOLINE_DIRECTORY_READ_ONLY && access != ISOLINE_DIRECTORY_READ_WRITE)
                return invalid("no directory access has that number");
            auto host = utf8Of(hostPath, hostPathLength);
            auto guest = utf8Of(guestPath, guestPathLength);
            if (!host || !guest)
                return invalid("a directory grant's path is not UTF-8");
            if (host->empty() || guest->empty())
                return invalid("a directory grant's path is empty");
            grants->grants.directories.push_back(isoline::wasi::DirectoryGrant {
                .hostDirectory = std::filesystem::path { std::u8string { host->begin(), host->end() } },
                .guestPath = std::move(*guest),
                .access = access == ISOLINE_DIRECTORY_READ_WRITE
                              ? isoline::wasi::DirectoryAccess::ReadWrite
                              : isoline::wasi::DirectoryAccess::ReadOnly });
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_wasi_grants_set_working_directory(isoline_wasi_grants_t* grants,
                                                                        char const* guestPath,
                                                                        size_t length) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (grants == nullptr || (guestPath == nullptr && length != 0))
                return invalid("isoline_wasi_grants_set_working_directory: an argument is NULL");
            auto path = utf8Of(guestPath, length);
            if (!path)
                return invalid("the working directory is not UTF-8");
            grants->grants.initialWorkingDirectory = std::move(*path);
            return nullptr;
        },
        outOfMemory);
}

// --- options ------------------------------------------------------------------

isoline_error_t* ISOLINE_CALL isoline_wasi_options_new(isoline_wasi_options_t** outOptions) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outOptions == nullptr)
                return invalid("isoline_wasi_options_new: the out pointer is NULL");
            *outOptions = std::make_unique<isoline_wasi_options_t>().release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_wasi_options_delete(isoline_wasi_options_t* options) noexcept
{
    std::unique_ptr<isoline_wasi_options_t> { options }.reset();
}

isoline_error_t* ISOLINE_CALL isoline_wasi_options_set_limit(isoline_wasi_options_t* options,
                                                             isoline_wasi_limit_t limit,
                                                             uint64_t value) noexcept
{
    if (options == nullptr)
        return invalid("isoline_wasi_options_set_limit: the options are NULL");
    auto const* const row = detail::wasiLimitRow(limit);
    if (row == nullptr)
        return detail::newError(ISOLINE_ERROR_UNKNOWN_OPTION, 0, "no WASI limit has that number");
    if (value < row->minimum || value > row->maximum)
        return invalid("the value is outside the limit's range");
    row->set(*options, value);
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_wasi_options_set_stdio_mode(isoline_wasi_options_t* options,
                                                                  isoline_stdio_stream_t stream,
                                                                  isoline_stdio_mode_t mode) noexcept
{
    if (options == nullptr)
        return invalid("isoline_wasi_options_set_stdio_mode: the options are NULL");
    if (stream > ISOLINE_STDIO_ERROR)
        return invalid("no standard stream has that number");
    if (mode > ISOLINE_STDIO_CALLBACK)
        return invalid("no standard stream mode has that number");
    options->stdio[stream] = mode;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL
isoline_wasi_options_set_stdio_callbacks(isoline_wasi_options_t* options,
                                         isoline_stdio_read_callback_t read,
                                         isoline_stdio_write_callback_t write,
                                         void* context,
                                         void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (options == nullptr)
                return invalid("isoline_wasi_options_set_stdio_callbacks: the options are NULL");
            auto callbacks = std::make_shared<detail::StdioCallbacks>(detail::StdioCallbacks {
                .read = read, .write = write, .context = context, .finalizer = std::move(finalize) });
            std::swap(options->callbacks, callbacks);
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL
isoline_wasi_options_set_blocking_executor(isoline_wasi_options_t* options,
                                           isoline_blocking_submit_callback_t submit,
                                           void* context,
                                           void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (options == nullptr)
                return invalid("isoline_wasi_options_set_blocking_executor: the options are NULL");
            auto executor = submit == nullptr ? nullptr
                                              : std::make_shared<detail::CallbackBlockingExecutor>(
                                                    submit, context, std::move(finalize));
            std::swap(options->executor, executor);
            return nullptr;
        },
        outOfMemory);
}

static_assert(static_cast<isoline_network_operation_t>(isoline::wasi::policy::NetworkOperation::Connect)
                      == ISOLINE_NETWORK_CONNECT
                  && static_cast<isoline_network_operation_t>(isoline::wasi::policy::NetworkOperation::Bind)
                         == ISOLINE_NETWORK_BIND
                  && static_cast<isoline_network_operation_t>(isoline::wasi::policy::NetworkOperation::Listen)
                         == ISOLINE_NETWORK_LISTEN,
              "the C network operations are NetworkOperation's enumerators, in order");

isoline_error_t* ISOLINE_CALL isoline_wasi_options_add_network_rule(isoline_wasi_options_t* options,
                                                                    isoline_network_operation_t operation,
                                                                    char const* rule,
                                                                    size_t length) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (options == nullptr || rule == nullptr)
                return invalid("isoline_wasi_options_add_network_rule: an argument is NULL");
            if (operation > ISOLINE_NETWORK_LISTEN)
                return invalid("no network operation has that number");
            auto parsed = isoline::wasi::policy::parseNetworkRule(
                static_cast<isoline::wasi::policy::NetworkOperation>(operation),
                std::string_view { rule, length });
            if (!parsed)
                return detail::newError(
                    ISOLINE_ERROR_NETWORK_RULE, 0, std::format("network rule refused: {}", parsed.error()));
            options->rules.push_back(*parsed);
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_wasi_options_add_lookup(isoline_wasi_options_t* options,
                                                              char const* name,
                                                              size_t length) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (options == nullptr || name == nullptr)
                return invalid("isoline_wasi_options_add_lookup: an argument is NULL");
            auto parsed = isoline::wasi::policy::parseLookupRule(std::string_view { name, length });
            if (!parsed)
                return detail::newError(
                    ISOLINE_ERROR_NETWORK_RULE, 0, std::format("lookup rule refused: {}", parsed.error()));
            options->lookups.push_back(std::move(*parsed));
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_wasi_options_set_tls_trust(isoline_wasi_options_t* options,
                                                                 isoline_tls_trust_t trust,
                                                                 char const* path,
                                                                 size_t length) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (options == nullptr)
                return invalid("isoline_wasi_options_set_tls_trust: the options are NULL");
            if (trust > ISOLINE_TLS_TRUST_FILE)
                return invalid("no TLS trust has that number");
            if (trust == ISOLINE_TLS_TRUST_FILE && (path == nullptr || length == 0))
                return invalid("a TLS trust of a file names the file");
            if (trust != ISOLINE_TLS_TRUST_NONE && !isoline::wasi::http::hasTls())
                return detail::newError(
                    ISOLINE_ERROR_WASI_SETUP, 0, "this build has no TLS: outgoing https trusts nothing");
            auto bundle = std::filesystem::path {};
            if (trust == ISOLINE_TLS_TRUST_FILE)
            {
                auto text = utf8Of(path, length);
                if (!text)
                    return invalid("the TLS trust's file is not UTF-8");
                bundle = std::filesystem::path { std::u8string { text->begin(), text->end() } };
            }
            options->tlsTrust = trust;
            options->tlsBundle = std::move(bundle);
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_blocking_work_run(isoline_blocking_work_t* work) noexcept
{
    if (work == nullptr)
        return;
    auto item = std::unique_ptr<isoline_blocking_work_t> { work };
    if (item->gate == nullptr)
    {
        // Resumed, the chain goes back to its owner: the claim is disarmed first, so nothing frees what runs.
        auto parked = core::async::detail::Parked { std::move(item->work) };
        item.reset();
        detail::runParked(std::move(parked));
        return;
    }
    auto const gate = std::move(item->gate);
    auto const ticket = item->ticket;
    item.reset();
    // Its host gone, the work is not the embedder's any more: the host ran it as it ended.
    auto parked = gate->enter(ticket);
    if (!parked)
        return;
    detail::runParked(std::move(*parked));
    gate->leave();
}

void ISOLINE_CALL isoline_blocking_work_delete(isoline_blocking_work_t* work) noexcept
{
    auto item = std::unique_ptr<isoline_blocking_work_t> { work };
    if (item != nullptr && item->gate != nullptr)
        std::ignore = item->gate->discard(item->ticket);
}

// --- the host -----------------------------------------------------------------

isoline_error_t* ISOLINE_CALL isoline_wasi_host_new(isoline_wasi_options_t const* options,
                                                    isoline_wasi_host_t** outHost) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outHost == nullptr)
                return invalid("isoline_wasi_host_new: the out pointer is NULL");
            auto const defaults = isoline_wasi_options_t {};
            auto state = detail::WasiHostState::create(options == nullptr ? defaults : *options);
            if (!state)
                return state.error();
            *outHost =
                std::make_unique<isoline_wasi_host_t>(isoline_wasi_host_t { std::move(*state) }).release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_wasi_host_delete(isoline_wasi_host_t* host) noexcept
{
    std::unique_ptr<isoline_wasi_host_t> { host }.reset();
}

isoline_error_t* ISOLINE_CALL isoline_wasi_host_define(isoline_wasi_host_t const* host,
                                                       isoline_component_linker_t* linker) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (host == nullptr || linker == nullptr)
                return invalid("isoline_wasi_host_define: an argument is NULL");
            if (linker->wasiHost != nullptr && linker->wasiHost != host->state)
                return invalid("the linker defines the WASI of another host");
            if (auto const defined = host->state->host().define(linker->linker); !defined)
                return invalid(defined.error().message());
            linker->wasiHost = host->state;
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_wasi_host_define_http(isoline_wasi_host_t const* host,
                                                            isoline_component_linker_t* linker) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (host == nullptr || linker == nullptr)
                return invalid("isoline_wasi_host_define_http: an argument is NULL");
            if (linker->wasiHost != nullptr && linker->wasiHost != host->state)
                return invalid("the linker defines the WASI of another host");
            if (auto const defined = host->state->http().define(linker->linker); !defined)
                return invalid(defined.error().message());
            linker->wasiHost = host->state;
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_wasi_host_input_ready(isoline_wasi_host_t const* host) noexcept
{
    if (host == nullptr)
        return;
    // Out of memory, the wake is lost: the embedder says so again when more input arrives.
    isoline_error_delete(detail::boundary(
        [&]() -> isoline_error_t* {
            host->state->inputReady();
            return nullptr;
        },
        outOfMemory));
}

isoline_error_t* ISOLINE_CALL
isoline_component_store_new_wasi(wasm_engine_t* engine,
                                 isoline_component_store_options_t const* options,
                                 isoline_wasi_host_t* host,
                                 isoline_wasi_grants_t const* grants,
                                 isoline_component_store_t** outStore) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || host == nullptr || outStore == nullptr)
                return invalid("isoline_component_store_new_wasi: an argument is NULL");
            auto const state = host->state;
            switch (state->claim())
            {
                case detail::WasiHostState::DriveClaim::Here: return hostReentered();
                case detail::WasiHostState::DriveClaim::Elsewhere: return detail::drivenElsewhereError();
                case detail::WasiHostState::DriveClaim::Claimed: break;
            }
            auto const drive = detail::WasiHostState::DriveScope { *state };
            auto const limits = options == nullptr ? isoline::component::ComponentLimits {} : options->limits;
            if (auto const accepted = isoline::component::checkStoreLimits(limits); !accepted)
                return invalid(accepted.error());
            auto const& wasiHost = state->host();
            auto made = state->loop().blockOn(isoline::wasi::WasiContext::create(
                wasiHost.services(),
                grants == nullptr ? isoline::wasi::Grants {} : grants->grants,
                wasiHost.limits(),
                nullptr));
            if (!made)
                return setupError(made.error());
            auto waker = std::make_shared<WasiStoreWaker>(state->loopWake(),
                                                          options == nullptr ? nullptr : options->waker);
            auto context = detail::ComponentStoreContext::create(
                engine->state, limits, std::move(waker), state, std::move(*made));
            if (!context)
                return context.error();
            *outStore =
                std::make_unique<isoline_component_store_t>(isoline_component_store_t { *std::move(context) })
                    .release();
            return nullptr;
        },
        outOfMemory);
}

namespace isoline::c::detail
{
namespace
{

    /// A command end's C constant and exit status.
    struct CommandEndRow
    {
        wasi::CommandEnd end;       ///< The end; equal to the row's index.
        isoline_command_end_t cEnd; ///< Its C constant.
        uint8_t exitCode;           ///< Its exit status, where the guest did not choose one.
    };

    /// The exit status of a trapped command (wasmtime's Unix value, on every OS).
    constexpr auto TrappedExitCode = uint8_t { 134 };

    /// The exit status of a command that ended without one of its own, as `isoline run` exits.
    constexpr auto FailedExitCode = uint8_t { 1 };

    /// Every CommandEnd, in enumerator order.
    constexpr auto CommandEndRows = std::to_array<CommandEndRow>({
        { wasi::CommandEnd::Returned, ISOLINE_COMMAND_RETURNED, 0 },
        { wasi::CommandEnd::ExitRequested, ISOLINE_COMMAND_EXIT_REQUESTED, 0 },
        { wasi::CommandEnd::Trapped, ISOLINE_COMMAND_TRAPPED, TrappedExitCode },
        { wasi::CommandEnd::HostFailure, ISOLINE_COMMAND_HOST_FAILURE, FailedExitCode },
        { wasi::CommandEnd::NoResult, ISOLINE_COMMAND_NO_RESULT, FailedExitCode },
        { wasi::CommandEnd::Stuck, ISOLINE_COMMAND_STUCK, FailedExitCode },
        // Only a drive's hook stops a run, and driveOnHost() has none: the C API has no constant for it.
        { wasi::CommandEnd::Stopped, ISOLINE_COMMAND_HOST_FAILURE, FailedExitCode },
    });
    static_assert(isoline::meta::rowsAtEnumeratorIndex<wasi::CommandEnd::Stopped>(CommandEndRows,
                                                                                  &CommandEndRow::end),
                  "CommandEndRows: one row per CommandEnd, at its enumerator's index");

} // namespace

auto commandEndOutcome(wasi::CommandEnd end) noexcept -> CommandEndOutcome
{
    auto const& row = CommandEndRows[static_cast<std::size_t>(end)];
    return CommandEndOutcome { .end = row.cEnd, .exitCode = row.exitCode };
}
} // namespace isoline::c::detail

namespace
{

/// How a drive of a call on a WASI host ended.
enum class HostDriveEnd : uint8_t
{
    Done,         ///< The call resolved.
    TimedOut,     ///< The timeout passed while the store awaited the host.
    Idle,         ///< Nothing could move the call on: the store and the loop were idle.
    Failed,       ///< A turn of the store failed (HostDrive::failure).
    StoreDeleted, ///< A callback deleted the store.
};

/// How a drive ended, and a failed turn's failure.
struct HostDrive
{
    HostDriveEnd end = HostDriveEnd::Done;                      ///< How.
    std::optional<componentApi::ComponentCallError> failure {}; ///< For Failed.
};

/// Turns @p context's store and @p state's loop in turn until @p call resolved or @p deadline passed: a store
/// awaiting the host parks in the loop until a completion wakes it (the store's waker), a host task's
/// readiness or deadline comes, or InterruptSlice passed.
auto driveOnHost(detail::WasiHostState& state,
                 detail::ComponentStoreContext& context,
                 componentApi::PendingCall const& call,
                 std::chrono::steady_clock::time_point deadline) -> HostDrive
{
    auto& loop = state.loop();
    auto runs = 0;
    while (call.state() == componentApi::PendingState::Running)
    {
        if (context.isDeleted())
            return HostDrive { .end = HostDriveEnd::StoreDeleted };
        auto const ticked = context.store().tick();
        if (!ticked)
            return HostDrive { .end = HostDriveEnd::Failed, .failure = ticked.error() };
        auto const now = std::chrono::steady_clock::now();
        switch (*ticked)
        {
            case componentApi::TickResult::Ran:
                if (++runs % RunsPerLoopTurn == 0)
                    std::ignore = loop.runOnce(std::chrono::nanoseconds { 0 });
                continue;
            case componentApi::TickResult::AwaitingHost:
                if (now >= deadline)
                    return HostDrive { .end = HostDriveEnd::TimedOut };
                std::ignore =
                    loop.runOnce(std::min<std::chrono::nanoseconds>(deadline - now, InterruptSlice));
                continue;
            case componentApi::TickResult::Idle:
                // The turn resumed no guest, but may have run the completion the call resolved with, as a
                // host function's called straight from here.
                if (call.state() == componentApi::PendingState::Running
                    && loop.runOnce(std::chrono::nanoseconds { 0 }).idle)
                    return HostDrive { .end = HostDriveEnd::Idle };
                continue;
        }
    }
    return HostDrive {};
}

/// What CommandRun calls the end @p end of a drive: a failed turn, a stuck call, or a resolved one.
constexpr auto driveStateOf(HostDriveEnd end) noexcept -> isoline::wasi::DriveState
{
    switch (end)
    {
        case HostDriveEnd::Failed: return isoline::wasi::DriveState::Failed;
        case HostDriveEnd::Idle: return isoline::wasi::DriveState::Stuck;
        case HostDriveEnd::Done:
        case HostDriveEnd::TimedOut:
        case HostDriveEnd::StoreDeleted: break;
    }
    return isoline::wasi::DriveState::Resolved;
}

/// Runs @p body as the thread driving @p state, entered into @p context's store, the thread prepared for its
/// engine: refused from inside the store or a callback of the host's loop, and while another thread drives
/// the host.
template <typename Body>
auto enterHost(detail::WasiHostState& state, detail::ComponentStoreContext& context, Body const& body)
    -> isoline_error_t*
{
    if (detail::reentryOutcome(detail::Reentry::WasiHost) == detail::ReentryOutcome::Refused
        && (context.isRunning() || state.isDrivenHere()))
        return hostReentered();
    switch (state.claim())
    {
        case detail::WasiHostState::DriveClaim::Here: return hostReentered();
        case detail::WasiHostState::DriveClaim::Elsewhere: return detail::drivenElsewhereError();
        case detail::WasiHostState::DriveClaim::Claimed: break;
    }
    auto const drive = detail::WasiHostState::DriveScope { state };
    auto const thread = context.engine().engine.prepareThread();
    if (!thread)
        return detail::makeError(thread.error());
    auto const scope = detail::ComponentStoreContext::EntryScope { context };
    return body();
}

/// The context of @p store when @p state serves it.
/// @return It; or STORE_DELETED, or FOREIGN_STORE for a store of another host or none.
auto servedContext(detail::WasiHostState const& state, isoline_component_store_t const& store)
    -> std::expected<std::shared_ptr<detail::ComponentStoreContext>, isoline_error_t*>
{
    auto context = detail::lockContext(store.context);
    if (!context)
        return std::unexpected { detail::newError(
            ISOLINE_ERROR_STORE_DELETED, 0, "the component store is deleted") };
    if (context->wasiHost().get() != &state)
        return std::unexpected { detail::newError(
            ISOLINE_ERROR_FOREIGN_STORE, 0, "the component store is not one this WASI host serves") };
    return context;
}

/// The least struct_size of an isoline_command_outcome_t: struct_size and end.
constexpr auto MinimumOutcomeSize = offsetof(isoline_command_outcome_t, end) + sizeof(isoline_command_end_t);

/// The largest struct_size of an isoline_command_outcome_t the library accepts.
constexpr auto MaximumOutcomeSize = std::size_t { 4096 };

/// Writes @p end and @p exitCode to @p out, each only where its struct_size holds it whole, and zeroes the
/// bytes past the library's fields.
void writeOutcome(isoline_command_outcome_t* out, isoline_command_end_t end, uint8_t exitCode) noexcept
{
    auto const size = out->struct_size;
    auto* const bytes = reinterpret_cast<std::byte*>(out);
    std::memcpy(bytes + offsetof(isoline_command_outcome_t, end), &end, sizeof end);
    if (size >= offsetof(isoline_command_outcome_t, exit_code) + sizeof exitCode)
        std::memcpy(bytes + offsetof(isoline_command_outcome_t, exit_code), &exitCode, sizeof exitCode);
    auto const known = std::min(size, sizeof(isoline_command_outcome_t));
    auto const written = offsetof(isoline_command_outcome_t, reserved);
    if (known > written)
        std::memset(bytes + written, 0, known - written);
    if (size > sizeof(isoline_command_outcome_t))
        std::memset(bytes + sizeof(isoline_command_outcome_t), 0, size - sizeof(isoline_command_outcome_t));
}

} // namespace

isoline_error_t* ISOLINE_CALL isoline_wasi_host_run_until(isoline_wasi_host_t* host,
                                                          isoline_component_store_t* store,
                                                          isoline_call_t const* call,
                                                          uint64_t timeoutNanoseconds,
                                                          isoline_run_outcome_t* outOutcome) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (host == nullptr || store == nullptr || call == nullptr || outOutcome == nullptr)
                return invalid("isoline_wasi_host_run_until: an argument is NULL");
            // Held for the whole drive: a callback that deletes the store or the host defers its end.
            auto const state = host->state;
            auto const context = servedContext(*state, *store);
            if (!context)
                return context.error();
            if (call->context.lock() != *context)
                return detail::newError(ISOLINE_ERROR_FOREIGN_STORE, 0, "the call is not one of this store");
            return enterHost(*state, **context, [&]() -> isoline_error_t* {
                auto const deadline = std::chrono::steady_clock::now() + durationOf(timeoutNanoseconds);
                auto const drive = driveOnHost(*state, **context, call->pending, deadline);
                switch (drive.end)
                {
                    case HostDriveEnd::Done: *outOutcome = ISOLINE_RUN_DONE; return nullptr;
                    case HostDriveEnd::TimedOut: *outOutcome = ISOLINE_RUN_TIMED_OUT; return nullptr;
                    case HostDriveEnd::Idle: *outOutcome = ISOLINE_RUN_IDLE; return nullptr;
                    case HostDriveEnd::Failed: return detail::endOfCall(**context, *drive.failure, nullptr);
                    case HostDriveEnd::StoreDeleted: break;
                }
                return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the component store is deleted");
            });
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_wasi_run_command(isoline_wasi_host_t* host,
                                                       isoline_component_store_t* store,
                                                       isoline_component_instance_t const* instance,
                                                       uint64_t timeoutNanoseconds,
                                                       isoline_command_outcome_t* outOutcome,
                                                       wasm_trap_t** outTrap) noexcept
{
    if (outTrap != nullptr)
        *outTrap = nullptr;
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (host == nullptr || store == nullptr || instance == nullptr || outOutcome == nullptr)
                return invalid("isoline_wasi_run_command: an argument is NULL");
            if (outOutcome->struct_size < MinimumOutcomeSize || outOutcome->struct_size > MaximumOutcomeSize)
                return invalid("the isoline_command_outcome_t's struct_size is below 9 or above 4096");
            auto const state = host->state;
            auto const context = servedContext(*state, *store);
            if (!context)
                return context.error();
            if (instance->context.lock() != *context)
                return detail::newError(
                    ISOLINE_ERROR_FOREIGN_STORE, 0, "the instance is not one of this store");
            return enterHost(*state, **context, [&]() -> isoline_error_t* {
                auto const notACommand = [](std::string_view why) {
                    return detail::newError(ISOLINE_ERROR_NOT_A_COMMAND,
                                            0,
                                            std::format("not a wasi:cli/command component: {} {}",
                                                        isoline::wasi::CommandRunExport,
                                                        why));
                };
                auto const function = instance->instance.function(isoline::wasi::CommandRunExport);
                if (!function || !*function)
                    return notACommand("is not exported");
                auto arguments = instance->instance.argumentsFor(**function);
                if (!arguments)
                    return notACommand("cannot be called");
                auto const built = arguments->finish();
                if (!built)
                    return notACommand("takes arguments");
                auto* const embedder = (*context)->store().embedderState();
                auto const* const wasi =
                    embedder == nullptr
                        ? nullptr
                        : dynamic_cast<isoline::wasi::WasiContext const*>(embedder->wrapped());
                auto const exitRequest = [wasi] {
                    return wasi == nullptr ? std::nullopt : wasi->exitRequest();
                };
                auto outcome = isoline::wasi::CommandOutcome {};
                auto pending = (*context)->store().callAsync(**function, *built);
                if (!pending)
                    outcome = isoline::wasi::failedCommandOutcome(pending.error(), exitRequest());
                else
                {
                    auto const deadline = std::chrono::steady_clock::now() + durationOf(timeoutNanoseconds);
                    auto const drive = driveOnHost(*state, **context, *pending, deadline);
                    switch (drive.end)
                    {
                        case HostDriveEnd::TimedOut:
                            writeOutcome(outOutcome, ISOLINE_COMMAND_TIMED_OUT, 0);
                            return nullptr;
                        case HostDriveEnd::StoreDeleted:
                            return detail::newError(
                                ISOLINE_ERROR_STORE_DELETED, 0, "the component store is deleted");
                        case HostDriveEnd::Done:
                        case HostDriveEnd::Idle:
                        case HostDriveEnd::Failed: break;
                    }
                    auto const end = isoline::wasi::DriveEnd { .state = driveStateOf(drive.end),
                                                               .failure = drive.failure };
                    outcome = isoline::wasi::commandOutcomeOf(end, *pending, exitRequest());
                }
                auto const& row = detail::CommandEndRows[static_cast<std::size_t>(outcome.end)];
                auto const guestChose = outcome.end == isoline::wasi::CommandEnd::Returned
                                        || outcome.end == isoline::wasi::CommandEnd::ExitRequested;
                writeOutcome(outOutcome, row.cEnd, guestChose ? outcome.exitCode : row.exitCode);
                if (outcome.failure && outTrap != nullptr)
                    // The call's trap, or the error a refusal of it is (no trap to take).
                    return detail::endOfCall(**context, *outcome.failure, outTrap);
                return nullptr;
            });
        },
        outOfMemory);
}
