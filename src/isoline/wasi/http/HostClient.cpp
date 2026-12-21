// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/HostClient.hpp>

#include <core/async/Cancellation.hpp>
#include <core/async/ResumeOn.hpp>

#include <charconv>
#include <limits>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/http/Bodies.hpp>

namespace isoline::wasi::http
{

namespace types = generated::http::types;
namespace api = component::api;

namespace
{
    /// An error-code of @p code, with no payload but @p detail.
    [[nodiscard]] ErrorCode errorOf(core::http::HttpErrorCode code, std::string detail = {})
    {
        auto error = core::http::HttpError {};
        error.code = code;
        error.detail = std::move(detail);
        return errorCodeOf(error);
    }

    /// What send() answers.
    using SendAnswer = std::expected<typed::Own<types::IResponse>, ErrorCode>;

    /// The origin of a request's @p scheme and @p authority (D7): `http` without a scheme, `https` over TLS,
    /// any other scheme `HTTP-protocol-error`; the authority's host (an IPv6 literal without its brackets, as
    /// the dial takes it) and port, its userinfo never sent. No authority is `HTTP-request-URI-invalid`.
    [[nodiscard]] std::expected<core::http::Origin, ErrorCode> originOf(
        std::optional<Scheme> const& scheme, std::optional<std::string> const& authority)
    {
        auto origin = core::http::Origin {};
        if (scheme)
        {
            switch (scheme->index())
            {
                case 0: origin.scheme = core::http::Scheme::Http; break;
                case 1: origin.scheme = core::http::Scheme::Https; break;
                default:
                    return std::unexpected { errorOf(core::http::HttpErrorCode::ProtocolError,
                                                     "only the http and https schemes are sent") };
            }
        }
        if (!authority || authority->empty())
            return std::unexpected { errorOf(core::http::HttpErrorCode::RequestUriInvalid, "no authority") };
        auto hostPort = std::string_view { *authority };
        if (auto const at = hostPort.rfind('@'); at != std::string_view::npos)
            hostPort.remove_prefix(at + 1);
        auto host = hostPort;
        auto port = std::string_view {};
        if (hostPort.starts_with('['))
        {
            auto const close = hostPort.find(']');
            if (close == std::string_view::npos)
                return std::unexpected { errorOf(core::http::HttpErrorCode::RequestUriInvalid) };
            host = hostPort.substr(1, close - 1);
            auto const rest = hostPort.substr(close + 1);
            if (!rest.empty() && !rest.starts_with(':'))
                return std::unexpected { errorOf(core::http::HttpErrorCode::RequestUriInvalid) };
            port = rest.empty() ? rest : rest.substr(1);
        }
        else if (auto const colon = hostPort.rfind(':'); colon != std::string_view::npos)
        {
            host = hostPort.substr(0, colon);
            port = hostPort.substr(colon + 1);
        }
        if (host.empty())
            return std::unexpected { errorOf(core::http::HttpErrorCode::RequestUriInvalid, "no host") };
        origin.host = std::string { host };
        if (!port.empty())
        {
            auto value = uint16_t { 0 };
            auto const parsed = std::from_chars(port.data(), port.data() + port.size(), value);
            if (parsed.ec != std::errc {} || parsed.ptr != port.data() + port.size())
                return std::unexpected { errorOf(core::http::HttpErrorCode::RequestUriInvalid,
                                                 "a bad port") };
            origin.port = value;
        }
        return origin;
    }

    /// An incoming body (a middleware forwarding the request it was handed, D9) as a body source: chunked,
    /// its trailers the reader's.
    class IncomingBodySource final: public core::http::IBodySource
    {
      public:
        explicit IncomingBodySource(std::shared_ptr<core::http::IBodyReader> reader, std::size_t maxChunk):
            _reader { std::move(reader) }, _maxChunk { maxChunk }
        {
        }

        [[nodiscard]] std::optional<uint64_t> knownLength() const noexcept override { return std::nullopt; }

