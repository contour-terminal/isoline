// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:http's `request`, `response` and `request-options` (P14b D5, Task 11): each a handle over its own
// state, whose headers and options children share data with it, never the object, so they outlive it (WIT:
// they stay valid after `consume-body` moved the message). Methods map through MethodRows, the authority is
// RFC 3986 ASCII (no IDNA, D1), a status is 100 to 599, and `some(0)` timeouts are kept as given (D7 makes
// them 1 ns at send).

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/generated/http/types.hpp>
#include <isoline/wasi/http/Bodies.hpp>
#include <isoline/wasi/http/HostFields.hpp>

namespace isoline::wasi::http
{

using generated::http::types::Duration;
using generated::http::types::Method;
using generated::http::types::Scheme;
using generated::http::types::StatusCode;

/// One method case of the WIT `method` variant: its token. The row's index is the case's.
struct MethodRow
{
    std::string_view token; ///< The token on the request line.
};

/// Every method case but `other`, in the variant's order.
inline constexpr auto MethodRows = std::to_array<MethodRow>({
    { .token = "GET" },
    { .token = "HEAD" },
    { .token = "POST" },
    { .token = "PUT" },
    { .token = "DELETE" },
    { .token = "CONNECT" },
    { .token = "OPTIONS" },
    { .token = "TRACE" },
    { .token = "PATCH" },
});
static_assert(MethodRows.size() + 1 == std::variant_size_v<Method>, "a method case without a row");

/// The token of @p method: its row's, or `other`'s text.
[[nodiscard]] std::string methodToken(Method const& method);

/// Whether @p method is valid: a row, or `other` holding a token (core::http::Method::parse()).
[[nodiscard]] bool isValidMethod(Method const& method);

/// Whether @p text is an RFC 3986 authority in ASCII: `[userinfo@]host[:port]`, host a reg-name or an IP
/// literal, port at most 65535. A Unicode authority is refused (no IDNA, D1).
[[nodiscard]] bool isValidAuthority(std::string_view text);

/// Whether @p text is a path with query (RFC 3986): an absolute path or a query alone, of pchar, `/`, `?` and
/// raw UTF-8 (wasmtime's set); or empty, which is `/` (WebAssembly/WASI#780).
[[nodiscard]] bool isValidPathWithQuery(std::string_view text);

/// The request target a path with query is sent as: none and empty as `/`, a query alone after `/`, and every
/// byte RFC 3986 does not allow there (raw UTF-8, a `%` without two hex digits) percent-encoded.
[[nodiscard]] std::string wireTargetOf(std::optional<std::string_view> pathWithQuery);

/// @p method with `other` holding a token of MethodRows made that case (WebAssembly/wasi-http#194, as
/// wasmtime and the pinned suite's http-request); any other token, its case included, kept.
[[nodiscard]] Method normalizedMethod(Method method);

/// @p scheme with `other("http")` and `other("https")` made HTTP and HTTPS (WebAssembly/wasi-http#194, as
/// wasmtime and the pinned suite's http-request); any other spelling, its case included, kept.
[[nodiscard]] Scheme normalizedScheme(Scheme scheme);

/// Whether @p scheme is valid: HTTP, HTTPS, or `other` holding an RFC 3986 scheme.
[[nodiscard]] bool isValidScheme(Scheme const& scheme);

/// Whether a status code is one RFC 9110 defines a class for (100 to 599), as wasmtime and the pinned suite's
/// http-response take them. A bool because it asks.
[[nodiscard]] constexpr bool isValidStatus(StatusCode status) noexcept
{
    return status >= 100 && status <= 599;
}

/// The resource types and the limits every message handle needs.
struct MessageEnvironment
{
    component::api::HostResourceType fieldsType;         ///< `wasi:http/types#fields`.
    component::api::HostResourceType requestOptionsType; ///< `wasi:http/types#request-options`.
    FieldsLimits limits;                                 ///< A fields' bounds.

    /// The environment of the fields handles.
    [[nodiscard]] FieldsEnvironment fields() const
    {
        return FieldsEnvironment { .type = fieldsType, .limits = limits };
    }
};

/// Whether a request-options handle may change its timeouts.
enum class OptionsMutability : uint8_t
{
    Immutable, ///< A request's child (`get-options`): every set is `immutable`.
    Mutable,   ///< Made by the guest, or cloned.
};

/// The timeouts of a request, shared by the handles onto them. `some(0)` is kept as given.
struct OptionsData
{
    std::optional<Duration> connect {};      ///< `connect-timeout`.
    std::optional<Duration> firstByte {};    ///< `first-byte-timeout`.
    std::optional<Duration> betweenBytes {}; ///< `between-bytes-timeout`.
};

/// One `request-options` handle.
class HostRequestOptions final: public generated::http::types::IRequestOptions
{
  public:
    /// @param data The timeouts, shared with every other handle onto them.
    /// @param mutability Whether this handle may change them.
    /// @param type `wasi:http/types#request-options`, for `clone`.
    HostRequestOptions(std::shared_ptr<OptionsData> data,
                       OptionsMutability mutability,
                       component::api::HostResourceType type);

