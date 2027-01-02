// SPDX-License-Identifier: Apache-2.0
//
// What wasi.h's grants, options and hosts are (plan P17b Task 10): a host owns its event loop, its blocking
// executor (a pool of the library's, or the embedder's) and the native services over them; each store it
// serves holds it, so it lives while they do.
#pragma once

#include <core/async/IExecutor.hpp>
#include <core/async/ParkedWork.hpp>
#include <core/net/PlatformLoop.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/wasi.h>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/BlockingExecutor.hpp>
#include <isoline/wasi/CommandRun.hpp>
#include <isoline/wasi/Grants.hpp>
#include <isoline/wasi/NativeWasiServices.hpp>
#include <isoline/wasi/StandardStreams.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/http/ComponentNetwork.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::c::detail
{

/// How a command's end reaches C: its constant, and the exit status where the guest chose none.
struct CommandEndOutcome
{
    isoline_command_end_t end; ///< The ISOLINE_COMMAND_ constant.
    uint8_t exitCode;          ///< The exit status where the guest did not choose one.
};

/// The C outcome of @p end (CommandEndRows).
/// @return Its constant and exit status.
[[nodiscard]] auto commandEndOutcome(wasi::CommandEnd end) noexcept -> CommandEndOutcome;

/// Resumes the blocking work @p parked, which an embedder's executor runs (isoline_blocking_work_run()): a
/// fiber switch site (scripts/check-thread-local.py), as the coroutine may go on on another thread.
/// @param parked The work, its claim disarmed.
void runParked(core::async::detail::Parked parked) noexcept;

/// The standard streams' callbacks (wasi.h), shared by the options and every host made with them: the context
/// is finalized once the last lets go.
struct StdioCallbacks
{
    isoline_stdio_read_callback_t read;   ///< Reads standard input; null for an input that ends at once.
    isoline_stdio_write_callback_t write; ///< Takes standard output and error; null drops them.
    void* context;                        ///< What they are called with.
    Finalizer finalizer;                  ///< Finalizes the context last.
};

/// Whether blocking work an embedder holds may still run: open while its WASI host lives. It keeps the work
/// itself, so that the host can take back what the embedder has not run yet. The host closes it as it ends:
/// it waits for the work running then and takes the rest, which it runs on its own thread, as its own pool
/// runs what is queued at its end; work the embedder runs later does nothing (wasi.h). Left unrun, a
/// call's chain would never end, and nobody would free it.
class BlockingGate
{
  public:
    /// A piece of work the gate keeps.
    using Ticket = uint64_t;

    /// Keeps @p work until it runs, is let go of, or the host ends, unless the gate is closed.
    /// @return Its ticket; none, @p work untouched, when the gate is closed. Throws std::bad_alloc.
    [[nodiscard]] auto admit(core::async::ParkedWork& work) -> std::optional<Ticket>
    {
        auto const lock = std::scoped_lock { _mutex };
        if (_state == State::Closed)
            return std::nullopt;
        auto const ticket = _nextTicket++;
        _kept.emplace(ticket, std::move(work));
        return ticket;
    }

    /// Lets the work of @p ticket in, unless the host took it as it ended.
    /// @return The work to run, after which leave() follows; none when it is not the embedder's to run.
    [[nodiscard]] auto enter(Ticket ticket) -> std::optional<core::async::detail::Parked>
    {
        auto const lock = std::scoped_lock { _mutex };
        auto const kept = _kept.find(ticket);
        if (kept == _kept.end())
            return std::nullopt;
        auto parked = core::async::detail::Parked { std::move(kept->second) };
        _kept.erase(kept);
        ++_running;
        return parked;
    }

    /// Lets out the work enter() let in.
    void leave()
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            --_running;
        }
        _left.notify_all();
    }

    /// The embedder lets the work of @p ticket go unrun.
    /// @return It, for the caller to drop outside the lock; none when the host took it.
    [[nodiscard]] auto discard(Ticket ticket) -> std::optional<core::async::detail::Parked>
    {
        auto const lock = std::scoped_lock { _mutex };
        auto const kept = _kept.find(ticket);
        if (kept == _kept.end())
            return std::nullopt;
        auto parked = core::async::detail::Parked { std::move(kept->second) };
        _kept.erase(kept);
        return parked;
    }

    /// Lets no more work in, waits for the work running, and takes what the embedder has not run.
    /// @return The work kept, for the host to run. Throws std::bad_alloc.
    [[nodiscard]] auto close() -> std::vector<core::async::detail::Parked>
    {
        auto lock = std::unique_lock { _mutex };
        _state = State::Closed;
        _left.wait(lock, [this] { return _running == 0; });
        auto taken = std::vector<core::async::detail::Parked> {};
        taken.reserve(_kept.size());
        for (auto& work: _kept | std::views::values)
            taken.emplace_back(std::move(work));
        _kept.clear();
        return taken;
    }

  private:
    /// Whether work may enter.
    enum class State : uint8_t
    {
        Open,
        Closed,
    };

    std::mutex _mutex;
    std::condition_variable _left;
    State _state = State::Open;
    std::size_t _running = 0;                                     ///< The work entered and not yet left.
    Ticket _nextTicket = 0;                                       ///< The next admit()'s.
    std::unordered_map<Ticket, core::async::ParkedWork> _kept {}; ///< The work not yet run nor let go of.
};