        [[nodiscard]] core::http::TrailerIntent trailerIntent() const noexcept override
        {
            return core::http::TrailerIntent::Possible;
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> next() override
        {
            return _reader->read(_maxChunk);
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
        {
            return _reader->trailers();
        }

      private:
        std::shared_ptr<core::http::IBodyReader> _reader;
        std::size_t _maxChunk;
    };

    /// What a request's body is sent as.
    struct SentBody
    {
        std::unique_ptr<core::http::IBodySource> source; ///< The source; null for none.
        std::shared_ptr<BodyResultState> result;         ///< The guest's result future; null for none.
    };

    /// The source @p body is sent from (D6): a guest's fed through a channel (feedChannel()), an incoming one
    /// read from its reader; none for a body already consumed.
    [[nodiscard]] std::expected<SentBody, api::ComponentCallError> sentBodyOf(
        WasiHost const& host,
        MessageEnvironment const& environment,
        MessageBody body,
        std::optional<uint64_t> knownLength)
    {
        auto const maxChunk = std::max<std::size_t>(host.limits().maxReadChunk, 1);
        if (auto* const guest = std::get_if<GuestBody>(&body))
        {
            auto channel = std::make_shared<GuestBodyChannel>(host.services().loop);
            if (auto fed =
                    feedChannel(host.services().loop, *guest, channel, environment.fieldsType, maxChunk);
                !fed)
                return std::unexpected { std::move(fed.error()) };
            return SentBody { .source = std::make_unique<GuestBodySource>(
                                  std::move(channel), knownLength, BodyOf::Request),
                              .result = guest->result.take() };
        }
        if (auto* const incoming = std::get_if<IncomingBody>(&body))
            return SentBody { .source = std::make_unique<IncomingBodySource>(incoming->reader, maxChunk),
                              .result = incoming->result };
        return SentBody {};
    }
} // namespace

std::chrono::milliseconds deadlineOf(std::optional<Duration> timeout,
                                     std::chrono::milliseconds fallback) noexcept
{
    if (!timeout)
        return fallback;
    constexpr auto NanosecondsPerMillisecond = Duration { 1'000'000 };
    auto const milliseconds =
        (*timeout / NanosecondsPerMillisecond) + (*timeout % NanosecondsPerMillisecond != 0 ? 1 : 0);
    if (milliseconds == 0)
        return std::chrono::milliseconds { 1 };
    using Count = std::chrono::milliseconds::rep;
    return std::chrono::milliseconds { static_cast<Count>(
        std::min<Duration>(milliseconds, static_cast<Duration>(std::numeric_limits<Count>::max()))) };
}

HostClient::HostClient(WasiHost const& host, MessageEnvironment environment, ClientServices services):
    _host { &host },
    _environment { std::move(environment) },
    _refusals { &services.refusals },
    _timeouts { services.options.timeouts },
    _client { host.services().loop, services.connector, services.tls, services.options }
{
}

core::async::Task<typed::HostResult<SendAnswer>> HostClient::send(typed::HostCall call,
                                                                  typed::Own<types::IRequest> request)
{
    auto& loop = _host->services().loop;
    requireStoreOnLoopThread(loop);
    auto released = call.release<types::IRequest>(_host->resourceTypes().httpTypesRequest, request);
    if (!released)
        co_return std::unexpected { released.error() };
    auto& message = dynamic_cast<HostRequest&>(**released);
    auto const& line = message.line();

    auto origin = originOf(line.scheme, line.authority);
    if (!origin)
        co_return SendAnswer { std::unexpect, std::move(origin.error()) };
    auto method = core::http::Method::parse(methodToken(line.method));
    if (!method)
        co_return SendAnswer { std::unexpect, errorCodeOf(method.error()) };
    auto target = core::http::RequestTarget::parse(line.pathWithQuery.value_or("/"));
    if (!target)
        co_return SendAnswer { std::unexpect, errorCodeOf(target.error()) };

    auto outgoing = core::http::OutgoingRequest {};
    outgoing.origin = std::move(*origin);
    outgoing.head = core::http::RequestHead { .method = std::move(*method),
                                              .target = std::move(*target),
                                              .version = core::http::HttpVersion::Http11,
                                              .fields = headFieldsOf(*message.headers()) };
    if (auto const& options = message.options())
        outgoing.timeouts = core::http::HttpTimeouts {
            .connect = deadlineOf(options->connect, _timeouts.connect),
            .firstByte = deadlineOf(options->firstByte, _timeouts.firstByte),
            .betweenBytes = deadlineOf(options->betweenBytes, _timeouts.betweenBytes),
        };
    auto body = sentBodyOf(*_host, _environment, message.takeBody(), declaredLength(*message.headers()));
    if (!body)
        co_return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
    outgoing.body = std::move(body->source);
    auto const host = outgoing.origin.host;
    auto const port = outgoing.origin.effectivePort();
    released->reset();

    auto context = call.context();
    auto sent = co_await _client.send(std::move(outgoing));
    co_await core::async::ResumeOn { loop };
    // Awaited apart: GCC 14 cannot parse `(co_await …).stop_requested()` in a template.
    auto const stop = co_await core::async::thisCoroStopToken();
    if (stop.stop_requested())
        throw core::async::OperationCancelled {};

    if (!sent)
    {
        auto error = errorCodeOf(sent.error());
        if (sent.error().code == core::http::HttpErrorCode::InternalError
            && _refusals->take(host, port) == policy::DialVerdict::DestinationDenied)
            error = errorOf(core::http::HttpErrorCode::DestinationIpProhibited);
        if (body->result)
            body->result->resolve(BodyResult { std::unexpect, error });
        co_return SendAnswer { std::unexpect, std::move(error) };
    }
    if (body->result)
        body->result->resolve(BodyResult { typed::Unit {} });
    auto resumed = typed::HostCall { context };
    auto own = resumed.adopt<types::IResponse>(
        _host->resourceTypes().httpTypesResponse,
        std::make_unique<HostResponse>(
            sent->head.status,
            std::make_shared<FieldsData>(fieldsDataOf(sent->head.fields)),
            IncomingBody { .reader = std::shared_ptr<core::http::IBodyReader> { std::move(sent->body) } },
            _environment));
    if (!own)
        co_return std::unexpected { own.error() };
    co_return SendAnswer { std::move(*own) };
}

} // namespace isoline::wasi::http
