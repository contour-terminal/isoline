// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/HostService.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <ranges>
#include <utility>
#include <variant>

#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/wasi/LoopTurn.hpp>
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/generated/BoundFunctions.hpp>
#include <isoline/wasi/http/Bodies.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>

namespace isoline::wasi::http
{

namespace types = generated::http::types;
namespace api = component::api;

namespace
{
    /// The export every request calls (D9).
    constexpr auto HandleExport = std::string_view { "wasi:http/handler@0.3.2#handle" };

    /// Its path in the bound functions (generated::boundFunctions()), without the package's version.
    constexpr auto HandleExportPath = std::string_view { "wasi:http/handler#handle" };

    /// The longest wait between two turns of a store that awaits the host: P12 has no wake of the loop on a
    /// host completion, so such a store is polled (as `run` polls).
    constexpr auto MaxHostWait = std::chrono::microseconds { 1000 };

    /// The first wait after a store found nothing ready; each further one doubles, up to MaxHostWait.
    constexpr auto FirstHostWait = std::chrono::microseconds { 16 };

    /// How many threads a store resumes before the loop gets a turn.
    constexpr auto RunsPerLoopTurn = 64;

    /// What `handle` returns.
    using HandleResult = std::expected<typed::Own<types::IResponse>, ErrorCode>;

    /// A response of @p status and no body: what a request is answered with when the guest gave none.
    [[nodiscard]] core::http::OutgoingResponse statusResponse(uint16_t status)
    {
        auto response = core::http::OutgoingResponse {};
        response.head.status = status;
        return response;
    }

    /// The method of @p token: its MethodRows case, else `other`.
    [[nodiscard]] Method methodOf(std::string_view token)
    {
        auto const cases = []<std::size_t... Index>(std::index_sequence<Index...>) {
            return std::array<Method, MethodRows.size()> { Method { std::in_place_index<Index> }... };
        }(std::make_index_sequence<MethodRows.size()> {});
        auto const row = std::ranges::find(MethodRows, token, &MethodRow::token);
        if (row == MethodRows.end())
            return Method { std::in_place_index<MethodRows.size()>, std::string { token } };
        return cases.at(static_cast<std::size_t>(std::ranges::distance(MethodRows.begin(), row)));
    }

    /// Whether a request's store may still answer.
    enum class RunState : uint8_t
    {
        Running, ///< It runs, or ended well.
        Failed,  ///< A turn of it failed (a trap): what it still sends is cut off (D9).
    };

    /// One request's store while it serves the request: the store and its instance, the call of `handle`,
    /// and the response body's channel once the response is sent. Its last share ends the store.
    struct RequestRun
    {
        explicit RequestRun(RequestStore request) noexcept: store { std::move(request) } {}
        RequestRun(RequestRun const&) = delete;
        RequestRun& operator=(RequestRun const&) = delete;
        RequestRun(RequestRun&&) = delete;
        RequestRun& operator=(RequestRun&&) = delete;
        /// The call first, then the instance, then the store.
        ~RequestRun()
        {
            call.reset();
            store.store.reset();
        }

        RequestStore store;                           ///< The store and the instance.
        std::optional<api::PendingCall> call {};      ///< The call of `handle`.
        std::shared_ptr<GuestBodyChannel> channel {}; ///< A guest response body's, once the head is sent.
        std::shared_ptr<BodyCutOff> cutOff {};        ///< A forwarded one's, likewise.
        RunState state = RunState::Running;           ///< Whether it may still answer.
    };

    /// How turning a store ended.
    enum class TurnsEnd : uint8_t
    {
        Resolved, ///< The call resolved: returned, cancelled, or failed with its store.
        Failed,   ///< A turn of the store failed: it locked down.
        Stuck,    ///< The call runs, and nothing can move it on.
    };

    /// One turn of a request's store (IRequestLease::turnStarted()): its lease hears the turn begin when made
    /// and end when destroyed.
    class StoreTurn
    {
      public:
        /// Begins the turn. @param lease The store's lease; none: nothing hears it.
        explicit StoreTurn(IRequestLease* lease) noexcept: _lease { lease }
        {
            if (_lease != nullptr)
                _lease->turnStarted();
        }

        /// Ends the turn.
        ~StoreTurn()
        {
            if (_lease != nullptr)
                _lease->turnEnded();
        }

        StoreTurn(StoreTurn const&) = delete;
        StoreTurn& operator=(StoreTurn const&) = delete;
        StoreTurn(StoreTurn&&) = delete;
        StoreTurn& operator=(StoreTurn&&) = delete;