/// The embedder's executor of the blocking calls (isoline_wasi_options_set_blocking_executor()), shared by
/// the options and every host made with them.
class CallbackBlockingExecutor final: public core::async::IExecutor
{
  public:
    /// @param submit The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackBlockingExecutor(isoline_blocking_submit_callback_t submit,
                             void* context,
                             Finalizer finalizer) noexcept:
        _submit { submit }, _context { context }, _finalizer { std::move(finalizer) }
    {
    }

    /// Hands @p handle to the embedder. Throws std::bad_alloc.
    void submit(std::coroutine_handle<> handle) override;

    /// Hands @p work to the embedder. Throws std::bad_alloc.
    void submit(core::async::ParkedWork work) override;

    /// Hands @p work to the embedder, to run while @p gate lets it; once @p gate is closed, runs it on the
    /// calling thread, as a stopped pool does. Throws std::bad_alloc.
    void submit(core::async::ParkedWork work, std::shared_ptr<BlockingGate> gate);

  private:
    isoline_blocking_submit_callback_t _submit; ///< The C callback.
    void* _context;                             ///< What it is called with.
    Finalizer _finalizer;                       ///< Finalizes the context last.
};

/// The embedder's executor as one WASI host submits to it: each piece of work goes through the host's gate.
class GatedBlockingExecutor final: public core::async::IExecutor
{
  public:
    /// @param target The embedder's executor; not null.
    explicit GatedBlockingExecutor(std::shared_ptr<CallbackBlockingExecutor> target):
        _target { std::move(target) }, _gate { std::make_shared<BlockingGate>() }
    {
    }

    /// Hands @p handle to the embedder. Throws std::bad_alloc.
    void submit(std::coroutine_handle<> handle) override
    {
        submit(core::async::ParkedWork { .resume = handle, .abandon = {} });
    }

    /// Hands @p work to the embedder. Throws std::bad_alloc.
    void submit(core::async::ParkedWork work) override { _target->submit(std::move(work), _gate); }

    /// @return The gate the host closes as it ends.
    [[nodiscard]] auto gate() const noexcept -> BlockingGate& { return *_gate; }

  private:
    std::shared_ptr<CallbackBlockingExecutor> _target; ///< The embedder's executor.
    std::shared_ptr<BlockingGate> _gate;               ///< Open while the host lives.
};

/// What a WASI host keeps of the store wakers made for its stores: the loop's backend to wake, until the host
/// ends. A store's waker may outlive the host (a completion queue the host's last store left), so it wakes
/// through this, never through the host itself.
class LoopWake
{
  public:
    /// @param backend The host loop's backend; outlives the host.
    explicit LoopWake(core::net::IoBackend& backend) noexcept: _backend { &backend } {}

    /// Wakes the loop, unless the host ended. Any thread.
    void wake() noexcept
    {
        auto const lock = std::scoped_lock { _mutex };
        if (_backend != nullptr)
            _backend->wake();
    }

    /// The host ends: no wake reaches its backend from now on.
    void close() noexcept
    {
        auto const lock = std::scoped_lock { _mutex };
        _backend = nullptr;
    }

  private:
    std::mutex _mutex;
    core::net::IoBackend* _backend; ///< Null once the host ended.
};

/// A WASI host (wasi.h): its loop, its blocking executor and the native services over them, and the WASI host
/// of the C++ API. Every store it serves holds it.
class WasiHostState
{
    struct Key
    {
        explicit Key() = default;
    };

  public:
    /// The host of @p options.
    /// @return It; or WASI_SETUP when its pool or native services cannot be made. Throws std::bad_alloc.
    [[nodiscard]] static auto create(isoline_wasi_options_t const& options)
        -> std::expected<std::shared_ptr<WasiHostState>, isoline_error_t*>;