    [[nodiscard]] typed::HostResult<std::optional<Duration>> getConnectTimeout(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, RequestOptionsError>> setConnectTimeout(
        typed::HostCall& call, std::optional<Duration> duration) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<Duration>> getFirstByteTimeout(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, RequestOptionsError>> setFirstByteTimeout(
        typed::HostCall& call, std::optional<Duration> duration) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<Duration>> getBetweenBytesTimeout(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, RequestOptionsError>> setBetweenBytesTimeout(
        typed::HostCall& call, std::optional<Duration> duration) noexcept override;
    [[nodiscard]] typed::HostResult<typed::Own<generated::http::types::IRequestOptions>> clone(
        typed::HostCall& call) noexcept override;

    /// The shared timeouts.
    [[nodiscard]] std::shared_ptr<OptionsData> const& data() const noexcept { return _data; }

  private:
    /// Sets the timeout @p member to @p duration, unless this handle is immutable.
    [[nodiscard]] std::expected<typed::Unit, RequestOptionsError> setTimeout(
        std::optional<Duration> OptionsData::* member, std::optional<Duration> duration);

    std::shared_ptr<OptionsData> _data;
    OptionsMutability _mutability;
    component::api::HostResourceType _type;
};

/// A request's start-line parts, as the guest set them; `request.new`'s defaults.
struct RequestLine
{
    Method method { std::in_place_index<0> };    ///< GET.
    std::optional<std::string> pathWithQuery {}; ///< None: `/` at send (D7).
    std::optional<Scheme> scheme {};             ///< None.
    std::optional<std::string> authority {};     ///< None.
};

/// The host bytes @p line's parts hold beyond the line itself: its strings.
[[nodiscard]] std::size_t heldBytesOf(RequestLine const& line) noexcept;

/// One `request` handle.
class HostRequest final: public generated::http::types::IRequest
{
  public:
    /// @param line The start-line parts.
    /// @param headers The headers, immutable from now on (shared with get-headers' children).
    /// @param options The options, if the request has any (shared with get-options' children).
    /// @param body The body.
    /// @param environment The resource types and the limits.
    /// @param charge What it holds against its store's WasiLimits::maxHttpHostBytes, already charged for
    ///        itself and @p line: a guest's request's (`request.new`); none for one a peer sent.
    HostRequest(RequestLine line,
                std::shared_ptr<FieldsData> headers,
                std::shared_ptr<OptionsData> options,
                MessageBody body,
                MessageEnvironment environment,
                HostBytesCharge charge);

    [[nodiscard]] typed::HostResult<Method> getMethod(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, typed::Unit>> setMethod(
        typed::HostCall& call, Method method) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<std::string>> getPathWithQuery(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, typed::Unit>> setPathWithQuery(
        typed::HostCall& call, std::optional<std::string> pathWithQuery) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<Scheme>> getScheme(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, typed::Unit>> setScheme(
        typed::HostCall& call, std::optional<Scheme> scheme) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<std::string>> getAuthority(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, typed::Unit>> setAuthority(
        typed::HostCall& call, std::optional<std::string> authority) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<typed::Own<generated::http::types::IRequestOptions>>>
    getOptions(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<typed::Own<generated::http::types::IFields>> getHeaders(
        typed::HostCall& call) noexcept override;

    /// The start-line parts.
    [[nodiscard]] RequestLine const& line() const noexcept { return _line; }

    /// The headers.
    [[nodiscard]] std::shared_ptr<FieldsData> const& headers() const noexcept { return _headers; }

    /// The options; null for none.
    [[nodiscard]] std::shared_ptr<OptionsData> const& options() const noexcept { return _options; }

    /// Takes the body (`consume-body`, a send): the request holds a consumed one from now on.
    [[nodiscard]] MessageBody takeBody() noexcept { return std::exchange(_body, ConsumedBody {}); }

  private:
    /// Makes the start-line @p next, unless its strings would take the store past its budget.
    /// @return Whether it was made, as the setters answer.
    [[nodiscard]] std::expected<typed::Unit, typed::Unit> changeLine(RequestLine next) noexcept;

    RequestLine _line;
    std::shared_ptr<FieldsData> _headers;
    std::shared_ptr<OptionsData> _options;
    MessageBody _body;
    MessageEnvironment _environment;
    HostBytesCharge _charge;
};

/// The host bytes a request of @p line holds: itself and its start-line's strings.
[[nodiscard]] std::size_t requestHeldBytes(RequestLine const& line) noexcept;

/// One `response` handle.
class HostResponse final: public generated::http::types::IResponse
{
  public:
    /// @param status The status code (`response.new`: 200).
    /// @param headers The headers, immutable from now on (shared with get-headers' children).
    /// @param body The body.
    /// @param environment The resource types and the limits.
    /// @param charge What it holds against its store's WasiLimits::maxHttpHostBytes, already charged for
    ///        itself: a guest's response's (`response.new`); none for one a peer sent.
    HostResponse(StatusCode status,
                 std::shared_ptr<FieldsData> headers,
                 MessageBody body,
                 MessageEnvironment environment,
                 HostBytesCharge charge);

    [[nodiscard]] typed::HostResult<StatusCode> getStatusCode(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, typed::Unit>> setStatusCode(
        typed::HostCall& call, StatusCode statusCode) noexcept override;
    [[nodiscard]] typed::HostResult<typed::Own<generated::http::types::IFields>> getHeaders(
        typed::HostCall& call) noexcept override;

    /// The status code.
    [[nodiscard]] StatusCode status() const noexcept { return _status; }

    /// The headers.
    [[nodiscard]] std::shared_ptr<FieldsData> const& headers() const noexcept { return _headers; }

    /// Takes the body (`consume-body`, a send): the response holds a consumed one from now on.
    [[nodiscard]] MessageBody takeBody() noexcept { return std::exchange(_body, ConsumedBody {}); }

  private:
    StatusCode _status;
    std::shared_ptr<FieldsData> _headers;
    MessageBody _body;
    MessageEnvironment _environment;
    HostBytesCharge _charge;
};

/// An immutable fields handle onto @p data, owned by the guest: what `get-headers` returns.
[[nodiscard]] typed::HostResult<typed::Own<generated::http::types::IFields>> immutableFields(
    typed::HostCall& call, std::shared_ptr<FieldsData> data, FieldsEnvironment const& environment);

} // namespace isoline::wasi::http