      private:
        IRequestLease* _lease;
    };

    /// One tick of @p run's store, as one turn of it.
    [[nodiscard]] std::expected<api::TickResult, api::ComponentCallError> tickOnce(RequestRun& run)
    {
        auto const turn = StoreTurn { run.store.lease.get() };
        return run.store.store->tick();
    }

    /// Whether @p run's store was interrupted (its lease's deadline, or the drain's end). The guest's code
    /// polls the interrupt, and a completion's drain reads it, but a guest that only waits on the host (a
    /// sleep) runs no code and gets no completion: the loops that turn the store ask it themselves.
    [[nodiscard]] bool isInterrupted(RequestRun const& run) noexcept
    {
        return run.store.store->interrupter()->state() == isoline::runtime::InterruptState::Interrupted;
    }

    /// Turns @p run's store until its call resolves, giving the loop a turn whenever the store awaits the
    /// host and every RunsPerLoopTurn threads it resumed (as `run` drives its call). An interrupted store
    /// fails: what it was waiting for is not waited for any longer.
    [[nodiscard]] core::async::Task<TurnsEnd> driveCall(core::net::EventLoop* loop, RequestRun* run)
    {
        auto wait = std::chrono::microseconds { 0 };
        auto runs = 0;
        while (run->call->state() == api::PendingState::Running)
        {
            if (isInterrupted(*run))
                co_return TurnsEnd::Failed;
            auto const ticked = tickOnce(*run);
            if (!ticked)
                co_return TurnsEnd::Failed;
            switch (*ticked)
            {
                case api::TickResult::Ran:
                    wait = std::chrono::microseconds { 0 };
                    if (++runs < RunsPerLoopTurn)
                        continue;
                    runs = 0;
                    co_await turnOf(loop);
                    continue;
                case api::TickResult::AwaitingHost:
                    co_await loop->delay(wait);
                    wait = std::min(std::max(wait * 2, FirstHostWait), MaxHostWait);
                    continue;
                case api::TickResult::Idle: co_return TurnsEnd::Stuck;
            }
        }
        co_return TurnsEnd::Resolved;
    }

    /// Turns the store of @p weak after the response head went out, as long as the response's body holds the
    /// run: the guest writes the body (and may run on) after `handle` returned. A turn that fails (a trap),
    /// or a store interrupted while it waits on the host, closes the body's channel, or cuts off the reads of
    /// a forwarded body, so the connection aborts instead of ending the body (D9), whatever it waits for.
    [[nodiscard]] core::async::Task<void> driveBody(core::net::EventLoop* loop,
                                                    std::weak_ptr<RequestRun> weak)
    {
        auto wait = std::chrono::microseconds { 0 };
        auto runs = 0;
        while (true)
        {
            auto run = weak.lock();
            if (!run)
                co_return;
            auto const ticked = tickOnce(*run);
            if (!ticked || isInterrupted(*run))
            {
                run->state = RunState::Failed;
                if (run->channel)
                    run->channel->close();
                if (run->cutOff)
                    run->cutOff->cut();
                co_return;
            }
            run.reset();
            if (*ticked == api::TickResult::Ran)
            {
                wait = std::chrono::microseconds { 0 };
                if (++runs < RunsPerLoopTurn)
                    continue;
                runs = 0;
                co_await turnOf(loop);
                continue;
            }
            co_await loop->delay(wait);
            wait = std::min(std::max(wait * 2, FirstHostWait), MaxHostWait);
        }
    }

    /// How often a lingering store is looked at.
    constexpr auto LingerPoll = std::chrono::milliseconds { 1 };

    /// Holds @p run for at most @p grace after its response ended, so that the guest's tasks that outlive
    /// `handle` may finish (driveBody() turns the store while the run lives): it lets go once no thread of
    /// the store lives (a call's record ends at its task.return, so pendingCallCount() cannot tell), the
    /// store failed (its lease interrupted it), or, where no lease ends the grace, it ran out by the loop's
    /// clock, whatever still runs (D9).
    [[nodiscard]] core::async::Task<void> linger(core::net::EventLoop* loop,
                                                 std::shared_ptr<RequestRun> run,
                                                 std::chrono::milliseconds grace)
    {
        run->call.reset();
        auto const deadline = loop->clock().now() + grace;
        auto const isOver = [&] {
            if (run->store.lease && run->store.lease->graceEnd() == GraceEnd::ByLease)
                return false;
            return loop->clock().now() >= deadline;
        };
        while (run->state == RunState::Running && run->store.store->runtime().scheduler().liveThreads() > 0
               && !isOver())
            co_await loop->delay(LingerPoll);
    }