    /// For create() only.
    WasiHostState(Key /*key*/,
                  isoline_wasi_options_t const& options,
                  std::unique_ptr<core::net::PlatformLoop> loop,
                  std::shared_ptr<GatedBlockingExecutor> gatedExecutor,
                  std::unique_ptr<wasi::BlockingExecutor> blocking);

    WasiHostState(WasiHostState const&) = delete;
    WasiHostState(WasiHostState&&) = delete;
    WasiHostState& operator=(WasiHostState const&) = delete;
    WasiHostState& operator=(WasiHostState&&) = delete;
    /// Lets the tasks its stores left on the loop end (for at most a few seconds), then ends the services,
    /// joins the pool and ends the loop.
    ~WasiHostState();

    /// The loop.
    [[nodiscard]] auto loop() noexcept -> core::net::PlatformLoop& { return *_loop; }

    /// The WASI host of the C++ API.
    [[nodiscard]] auto host() const noexcept -> wasi::WasiHost const& { return *_host; }

    /// The wasi:http client over the host's network (isoline_wasi_host_define_http()).
    [[nodiscard]] auto http() const noexcept -> wasi::http::WasiHttp const& { return *_http; }

    /// What a store's waker wakes the loop through.
    [[nodiscard]] auto loopWake() const noexcept -> std::shared_ptr<LoopWake> const& { return _loopWake; }

    /// Says that standard input may have bytes: a read waiting after WOULD_BLOCK asks again. Any thread.
    /// Throws std::bad_alloc.
    void inputReady();

    /// Whether another thread drives the host now, or runs its loop: what every entry into its stores
    /// refuses.
    [[nodiscard]] auto isDrivenElsewhere() const noexcept -> bool;

    /// Whether the calling thread drives the host now: a callback of its loop's runs on it.
    [[nodiscard]] auto isDrivenHere() const noexcept -> bool
    {
        return _driver.load(std::memory_order_acquire) == std::this_thread::get_id();
    }

    /// What claim() found.
    enum class DriveClaim : uint8_t
    {
        Claimed,   ///< The calling thread drives the host now (a DriveScope ends it).
        Here,      ///< The calling thread drives it already: a callback of its loop runs.
        Elsewhere, ///< Another thread drives it.
    };

    /// Claims the host for the calling thread, unless a thread drives it.
    [[nodiscard]] auto claim() noexcept -> DriveClaim;

    /// The calling thread drives the host for as long as it lives.
    class DriveScope
    {
      public:
        /// Ends the calling thread's claim (claim()) when it goes.
        explicit DriveScope(WasiHostState& host) noexcept: _host { &host } {}
        ~DriveScope() { _host->_driver.store(std::thread::id {}, std::memory_order_release); }
        DriveScope(DriveScope const&) = delete;
        DriveScope(DriveScope&&) = delete;
        DriveScope& operator=(DriveScope const&) = delete;
        DriveScope& operator=(DriveScope&&) = delete;

      private:
        WasiHostState* _host; ///< The host driven.
    };

  private:
    std::shared_ptr<StdioCallbacks> _callbacks;                  ///< Kept for the streams over them.
    std::shared_ptr<CallbackBlockingExecutor> _embedderExecutor; ///< The embedder's executor, or null.
    std::shared_ptr<GatedBlockingExecutor> _gatedExecutor;       ///< It, through the host's gate; or null.
    std::unique_ptr<core::net::PlatformLoop> _loop;              ///< The loop; ends last but one.
    std::shared_ptr<LoopWake> _loopWake;                         ///< Wakes the loop, until the host ends.
    std::shared_ptr<wasi::ProgressSignal> _inputReady;    ///< What a waiting standard input read waits on.
    std::unique_ptr<wasi::NativeWasiServices> _native {}; ///< The native services.
    std::optional<wasi::WasiHost> _host {};               ///< The WASI host over them.
    std::shared_ptr<core::net::ITlsContext> _tls {};      ///< Outgoing https's trust; null for none.
    std::unique_ptr<wasi::http::ComponentNetwork> _network {}; ///< wasi:http's network over the host's.
    std::optional<wasi::http::WasiHttp> _http {};              ///< wasi:http's client.
    /// The pool, or the embedder's executor; ends first, so that the pool joins while the services its work
    /// uses still live.
    std::unique_ptr<wasi::BlockingExecutor> _blocking;
    std::atomic<std::thread::id> _driver {}; ///< The thread driving the host; none when idle.
};

