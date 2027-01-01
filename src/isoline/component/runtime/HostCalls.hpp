// SPDX-License-Identifier: Apache-2.0
#pragma once
// A component store's asynchronous host calls (P12 D11): the host's end of one, which settles it from any
// thread, and the store's end, which delivers what it settled with on the store's thread.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::runtime
{

class ComponentStore;
class IAsyncHostCallee;

/// Builds an asynchronous host call's results: run once, on the store's thread, as every budget charge is
/// taken there; or never, when the call ended first. One that fails ends the call as a host function's
/// failure does: the store locks down.
using ResultProducer =
    std::function<std::expected<void, isoline::api::HostFailure>(canonical::ValueBuilder&)>;

/// A host call the host cancelled, as its caller had asked (definitions.py's on_resolve(None)).
struct HostCancelled
{
};

/// A host call whose completion died unsettled: it never resolves (the reference's `never-return`).
struct HostAbandoned
{
};

/// What settles an asynchronous host call, once.
using HostOutcome = std::variant<ResultProducer, isoline::api::HostFailure, HostCancelled, HostAbandoned>;

/// What the two ends of one asynchronous host call share, and all that the host's end reaches: the outcome
/// and the cancel callback, each handed over once, in opposite directions. It names nothing of the store but
/// the weak handle it posts through, so it outlives the store harmlessly.
///
/// Each field is written by the host before it sets the bit that publishes it, and read by the store after it
/// saw the bit; the two that race to finish with a field (the host handing it over, the store's end letting
/// go) each set a bit in the one atomic word, and the second to do so clears the field. So neither a producer
/// nor a callback that holds the host's end itself keeps the three alive once the call ended.
class HostSettlement
{
  public:
    /// @param record The call's completion record, posted when the store has something to do.
    explicit HostSettlement(CompletionHandle record) noexcept: _record { std::move(record) } {}
    HostSettlement(HostSettlement const&) = delete;
    HostSettlement& operator=(HostSettlement const&) = delete;
    HostSettlement(HostSettlement&&) = delete;
    HostSettlement& operator=(HostSettlement&&) = delete;
    ~HostSettlement() = default;

    /// Settles the call with @p outcome and posts its record. Any thread. Once a cancellation was requested,
    /// the first settlement wins and a later one does nothing.
    /// Precondition (checked): without a cancellation request, nothing settled it before.
    void settle(HostOutcome outcome) noexcept;

    /// Settles the call as cancelled, and posts its record, unless it is settled. Any thread.
    /// Precondition (checked): its cancellation was requested.
    void settleCancelled() noexcept;

    /// Settles the call as abandoned, and posts its record, unless it is settled. Any thread.
    void abandon() noexcept;

    /// Registers @p callback for a cancellation request: it runs on the store's thread, once, at the request
    /// or, registered after it, in the next drain. Any thread. Precondition (checked): none was registered.
    void onCancel(std::function<void()> callback) noexcept;

    /// The store's thread: a cancellation is requested. The callback runs now when it is registered.
    void requestCancel() noexcept;

    /// The store's thread: runs the callback when it is due and has not run.
    void runDueCallback() noexcept;

    /// The store's thread: what settled the call, handed over once.
    /// @return It; none while it is unsettled, and once it was taken.
    [[nodiscard]] std::optional<HostOutcome> takeOutcome() noexcept;

    /// The store's thread: whether a settlement may still be delivered, as the host has not settled the call
    /// or its settlement was not taken yet.
    /// @return Whether one may.
    [[nodiscard]] bool isAwaited() const noexcept;

    /// The store's thread: the call ended. Whatever the host hands over from now on is dropped, and so is
    /// what it handed over before that was not taken.
    void end() noexcept;

    /// The call's completion record.
    /// @return Its handle.
    [[nodiscard]] CompletionHandle const& record() const noexcept { return _record; }

  private:
    /// @p outcome is the settlement; its claim was won.
    void publish(HostOutcome outcome) noexcept;

    CompletionHandle _record;
    std::atomic<uint8_t> _flags { 0 };      ///< What was handed over and asked for (HostCalls.cpp).
    std::optional<HostOutcome> _outcome {}; ///< The host's until Settled, the store's after.
    std::function<void()> _callback {};     ///< The host's until CallbackSet, the store's after.
};

/// The host's end of one asynchronous host call (P12 D11): exactly one of resolve(), fail() and cancelled(),
/// once (checked), from any thread, during the host's start or at any time after it. Its end unsettled
/// abandons the call: it never resolves, and no longer counts as outstanding, so that a guest only it could
/// wake deadlocks rather than waits for ever. After the call ended (its store locked down, or is gone) each
/// of them does nothing, and the rule of once still holds. Once the caller asked for the call's cancellation,
/// whose timing is the guest's, the rule of once is not checked: the cancel callback may answer while another
/// thread resolves, and the first of them wins, the rest doing nothing.
class IHostCompletion
{
  public:
    virtual ~IHostCompletion() = default;

    /// The call returned what @p produce builds. Called during the host's start, the results are delivered
    /// before the call returns to its caller.
    /// @param produce Builds the results, on the store's thread, once; never, when the call ended first. It
    ///        may hold this completion.
    virtual void resolve(ResultProducer produce) noexcept = 0;

    /// The call failed: it ends in @p failure, and the store locks down, as for a synchronous host function.
    /// @param failure Why.
    virtual void fail(isoline::api::HostFailure failure) noexcept = 0;

    /// The call was cancelled, as its caller asked. Precondition (checked): the caller asked (onCancel()).
    virtual void cancelled() noexcept = 0;

    /// Has @p callback run on the store's thread, once, when the caller asks for the call's cancellation; if
    /// it asked already, in the store's next drain. The host answers with cancelled(), or resolves anyway.
    /// @param callback What to run. While it holds this completion, the completion cannot end unsettled.
    /// Precondition (checked): none was registered.
    virtual void onCancel(std::function<void()> callback) noexcept = 0;

    /// Keeps @p arguments, the charge of the call's arguments, for a host that made its own objects of them:
    /// given back when the host settles the call, or with this completion, and not before, though the caller
    /// cancelled the call or the store is gone. On the thread that started the call, before another has this
    /// completion; once.
    /// @param arguments What the arguments were charged (canonical::Values::takeCharge()).
    virtual void holdArguments(canonical::LiveCharge arguments) noexcept = 0;

  protected:
    IHostCompletion() = default;
    IHostCompletion(IHostCompletion const&) = default;
    IHostCompletion& operator=(IHostCompletion const&) = default;
    IHostCompletion(IHostCompletion&&) = default;
    IHostCompletion& operator=(IHostCompletion&&) = default;
};

/// The store's IHostCompletion of one asynchronous host call, given to IAsyncHostCallee::start(): it settles
/// what it shares with the store's end of the call (HostSettlement).
class HostCompletion final: public IHostCompletion
{
  public:
    /// The host's end of the call @p settlement is of.
    /// @param settlement What the two ends share; never null.
    explicit HostCompletion(std::shared_ptr<HostSettlement> settlement) noexcept:
        _settlement { std::move(settlement) }
    {
    }
    HostCompletion(HostCompletion const&) = delete;
    HostCompletion& operator=(HostCompletion const&) = delete;
    HostCompletion(HostCompletion&&) = delete;
    HostCompletion& operator=(HostCompletion&&) = delete;
    ~HostCompletion() override { _settlement->abandon(); }

    /// @copydoc IHostCompletion::resolve
    void resolve(ResultProducer produce) noexcept override
    {
        _arguments.release();
        _settlement->settle(std::move(produce));
    }

    /// @copydoc IHostCompletion::fail
    void fail(isoline::api::HostFailure failure) noexcept override
    {
        _arguments.release();
        _settlement->settle(failure);
    }

    /// @copydoc IHostCompletion::cancelled
    void cancelled() noexcept override
    {
        _arguments.release();
        _settlement->settleCancelled();
    }

    /// @copydoc IHostCompletion::onCancel
    void onCancel(std::function<void()> callback) noexcept override
    {
        _settlement->onCancel(std::move(callback));
    }

    /// @copydoc IHostCompletion::holdArguments
    void holdArguments(canonical::LiveCharge arguments) noexcept override
    {
        _arguments = std::move(arguments);
    }

  private:
    std::shared_ptr<HostSettlement> _settlement;
    canonical::LiveCharge _arguments {}; ///< What the host's objects made of the arguments count for.
};

/// The store's end of one asynchronous host call: whom it reports to, and how its results are typed. The work
/// of its completion record, which runs on the store's thread for each thing the host handed over: a callback
/// registered late, or the settlement, which it delivers and ends the call with.
class HostCall final: public ICompletionWork
{
  public:
    /// @param id Its id.
    /// @param callee The function called, which checks its results.
    /// @param side The types its results are built in: its caller's.
    /// @param type Its caller's view of its type.
    /// @param caller Who made the call.
    HostCall(HostCallId id,
             std::shared_ptr<IAsyncHostCallee> callee,
             InstanceSide const& side,
             types::FunctionTypeId type,
             ITaskCaller& caller) noexcept;

    /// @return Its id.
    [[nodiscard]] HostCallId id() const noexcept { return _id; }

    /// What it shares with the host's end.
    [[nodiscard]] HostSettlement& settlement() noexcept { return *_settlement; }

    /// The host's end of the call, made with the call (HostCallTable::begin()) so that handing it to the host
    /// allocates nothing: once.
    /// @return It; null once it was taken.
    [[nodiscard]] std::shared_ptr<HostCompletion> takeHostEnd() noexcept { return std::move(_hostEnd); }

    /// Its caller goes, and is told nothing more: results that arrive later are never built.
    void detachCaller() noexcept { _caller = nullptr; }

    /// Has a failure of the host's be dropped too once the caller is gone, which otherwise is the store's:
    /// the call was made by a call at a debugger's stop that failed, and nothing of that reaches the guest
    /// later.
    void dropFailure() noexcept { _detachedFailure = DetachedFailure::Dropped; }

    /// Keeps the ends lifted into its arguments, before the host starts, for argumentEndsSettled().
    /// @param ends The ends.
    void keepArgumentEnds(std::vector<canonical::EndValue> ends) noexcept { _argumentEnds = std::move(ends); }

    /// The call settled: hands its callee the ends of its arguments that the results delivered to its caller
    /// do not return (IHostFunctionPolicy::argumentEndsSettled()), once; nothing after the first.
    /// @param store The store.
    void settleArgumentEnds(ComponentStore& store) noexcept;

    /// @copydoc ICompletionWork::complete
    [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& store) noexcept override;

    /// Re-checks the store after the host's code ran (start(), the cancel callback), which may have called
    /// into it and swallowed a trap; then delivers the settlement, if the host settled it, and ends the call.
    /// Its record is released first: what the delivery runs may call into the store, and finds the call no
    /// longer outstanding.
    /// @param store The store.
    /// @return Nothing; or the host's failure, which a swallowed trap does not replace, its producer's, or
    ///         why the caller cannot take the results; or the re-check's error.
    [[nodiscard]] std::expected<void, CallError> deliverSettlement(ComponentStore& store) noexcept;

  private:
    friend class HostCallTable;

    /// What the host's failure does once the caller is gone.
    enum class DetachedFailure : uint8_t
    {
        EndsStore, ///< It is the store's, which locks down.
        Dropped,   ///< Nothing (dropFailure()).
    };

    /// deliverSettlement() for @p outcome; the argument ends its results return are the caller's from then
    /// on.
    [[nodiscard]] std::expected<void, CallError> deliver(ComponentStore& store, HostOutcome outcome);

    HostCallId _id;
    std::shared_ptr<IAsyncHostCallee> _callee;
    InstanceSide _side;
    types::FunctionTypeId _type;
    ITaskCaller* _caller; ///< Null once detached.
    DetachedFailure _detachedFailure = DetachedFailure::EndsStore;
    /// Set once by the table, which needs the call to open the record the settlement posts.
    std::shared_ptr<HostSettlement> _settlement {};
    /// The host's end, set with the settlement until the host takes it: unsettled, it abandons the call.
    std::shared_ptr<HostCompletion> _hostEnd {};
    /// The ends lifted into its arguments, but those its delivered results return, until its callee is handed
    /// them once it settled.
    std::vector<canonical::EndValue> _argumentEnds {};
};

static_assert(sizeof(CompletionRecord) + sizeof(HostCall) + sizeof(HostSettlement) + sizeof(HostCompletion)
                  <= HostCallBytes,
              "HostCallBytes charges at least what one host call keeps");

/// The asynchronous host calls of one store that have not ended, by id. On the store's thread only: the
/// host's end never reaches it, it posts.
class HostCallTable
{
  public:
    /// An empty table.
    /// @param completions The store's queue, which charges each call; outlives the table.
    explicit HostCallTable(CompletionQueue& completions) noexcept: _completions { &completions } {}
    HostCallTable(HostCallTable const&) = delete;
    HostCallTable& operator=(HostCallTable const&) = delete;
    HostCallTable(HostCallTable&&) = delete;
    HostCallTable& operator=(HostCallTable&&) = delete;
    ~HostCallTable() = default;

    /// Begins a call, its completion record open.
    /// @param callee The function called.
    /// @param side The types its results are built in.
    /// @param type Its caller's view of its type.
    /// @param caller Who made the call, until it ends or detaches.
    /// @return It, its host end made (HostCall::takeHostEnd()); or LiveValueBytes when the store's budget has
    ///         no room for it: nothing is left behind.
    /// @throws std::bad_alloc When it cannot be stored: nothing is left behind either.
    [[nodiscard]] std::expected<std::shared_ptr<HostCall>, canonical::Trap> begin(
        std::shared_ptr<IAsyncHostCallee> callee,
        InstanceSide const& side,
        types::FunctionTypeId type,
        ITaskCaller& caller);

    /// The call @p id names.
    /// @param id Its id.
    /// @return It; null once it ended.
    [[nodiscard]] std::shared_ptr<HostCall> find(HostCallId id) const noexcept;

    /// Ends the call @p id names: its record is released, with its bytes, and whatever the host still hands
    /// over is dropped. Nothing when it ended already.
    /// @param id Its id.
    void end(HostCallId id) noexcept;

    /// Tells the calls there are from those made later (abandonNew()): as a call begins that a debugger's
    /// client makes at a stop.
    void keepAll() noexcept { _firstNew = _next; }

    /// Has the failure of each call made since keepAll(), by a call that failed at a debugger's stop, be
    /// dropped once its caller is gone (HostCall::dropFailure()). O(calls).
    void abandonNew() noexcept;

    /// Ends every call (reconciliation item 9): at the store's end and its lockdown, once no thread's frames
    /// and no task are left, and before the waitables that are their callers go.
    void endAll() noexcept;

    /// The calls made from @p instance's side whose settlement may still be delivered
    /// (HostSettlement::isAwaited()): what may yet make a thread of the instance ready. O(calls).
    /// @param instance The instance.
    /// @return Their count.
    [[nodiscard]] uint32_t outstandingOf(uint32_t instance) const noexcept;

    /// @return The calls that have not ended.
    [[nodiscard]] std::size_t size() const noexcept { return _calls.size(); }

  private:
    CompletionQueue* _completions;
    std::unordered_map<uint64_t, std::shared_ptr<HostCall>> _calls {};
    uint64_t _next = 1;     ///< The next call's id: never reused, so a stale handle finds nothing.
    uint64_t _firstNew = 1; ///< The first id given since keepAll().
};

} // namespace isoline::component::runtime