    /// The body of a response a middleware forwards: its reads end with the store that forwards it (@p
    /// cutOff), whatever the server it comes from does.
    class ForwardedBodySource final: public core::http::IBodySource
    {
      public:
        ForwardedBodySource(std::shared_ptr<core::http::IBodyReader> reader,
                            std::size_t maxChunk,
                            PumpReserve reserve,
                            std::shared_ptr<BodyCutOff> cutOff) noexcept:
            _body { std::move(reader), maxChunk, std::move(reserve) }, _cutOff { std::move(cutOff) }
        {
        }

        [[nodiscard]] std::optional<uint64_t> knownLength() const noexcept override
        {
            return _body.knownLength();
        }

        [[nodiscard]] core::http::TrailerIntent trailerIntent() const noexcept override
        {
            return _body.trailerIntent();
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> next() override
        {
            return orFail(_cutOff, _body.next());
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
        {
            return orFail(_cutOff, _body.trailers());
        }

      private:
        /// What @p read answers, or an error once @p cutOff cut it off.
        template <typename T>
        [[nodiscard]] static core::async::Task<core::http::HttpResult<T>> orFail(
            std::shared_ptr<BodyCutOff> cutOff, core::async::Task<core::http::HttpResult<T>> read)
        {
            auto result = co_await cutOff->orCut(std::move(read));
            if (!result)
                co_return std::unexpected { httpErrorOf(ErrorCode {
                    std::in_place_index<caseIndexOf<ErrorCode>("internal-error")>, std::nullopt }) };
            co_return std::move(*result);
        }

        IncomingBodySource _body;
        std::shared_ptr<BodyCutOff> _cutOff;
    };

    /// Where a response's end is reported, and how long its store lingers.
    struct ResponseEnd
    {
        core::net::EventLoop* loop = nullptr;  ///< Where the store lingers.
        std::chrono::milliseconds grace { 0 }; ///< ServiceOptions::postResponseGrace.
    };

    /// A response body as the connection sends it: the guest's body source (or an incoming body's, a
    /// middleware's), holding the request's run (its store lives until the connection is done with the body),
    /// cut off once the store failed, and resolving the response's result future with how the body went (D6).
    class ResponseBodySource final: public core::http::IBodySource
    {
      public:
        ResponseBodySource(std::unique_ptr<core::http::IBodySource> body,
                           std::shared_ptr<BodyResultState> result,
                           std::shared_ptr<RequestRun> run,
                           ResponseEnd end) noexcept:
            _body { std::move(body) }, _result { std::move(result) }, _run { std::move(run) }, _end { end }
        {
        }
        ResponseBodySource(ResponseBodySource const&) = delete;
        ResponseBodySource& operator=(ResponseBodySource const&) = delete;
        ResponseBodySource(ResponseBodySource&&) = delete;
        ResponseBodySource& operator=(ResponseBodySource&&) = delete;

        /// The body first (it closes the channel), then the result; the run and its store go after the grace.
        ~ResponseBodySource() override
        {
            _body.reset();
            settle(BodyResult {
                std::unexpect,
                ErrorCode { std::in_place_index<caseIndexOf<ErrorCode>("connection-terminated")> } });
            if (_run->store.lease)
                _run->store.lease->responseEnded(_end.grace);
            if (_end.grace > std::chrono::milliseconds { 0 } && _run->state == RunState::Running)
                _end.loop->spawn(linger(_end.loop, std::move(_run), _end.grace));
            _run.reset();
        }

        [[nodiscard]] std::optional<uint64_t> knownLength() const noexcept override
        {
            return _body->knownLength();
        }

        [[nodiscard]] core::http::TrailerIntent trailerIntent() const noexcept override
        {
            return _body->trailerIntent();
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> next() override
        {
            auto chunk = co_await _body->next();
            if (chunk && _run->state == RunState::Failed)
                // uncovered-begin(body-after-failure)
                chunk = std::unexpected { httpErrorOf(ErrorCode {
                    std::in_place_index<caseIndexOf<ErrorCode>("internal-error")>, std::nullopt }) };
            // uncovered-end(body-after-failure)
            if (!chunk)
                settle(BodyResult { std::unexpect, errorCodeOf(chunk.error()) });
            else if (chunk->end == core::http::BodyEnd::Reached
                     && _body->trailerIntent() == core::http::TrailerIntent::None)
                settle(BodyResult { typed::Unit {} });
            co_return chunk;
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
        {
            auto trailers = co_await _body->trailers();
            settle(trailers ? BodyResult { typed::Unit {} }
                            : BodyResult { std::unexpect, errorCodeOf(trailers.error()) });
            co_return trailers;
        }

      private:
        /// Resolves the result future with @p result, unless it was.
        void settle(BodyResult result)
        {
            if (_result)
                std::exchange(_result, nullptr)->resolve(std::move(result));
        }

        std::unique_ptr<core::http::IBodySource> _body;
        std::shared_ptr<BodyResultState> _result;
        std::shared_ptr<RequestRun> _run;
        ResponseEnd _end;
    };

    /// Records `handle` reached as an export, as the generated export binder would (D11).
    void recordHandleExport(ICallRecorder* recorder)
    {
        if (recorder == nullptr)
            return;
        auto const functions = generated::boundFunctions();
        auto const found = std::ranges::find_if(functions, [](api::typed::BoundFunction const& function) {
            return function.path == HandleExportPath
                   && function.direction == api::typed::BindingDirection::Export;
        });
        if (found != functions.end())
            recorder->reached(*found);
    }

    /// Whether a request's `handle` started.
    enum class HandleStart : uint8_t
    {
        Refused, ///< It could not start (no such export, the store refused): answered 500.
        Started, ///< It runs.
    };

    /// Hands @p request to the guest as an immutable request (D9) and starts its `handle` in @p run.
    /// @return Whether it started.
    [[nodiscard]] HandleStart startHandle(WasiHttp const& http,
                                          RequestRun& run,
                                          core::http::IncomingRequest request)
    {
        auto const& instance = run.store.instance;
        auto const function = instance.function(HandleExport);
        if (!function || !*function)
            return HandleStart::Refused; // uncovered(handler-checked-at-load)
        auto context = api::HostComponentContext { *run.store.store };
        auto call = typed::HostCall { context };
        // Held by the guest as long as it likes, and cloned as often: charged as what it makes itself.
        auto const& budget = call.state<WasiContext>().httpBytes();
        auto line = requestLineOf(request.head);
        auto charge = HostBytesCharge { budget };
        auto headers = charge.resize(requestHeldBytes(line)) == BudgetAnswer::Taken
                           ? chargedFieldsData(fieldsDataOf(request.head.fields), budget)
                           : nullptr;
        if (headers == nullptr)
            return HandleStart::Refused;
        auto own = call.adopt<types::IRequest>(
            http.host().resourceTypes().httpTypesRequest,
            std::make_unique<HostRequest>(
                std::move(line),
                std::move(headers),
                nullptr,
                IncomingBody { .reader =
                                   std::shared_ptr<core::http::IBodyReader> { std::move(request.body) } },
                http.environment(),
                std::move(charge)));
        if (!own)
            return HandleStart::Refused; // uncovered(store-refused-own)
        auto arguments = instance.argumentsFor(**function);
        if (!arguments)
            return HandleStart::Refused; // uncovered(handler-checked-at-load)
        typed::TypeOf<typed::Own<types::IRequest>>::write(*arguments, *own);
        auto const built = arguments->finish();
        if (!built)
            return HandleStart::Refused; // uncovered(handler-checked-at-load)
        recordHandleExport(http.host().services().recorder);
        auto pending = [&] {
            auto const turn = StoreTurn { run.store.lease.get() };
            return run.store.store->callAsync(**function, *built);
        }();
        if (!pending)
            return HandleStart::Refused;
        run.call.emplace(std::move(*pending));
        return HandleStart::Started;
    }

    /// The response @p own names as the connection sends it: its status, its head's fields (headFieldsOf()),
    /// and its body streamed from the guest (or from the response a middleware forwards) while @p run's store
    /// is turned (driveBody()).
    [[nodiscard]] std::optional<core::http::OutgoingResponse> outgoingOf(WasiHttp const& http,
                                                                         std::shared_ptr<RequestRun> run,
                                                                         typed::Own<types::IResponse>& own,
                                                                         std::chrono::milliseconds grace)
    {
        auto& host = http.host();
        auto context = api::HostComponentContext { *run->store.store };
        auto call = typed::HostCall { context };
        auto released = call.release<types::IResponse>(host.resourceTypes().httpTypesResponse, own);
        if (!released)
            return std::nullopt; // uncovered(own-argument-held)
        auto& message = dynamic_cast<HostResponse&>(**released);
        auto response = statusResponse(message.status());
        response.head.fields = headFieldsOf(*message.headers());
        auto& loop = host.services().loop;
        auto const maxChunk = std::max<std::size_t>(host.limits().maxReadChunk, 1);
        auto const& budget = call.state<WasiContext>().streamBytes();
        auto body = message.takeBody();
        auto source = std::unique_ptr<core::http::IBodySource> {};
        auto result = std::shared_ptr<BodyResultState> {};
        if (auto* const guest = std::get_if<GuestBody>(&body))
        {
            run->channel = std::make_shared<GuestBodyChannel>(loop);
            auto const fed =
                feedChannel(loop, *guest, run->channel, http.environment().fieldsType, maxChunk, budget);
            if (!fed || *fed == BodyFeed::Refused)
                return std::nullopt;
            source = std::make_unique<GuestBodySource>(
                run->channel, declaredLength(*message.headers()), BodyOf::Response);
            result = guest->result.take();
        }
        else if (auto* const incoming = std::get_if<IncomingBody>(&body))
        {
            // A middleware's: the response its client received, forwarded as it is.
            run->cutOff = std::make_shared<BodyCutOff>(loop);
            auto reserve = reservePump(budget, BodyHeldBytes);
            if (reserve == nullptr)
                return std::nullopt;
            source = std::make_unique<ForwardedBodySource>(
                incoming->reader, maxChunk, std::move(reserve), run->cutOff);
            result = incoming->result;
        }
        else // uncovered(service-response-consumed): consume-body takes the response's own with its body
            return response; // uncovered(service-response-consumed)
        loop.spawn(driveBody(&loop, run));
        response.body = std::make_unique<ResponseBodySource>(std::move(source),
                                                             std::move(result),
                                                             std::move(run),
                                                             ResponseEnd { .loop = &loop, .grace = grace });
        return response;
    }
} // namespace

uint16_t responseStatusOf(ErrorCode const& error) noexcept
{
    auto const label =
        std::visit([](auto const& alternative) { return std::decay_t<decltype(alternative)>::Label; }, error);
    auto const row = std::ranges::find(ResponseStatusRows, label, &ResponseStatusRow::label);
    return row == ResponseStatusRows.end() ? uint16_t { 500 } : row->status;
}

RequestLine requestLineOf(core::http::RequestHead const& head)
{
    auto line = RequestLine { .method = methodOf(head.method.text()),
                              .pathWithQuery = std::string { head.target.text() },
                              .scheme = Scheme { std::in_place_index<0> },
                              .authority = std::nullopt };
    if (auto const hosts = head.fields.get("host"); hosts.size() == 1)
        line.authority = std::string { hosts.front() };
    return line;
}

ComponentHttpHandler::ComponentHttpHandler(WasiHttp const& http,
                                           IRequestStoreFactory& stores,
                                           ServiceOptions options) noexcept:
    _http { &http }, _stores { &stores }, _options { options }
{
}

core::async::Task<core::http::HttpResult<core::http::OutgoingResponse>> ComponentHttpHandler::handle(
    core::http::IncomingRequest request)
{
    auto& loop = _http->host().services().loop;
    requireStoreOnLoopThread(loop);
    auto created = co_await _stores->create();
    if (!created)
        co_return statusResponse(created.error().status);
    auto run = std::make_shared<RequestRun>(std::move(*created));
    if (startHandle(*_http, *run, std::move(request)) == HandleStart::Refused)
        co_return statusResponse(500);
    // Before the head: a trap, a stuck guest or a refusal is this store's alone, answered 500 (D9).
    if (co_await driveCall(&loop, run.get()) != TurnsEnd::Resolved
        || run->call->state() != api::PendingState::Returned)
        co_return statusResponse(500);
    auto results = run->call->takeResults();
    if (!results || results->rootCount() != 1)
        co_return statusResponse(500); // uncovered(handler-checked-at-load)
    auto answer = typed::TypeOf<HandleResult>::read(results->root(0));
    // The binder's type check admits only a handler of this result type.
    if (!answer)
        co_return statusResponse(500); // uncovered(service-result-unread)
    if (!*answer)
        co_return statusResponse(responseStatusOf(answer->error()));
    auto response = outgoingOf(*_http, std::move(run), **answer, _options.postResponseGrace);
    if (!response)
        co_return statusResponse(500);
    co_return std::move(*response);
}

core::async::Task<typed::HostResult<std::expected<typed::Own<generated::http::types::IResponse>, ErrorCode>>>
ForwardingHandler::handle(typed::HostCall call, typed::Own<generated::http::types::IRequest> request)
{
    co_return co_await _client->send(call, std::move(request));
}

} // namespace isoline::wasi::http