/// The network policy of @p options: their rules and lookups; with none at all, every operation denied.
/// @return It. Throws std::bad_alloc.
[[nodiscard]] auto networkPolicyOf(isoline_wasi_options_t const& options) -> wasi::policy::NetworkPolicy;

// --- keyed caps ----------------------------------------------------------------

/// One cap's key.
struct CWasiLimitRow
{
    isoline_wasi_limit_t key; ///< The C key: its row's index plus one.
    uint64_t minimum;         ///< The least value it takes.
    uint64_t maximum;         ///< The largest value it takes: its member's width, or less.
    void (*set)(isoline_wasi_options_t& options, uint64_t value) noexcept;   ///< Writes it.
    auto (*get)(isoline_wasi_options_t const& options) noexcept -> uint64_t; ///< Reads it.
};

/// The most threads a host's blocking pool may have.
inline constexpr auto MaxBlockingThreads = uint64_t { 1'024 };

} // namespace isoline::c::detail

/// Grants (wasi.h).
struct isoline_wasi_grants_t
{
    isoline::wasi::Grants grants {}; ///< What is granted.
};

/// WASI options (wasi.h).
struct isoline_wasi_options_t
{
    isoline::wasi::WasiLimits limits {};                                 ///< The caps.
    std::size_t blockingThreads = isoline::wasi::DefaultBlockingThreads; ///< The pool's threads.
    std::array<isoline_stdio_mode_t, 3> stdio { ISOLINE_STDIO_NULL, ISOLINE_STDIO_NULL, ISOLINE_STDIO_NULL };
    std::shared_ptr<isoline::c::detail::StdioCallbacks> callbacks {};          ///< The streams' callbacks.
    std::shared_ptr<isoline::c::detail::CallbackBlockingExecutor> executor {}; ///< The embedder's executor.
    std::vector<isoline::wasi::policy::NetworkRule> rules {};  ///< The connect, bind and listen rules.
    std::vector<isoline::wasi::policy::LookupRule> lookups {}; ///< The lookup rules.
    isoline_tls_trust_t tlsTrust = ISOLINE_TLS_TRUST_SYSTEM;   ///< What outgoing https trusts.
    std::filesystem::path tlsBundle {}; ///< The PEM bundle, for ISOLINE_TLS_TRUST_FILE.
};

/// A blocking call handed to the embedder (wasi.h).
struct isoline_blocking_work_t
{
    core::async::ParkedWork work {}; ///< What runs, where no gate keeps it.
    /// Keeps the work while its host lives (BlockingGate); none: the work is here, and always runs.
    std::shared_ptr<isoline::c::detail::BlockingGate> gate {};
    isoline::c::detail::BlockingGate::Ticket ticket = 0; ///< The work's, in the gate.
};

/// A WASI host (wasi.h): one owner of its state; every store it serves holds another.
struct isoline_wasi_host_t
{
    std::shared_ptr<isoline::c::detail::WasiHostState> state; ///< The host; never null.
};

