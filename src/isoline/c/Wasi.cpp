// SPDX-License-Identifier: Apache-2.0
//
// wasi.h (plan P17b Task 10): grants, options, the WASI host and its stores, driven on the host's own loop.
#include <isoline/c/detail/Wasi.hpp>

#include <core/async/Task.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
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
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/WasiContext.hpp>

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
    _submit(_context,
            std::make_unique<isoline_blocking_work_t>(isoline_blocking_work_t { std::move(work) }).release());
}

auto WasiHostState::create(isoline_wasi_options_t const& options)
    -> std::expected<std::shared_ptr<WasiHostState>, isoline_error_t*>
{
    auto loop = std::make_unique<core::net::PlatformLoop>();
    auto blocking =
        options.executor != nullptr
            ? wasi::BlockingExecutor::create(std::ref<core::async::IExecutor>(*options.executor))
            : wasi::BlockingExecutor::create(wasi::BlockingPool { .threads = options.blockingThreads });
    if (!blocking)
        return std::unexpected { newError(
            ISOLINE_ERROR_WASI_SETUP,
            0,
            std::format("a blocking pool of {} threads is too small: at least {}",
                        blocking.error().given,
                        blocking.error().minimum)) };
    auto host = std::make_shared<WasiHostState>(Key {}, options, std::move(loop), std::move(*blocking));
    auto [streams, terminals] =
        standardStreamsOf(options, *host->_loop, host->_blocking->executor(), host->_inputReady);
    auto native = wasi::makeNativeWasiServices(
        *host->_loop,
        host->_blocking->executor(),
        std::move(streams),
        terminals,
        wasi::NativeNetworkOptions { .maxInFlightLookups = options.limits.maxInFlightLookups });
    if (!native)
        return std::unexpected { setupError(native.error()) };
    host->_native = std::move(*native);
    host->_host.emplace(host->_native->services(), options.limits);
    return host;
}

WasiHostState::WasiHostState(Key /*key*/,
                             isoline_wasi_options_t const& options,
                             std::unique_ptr<core::net::PlatformLoop> loop,
                             std::unique_ptr<wasi::BlockingExecutor> blocking):
    _callbacks { options.callbacks },
    _embedderExecutor { options.executor },
    _loop { std::move(loop) },
    _loopWake { std::make_shared<LoopWake>(_loop->backend()) },
    _blocking { std::move(blocking) },
    _inputReady { std::make_shared<wasi::ProgressSignal>(*_loop) }
{
}

WasiHostState::~WasiHostState()
{
    _loopWake->close();
    // The pumps its stores spawned end once the stores are gone, and must before the services they use.
    auto const deadline = std::chrono::steady_clock::now() + HostDrainDeadline;
    while (_loop->spawnedCount() > 0 && std::chrono::steady_clock::now() < deadline)
        std::ignore = _loop->runOnce(std::chrono::milliseconds { 1 });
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

void ISOLINE_CALL isoline_blocking_work_run(isoline_blocking_work_t* work) noexcept
{
    if (work == nullptr)
        return;
    // Resumed, the chain goes back to its owner: the claim is disarmed first, so nothing frees what runs.
    auto parked = core::async::detail::Parked { std::move(work->work) };
    std::unique_ptr<isoline_blocking_work_t> { work }.reset();
    detail::runParked(std::move(parked));
}

void ISOLINE_CALL isoline_blocking_work_delete(isoline_blocking_work_t* work) noexcept
{
    std::unique_ptr<isoline_blocking_work_t> { work }.reset();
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
            if (auto const defined = host->state->host().define(linker->linker); !defined)
                return invalid(defined.error().message());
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
            auto const context = detail::lockContext(store->context);
            if (!context)
                return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the component store is deleted");
            if (context->wasiHost() != state)
                return detail::newError(
                    ISOLINE_ERROR_FOREIGN_STORE, 0, "the component store is not one this WASI host serves");
            if (call->context.lock() != context)
                return detail::newError(ISOLINE_ERROR_FOREIGN_STORE, 0, "the call is not one of this store");
            if (detail::reentryOutcome(detail::Reentry::WasiHost) == detail::ReentryOutcome::Refused
                && (context->isRunning() || state->isDrivenHere()))
                return hostReentered();
            switch (state->claim())
            {
                case detail::WasiHostState::DriveClaim::Here: return hostReentered();
                case detail::WasiHostState::DriveClaim::Elsewhere: return detail::drivenElsewhereError();
                case detail::WasiHostState::DriveClaim::Claimed: break;
            }
            auto const drive = detail::WasiHostState::DriveScope { *state };
            auto const thread = context->engine().engine.prepareThread();
            if (!thread)
                return detail::makeError(thread.error());
            auto const scope = detail::ComponentStoreContext::EntryScope { *context };
            auto& loop = state->loop();
            auto const deadline = std::chrono::steady_clock::now() + durationOf(timeoutNanoseconds);
            auto runs = 0;
            while (call->pending.state() == componentApi::PendingState::Running)
            {
                if (context->isDeleted())
                    return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the component store is deleted");
                auto const ticked = context->store().tick();
                if (!ticked)
                    return detail::endOfCall(*context, ticked.error(), nullptr);
                auto const now = std::chrono::steady_clock::now();
                switch (*ticked)
                {
                    case componentApi::TickResult::Ran:
                        if (++runs % RunsPerLoopTurn == 0)
                            std::ignore = loop.runOnce(std::chrono::nanoseconds { 0 });
                        continue;
                    case componentApi::TickResult::AwaitingHost:
                        if (now >= deadline)
                        {
                            *outOutcome = ISOLINE_RUN_TIMED_OUT;
                            return nullptr;
                        }
                        // Ends early when a completion wakes the loop (the store's waker), or a host task's
                        // readiness or deadline comes; an interrupt is seen within the slice.
                        std::ignore =
                            loop.runOnce(std::min<std::chrono::nanoseconds>(deadline - now, InterruptSlice));
                        continue;
                    case componentApi::TickResult::Idle: {
                        auto const turned = loop.runOnce(std::chrono::nanoseconds { 0 });
                        if (turned.idle)
                        {
                            *outOutcome = ISOLINE_RUN_IDLE;
                            return nullptr;
                        }
                        continue;
                    }
                }
            }
            *outOutcome = ISOLINE_RUN_DONE;
            return nullptr;
        },
        outOfMemory);
}