namespace isoline::c::detail
{

/// A row's setter, reader and maximum for the WasiLimits member @p Field, whose width bounds its values.
template <auto Field>
struct WasiLimitField
{
    using Value = std::remove_cvref_t<decltype(std::declval<wasi::WasiLimits&>().*Field)>;
    static constexpr auto Maximum = uint64_t { std::numeric_limits<Value>::max() };
    static constexpr void set(isoline_wasi_options_t& options, uint64_t value) noexcept
    {
        options.limits.*Field = static_cast<Value>(value);
    }
    static constexpr auto get(isoline_wasi_options_t const& options) noexcept -> uint64_t
    {
        return options.limits.*Field;
    }
};

/// The row of the cap @p key, set through the WasiLimits member @p Field.
template <auto Field>
[[nodiscard]] consteval auto wasiLimitRow(isoline_wasi_limit_t key) -> CWasiLimitRow
{
    return CWasiLimitRow { .key = key,
                           .minimum = 0,
                           .maximum = WasiLimitField<Field>::Maximum,
                           .set = &WasiLimitField<Field>::set,
                           .get = &WasiLimitField<Field>::get };
}

/// The cap keys: one row per WasiLimits member, in declaration order, then the blocking pool's threads.
inline constexpr auto CWasiLimitRows = std::to_array<CWasiLimitRow>({
    wasiLimitRow<&wasi::WasiLimits::maxReadChunk>(ISOLINE_WASI_LIMIT_READ_CHUNK),
    wasiLimitRow<&wasi::WasiLimits::maxRandomBytesPerCall>(ISOLINE_WASI_LIMIT_RANDOM_BYTES_PER_CALL),
    wasiLimitRow<&wasi::WasiLimits::maxDirectoryEntriesPerRead>(
        ISOLINE_WASI_LIMIT_DIRECTORY_ENTRIES_PER_READ),
    wasiLimitRow<&wasi::WasiLimits::maxArgumentBytes>(ISOLINE_WASI_LIMIT_ARGUMENT_BYTES),
    wasiLimitRow<&wasi::WasiLimits::maxEnvironmentBytes>(ISOLINE_WASI_LIMIT_ENVIRONMENT_BYTES),
    wasiLimitRow<&wasi::WasiLimits::maxPreopens>(ISOLINE_WASI_LIMIT_PREOPENS),
    wasiLimitRow<&wasi::WasiLimits::maxStdinRemainder>(ISOLINE_WASI_LIMIT_STDIN_REMAINDER),
    wasiLimitRow<&wasi::WasiLimits::maxOutputBacklog>(ISOLINE_WASI_LIMIT_OUTPUT_BACKLOG),
    wasiLimitRow<&wasi::WasiLimits::maxSockets>(ISOLINE_WASI_LIMIT_SOCKETS),
    wasiLimitRow<&wasi::WasiLimits::maxPendingLookups>(ISOLINE_WASI_LIMIT_PENDING_LOOKUPS),
    wasiLimitRow<&wasi::WasiLimits::maxInFlightLookups>(ISOLINE_WASI_LIMIT_IN_FLIGHT_LOOKUPS),
    wasiLimitRow<&wasi::WasiLimits::maxListenBacklog>(ISOLINE_WASI_LIMIT_LISTEN_BACKLOG),
    wasiLimitRow<&wasi::WasiLimits::maxQueuedDatagramOperations>(
        ISOLINE_WASI_LIMIT_QUEUED_DATAGRAM_OPERATIONS),
    wasiLimitRow<&wasi::WasiLimits::maxHttpHostBytes>(ISOLINE_WASI_LIMIT_HTTP_HOST_BYTES),
    CWasiLimitRow {
        .key = ISOLINE_WASI_LIMIT_BLOCKING_THREADS,
        .minimum = wasi::MinimumBlockingThreads,
        .maximum = MaxBlockingThreads,
        .set = [](isoline_wasi_options_t& options,
                  uint64_t value) noexcept { options.blockingThreads = static_cast<std::size_t>(value); },
        .get = [](isoline_wasi_options_t const& options) noexcept -> uint64_t {
            return options.blockingThreads;
        } },
    wasiLimitRow<&wasi::WasiLimits::maxStreamHostBytes>(ISOLINE_WASI_LIMIT_STREAM_HOST_BYTES),
});

/// Converts to any member's type: what counts an aggregate's members (aggregateMembers()).
struct AnyMember
{
    template <typename T>
    constexpr operator T() const noexcept; ///< Never called: only named in an unevaluated initializer.
};

/// The members of the aggregate @p T: the most initializers it takes.
template <typename T, typename... Members>
[[nodiscard]] consteval auto aggregateMembers() -> std::size_t
{
    if constexpr (requires { T { Members {}..., AnyMember {} }; })
        return aggregateMembers<T, Members..., AnyMember>();
    else
        return sizeof...(Members);
}

/// The WasiLimits members the rows cover, one each: a member added without a row breaks the check below.
inline constexpr auto WasiLimitMembers = std::size_t { 15 };
static_assert(aggregateMembers<wasi::WasiLimits>() == WasiLimitMembers,
              "WasiLimits gained or lost a member: CWasiLimitRows needs a row for each");

/// Whether the rows are keyed 1, 2, … in order, one per WasiLimits member and the pool's threads, each setter
/// writing what its reader reads.
[[nodiscard]] consteval auto wasiLimitRowsAreComplete() -> bool
{
    if (CWasiLimitRows.size() != WasiLimitMembers + 1)
        return false;
    for (auto const index: std::views::iota(std::size_t { 0 }, CWasiLimitRows.size()))
    {
        auto const& row = CWasiLimitRows[index];
        if (row.key != index + 1 || row.minimum > row.maximum)
            return false;
    }
    return true;
}
static_assert(wasiLimitRowsAreComplete(), "CWasiLimitRows: one row per WASI cap, keyed in order");

/// The row of the cap key @p key, or null for a key the C API does not know.
[[nodiscard]] constexpr auto wasiLimitRow(isoline_wasi_limit_t key) noexcept -> CWasiLimitRow const*
{
    return key >= 1 && key <= CWasiLimitRows.size() ? &CWasiLimitRows[key - 1] : nullptr;
}

} // namespace isoline::c::detail
