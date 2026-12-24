// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/HostMessages.hpp>

#include <core/http/Message.hpp>

#include <algorithm>
#include <charconv>
#include <format>
#include <ranges>
#include <utility>

#include <isoline/wasi/http/Guarded.hpp>

namespace isoline::wasi::http
{

namespace
{
    using Unit = typed::Unit;
    using SetResult = std::expected<Unit, Unit>;

    /// The index of `other` in Method and Scheme: their last case.
    constexpr auto OtherMethod = std::variant_size_v<Method> - 1;

    /// Whether @p byte may stand as it is in a path with query (RFC 3986 section 3.3, 3.4): pchar
    /// (unreserved, sub-delims, `:`, `@`, and `%` of an escape), `/` and `?`.
    [[nodiscard]] constexpr bool isPathByte(uint8_t byte) noexcept
    {
        constexpr auto Others = std::string_view { "-._~!$&'()*+,;=:@%/?" };
        return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z')
               || Others.contains(static_cast<char>(byte));
    }

    constexpr auto OtherScheme = std::variant_size_v<Scheme> - 1;

    [[nodiscard]] constexpr bool isAlpha(char character) noexcept
    {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
    }

    [[nodiscard]] constexpr bool isDigit(char character) noexcept
    {
        return character >= '0' && character <= '9';
    }

    [[nodiscard]] constexpr bool isHexDigit(char character) noexcept
    {
        return isDigit(character) || (character >= 'a' && character <= 'f')
               || (character >= 'A' && character <= 'F');
    }

    /// RFC 3986 unreserved, sub-delims, and the extra characters @p extra.
    [[nodiscard]] constexpr bool isPlain(char character, std::string_view extra) noexcept
    {
        constexpr auto Unreserved = std::string_view { "-._~" };
        constexpr auto SubDelims = std::string_view { "!$&'()*+,;=" };
        return isAlpha(character) || isDigit(character) || Unreserved.contains(character)
               || SubDelims.contains(character) || extra.contains(character);
    }

    /// Whether @p text is unreserved, sub-delims, @p extra and percent-encodings only.
    [[nodiscard]] bool isEncoded(std::string_view text, std::string_view extra) noexcept
    {
        while (!text.empty())
        {
            if (text.front() == '%')
            {
                if (text.size() < 3 || !isHexDigit(text[1]) || !isHexDigit(text[2]))
                    return false;
                text.remove_prefix(3);
            }
            else if (isPlain(text.front(), extra))
                text.remove_prefix(1);
            else
                return false;
        }
        return true;
    }

    /// Whether @p text is a port: digits, at most 65535 (empty is allowed, RFC 3986).
    [[nodiscard]] bool isPort(std::string_view text) noexcept
    {
        if (text.empty())
            return true;
        if (!std::ranges::all_of(text, isDigit))
            return false;
        auto value = uint32_t { 0 };
        auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        return error == std::errc {} && end == text.data() + text.size() && value <= 65'535;
    }

    /// Whether @p text is an IP literal's inside (between the brackets): hex digits, colons and dots, or an
    /// IPvFuture.
    [[nodiscard]] bool isIpLiteral(std::string_view text) noexcept
    {
        if (text.empty())
            return false;
        if (text.front() == 'v' || text.front() == 'V')
            return isEncoded(text.substr(1), ":");
        return std::ranges::all_of(text, [](char character) {
            return isHexDigit(character) || character == ':' || character == '.';
        });
    }

    /// The SetResult of @p accepted.
    [[nodiscard]] SetResult setResult(bool accepted)
    {
        if (accepted)
            return Unit {};
        return std::unexpected { Unit {} };
    }

    /// The `request-options-error` result of @p refusal.
    [[nodiscard]] std::unexpected<RequestOptionsError> refused(OptionsRefusal refusal)
    {
        return std::unexpected { optionsErrorOf(refusal) };
    }
} // namespace

std::string methodToken(Method const& method)
{
    if (auto const* other = std::get_if<OtherMethod>(&method))
        return other->value;
    return std::string { MethodRows.at(method.index()).token };
}

bool isValidMethod(Method const& method)
{
    auto const* other = std::get_if<OtherMethod>(&method);
    return other == nullptr || core::http::Method::parse(other->value).has_value();
}

bool isValidAuthority(std::string_view text)
{
    if (auto const at = text.rfind('@'); at != std::string_view::npos)
    {
        if (!isEncoded(text.substr(0, at), ":"))
            return false;
        text.remove_prefix(at + 1);
    }
    if (text.starts_with('['))
    {
        auto const close = text.find(']');
        if (close == std::string_view::npos || !isIpLiteral(text.substr(1, close - 1)))
            return false;
        auto const rest = text.substr(close + 1);
        return rest.empty() || (rest.front() == ':' && isPort(rest.substr(1)));
    }
    auto host = text;
    if (auto const colon = text.rfind(':'); colon != std::string_view::npos)
    {
        if (!isPort(text.substr(colon + 1)))
            return false;
        host = text.substr(0, colon);
    }
    return !host.empty() && isEncoded(host, "");
}

std::string wireTargetOf(std::optional<std::string_view> pathWithQuery)
{
    auto const text = pathWithQuery.value_or("");
    auto target = std::string { text.starts_with('/') ? "" : "/" };
    for (auto const at: std::views::iota(std::size_t { 0 }, text.size()))
    {
        auto const byte = static_cast<uint8_t>(text[at]);
        auto const isEscape =
            byte == '%' && at + 2 < text.size() && isHexDigit(text[at + 1]) && isHexDigit(text[at + 2]);
        if (isPathByte(byte) && (byte != '%' || isEscape))
            target.push_back(static_cast<char>(byte));
        else
            target += std::format("%{:02X}", byte);
    }
    return target;
}

bool isValidPathWithQuery(std::string_view text)
{
    if (text.empty())
        return true;
    if (!text.starts_with('/') && !text.starts_with('?'))
        return false;
    return std::ranges::all_of(text, [](char character) {
        auto const byte = static_cast<uint8_t>(character);
        return isPathByte(byte) || byte >= 0x80;
    });
}

Method normalizedMethod(Method method)
{
    auto const* other = std::get_if<OtherMethod>(&method);
    if (other == nullptr)
        return method;
    auto const row = std::ranges::find(MethodRows, std::string_view { other->value }, &MethodRow::token);
    if (row == MethodRows.end())
        return method;
    // MethodRows lists the cases before `other`, in their order.
    auto const cases = []<std::size_t... Index>(std::index_sequence<Index...>) {
        return std::array<Method, MethodRows.size()> { Method { std::in_place_index<Index> }... };
    }(std::make_index_sequence<MethodRows.size()> {});
    return cases.at(static_cast<std::size_t>(std::ranges::distance(MethodRows.begin(), row)));
}

Scheme normalizedScheme(Scheme scheme)
{
    auto const* other = std::get_if<OtherScheme>(&scheme);
    if (other == nullptr)
        return scheme;
    // The cases before `other` are HTTP and HTTPS, in that order.
    if (other->value == "http")
        return Scheme { std::in_place_index<0> };
    if (other->value == "https")
        return Scheme { std::in_place_index<1> };
    return scheme;
}

bool isValidScheme(Scheme const& scheme)
{
    auto const* other = std::get_if<OtherScheme>(&scheme);
    if (other == nullptr)
        return true;
    auto const& text = other->value;
    return !text.empty() && isAlpha(text.front()) && std::ranges::all_of(text, [](char character) {
        return isAlpha(character) || isDigit(character) || character == '+' || character == '-'
               || character == '.';
    });
}

typed::HostResult<typed::Own<generated::http::types::IFields>> immutableFields(
    typed::HostCall& call, std::shared_ptr<FieldsData> data, FieldsEnvironment const& environment)
{
    return guarded([&]() -> typed::HostResult<typed::Own<generated::http::types::IFields>> {
        return call.adopt<generated::http::types::IFields>(
            environment.type,
            std::make_unique<HostFields>(std::move(data), FieldsMutability::Immutable, environment));
    });
}

// ----- request-options -----

HostRequestOptions::HostRequestOptions(std::shared_ptr<OptionsData> data,
                                       OptionsMutability mutability,
                                       component::api::HostResourceType type):
    _data { std::move(data) }, _mutability { mutability }, _type { std::move(type) }
{
}

std::expected<Unit, RequestOptionsError> HostRequestOptions::setTimeout(
    std::optional<Duration> OptionsData::* member, std::optional<Duration> duration)
{
    if (_mutability == OptionsMutability::Immutable)
        return refused(OptionsRefusal::Immutable);
    (*_data).*member = duration;
    return Unit {};
}

typed::HostResult<std::optional<Duration>> HostRequestOptions::getConnectTimeout(
    typed::HostCall& /*call*/) noexcept
{
    return _data->connect;
}

typed::HostResult<std::expected<Unit, RequestOptionsError>> HostRequestOptions::setConnectTimeout(
    typed::HostCall& /*call*/, std::optional<Duration> duration) noexcept
{
    return guarded([&] {
        return typed::HostResult<std::expected<Unit, RequestOptionsError>> { setTimeout(&OptionsData::connect,
                                                                                        duration) };
    });
}

typed::HostResult<std::optional<Duration>> HostRequestOptions::getFirstByteTimeout(
    typed::HostCall& /*call*/) noexcept
{
    return _data->firstByte;
}

typed::HostResult<std::expected<Unit, RequestOptionsError>> HostRequestOptions::setFirstByteTimeout(
    typed::HostCall& /*call*/, std::optional<Duration> duration) noexcept
{
    return guarded([&] {
        return typed::HostResult<std::expected<Unit, RequestOptionsError>> { setTimeout(
            &OptionsData::firstByte, duration) };
    });
}

typed::HostResult<std::optional<Duration>> HostRequestOptions::getBetweenBytesTimeout(
    typed::HostCall& /*call*/) noexcept
{
    return _data->betweenBytes;
}

typed::HostResult<std::expected<Unit, RequestOptionsError>> HostRequestOptions::setBetweenBytesTimeout(
    typed::HostCall& /*call*/, std::optional<Duration> duration) noexcept
{
    return guarded([&] {
        return typed::HostResult<std::expected<Unit, RequestOptionsError>> { setTimeout(
            &OptionsData::betweenBytes, duration) };
    });
}

typed::HostResult<typed::Own<generated::http::types::IRequestOptions>> HostRequestOptions::clone(
    typed::HostCall& call) noexcept
{
    return guarded([&]() -> typed::HostResult<typed::Own<generated::http::types::IRequestOptions>> {
        return call.adopt<generated::http::types::IRequestOptions>(
            _type,
            std::make_unique<HostRequestOptions>(
                std::make_shared<OptionsData>(*_data), OptionsMutability::Mutable, _type));
    });
}

// ----- request -----

std::size_t heldBytesOf(RequestLine const& line) noexcept
{
    auto const otherOf = [](auto const& variant) -> std::size_t {
        auto const* const other = std::get_if<typed::Case<"other", std::string>>(&variant);
        return other != nullptr ? other->value.size() : 0;
    };
    auto bytes = otherOf(line.method);
    if (line.pathWithQuery)
        bytes += line.pathWithQuery->size();
    if (line.scheme)
        bytes += otherOf(*line.scheme);
    if (line.authority)
        bytes += line.authority->size();
    return bytes;
}

std::size_t requestHeldBytes(RequestLine const& line) noexcept
{
    return sizeof(HostRequest) + heldBytesOf(line);
}

HostRequest::HostRequest(RequestLine line,
                         std::shared_ptr<FieldsData> headers,
                         std::shared_ptr<OptionsData> options,
                         MessageBody body,
                         MessageEnvironment environment,
                         HostBytesCharge charge):
    _line { std::move(line) },
    _headers { std::move(headers) },
    _options { std::move(options) },
    _body { std::move(body) },
    _environment { std::move(environment) },
    _charge { std::move(charge) }
{
}

std::expected<typed::Unit, typed::Unit> HostRequest::changeLine(RequestLine next) noexcept
{
    if (_charge.resize(requestHeldBytes(next)) == BudgetAnswer::Refused)
        return std::unexpected { typed::Unit {} };
    _line = std::move(next);
    return typed::Unit {};
}

typed::HostResult<Method> HostRequest::getMethod(typed::HostCall& /*call*/) noexcept
{
    return guarded([&] { return typed::HostResult<Method> { _line.method }; });
}

typed::HostResult<SetResult> HostRequest::setMethod(typed::HostCall& /*call*/, Method method) noexcept
{
    return guarded([&] {
        if (!isValidMethod(method))
            return typed::HostResult<SetResult> { setResult(false) };
        auto next = _line;
        next.method = normalizedMethod(std::move(method));
        return typed::HostResult<SetResult> { changeLine(std::move(next)) };
    });
}

typed::HostResult<std::optional<std::string>> HostRequest::getPathWithQuery(
    typed::HostCall& /*call*/) noexcept
{
    return guarded([&] { return typed::HostResult<std::optional<std::string>> { _line.pathWithQuery }; });
}

typed::HostResult<SetResult> HostRequest::setPathWithQuery(typed::HostCall& /*call*/,
                                                           std::optional<std::string> pathWithQuery) noexcept
{
    return guarded([&] {
        if (pathWithQuery && !isValidPathWithQuery(*pathWithQuery))
            return typed::HostResult<SetResult> { setResult(false) };
        auto next = _line;
        next.pathWithQuery = pathWithQuery && pathWithQuery->empty() ? std::optional<std::string> { "/" }
                                                                     : std::move(pathWithQuery);
        return typed::HostResult<SetResult> { changeLine(std::move(next)) };
    });
}

typed::HostResult<std::optional<Scheme>> HostRequest::getScheme(typed::HostCall& /*call*/) noexcept
{
    return guarded([&] { return typed::HostResult<std::optional<Scheme>> { _line.scheme }; });
}

typed::HostResult<SetResult> HostRequest::setScheme(typed::HostCall& /*call*/,
                                                    std::optional<Scheme> scheme) noexcept
{
    return guarded([&] {
        if (scheme && !isValidScheme(*scheme))
            return typed::HostResult<SetResult> { setResult(false) };
        auto next = _line;
        next.scheme = scheme ? std::optional { normalizedScheme(std::move(*scheme)) } : std::nullopt;
        return typed::HostResult<SetResult> { changeLine(std::move(next)) };
    });
}

typed::HostResult<std::optional<std::string>> HostRequest::getAuthority(typed::HostCall& /*call*/) noexcept
{
    return guarded([&] { return typed::HostResult<std::optional<std::string>> { _line.authority }; });
}

typed::HostResult<SetResult> HostRequest::setAuthority(typed::HostCall& /*call*/,
                                                       std::optional<std::string> authority) noexcept
{
    return guarded([&] {
        if (authority && !isValidAuthority(*authority))
            return typed::HostResult<SetResult> { setResult(false) };
        auto next = _line;
        next.authority = std::move(authority);
        return typed::HostResult<SetResult> { changeLine(std::move(next)) };
    });
}

typed::HostResult<std::optional<typed::Own<generated::http::types::IRequestOptions>>> HostRequest::getOptions(
    typed::HostCall& call) noexcept
{
    using Result = std::optional<typed::Own<generated::http::types::IRequestOptions>>;
    if (_options == nullptr)
        return Result {};
    return guarded([&]() -> typed::HostResult<Result> {
        return call
            .adopt<generated::http::types::IRequestOptions>(
                _environment.requestOptionsType,
                std::make_unique<HostRequestOptions>(
                    _options, OptionsMutability::Immutable, _environment.requestOptionsType))
            .transform([](auto own) { return Result { std::move(own) }; });
    });
}

typed::HostResult<typed::Own<generated::http::types::IFields>> HostRequest::getHeaders(
    typed::HostCall& call) noexcept
{
    return immutableFields(call, _headers, _environment.fields());
}

// ----- response -----

HostResponse::HostResponse(StatusCode status,
                           std::shared_ptr<FieldsData> headers,
                           MessageBody body,
                           MessageEnvironment environment,
                           HostBytesCharge charge):
    _status { status },
    _headers { std::move(headers) },
    _body { std::move(body) },
    _environment { std::move(environment) },
    _charge { std::move(charge) }
{
}

typed::HostResult<StatusCode> HostResponse::getStatusCode(typed::HostCall& /*call*/) noexcept
{
    return _status;
}

typed::HostResult<SetResult> HostResponse::setStatusCode(typed::HostCall& /*call*/,
                                                         StatusCode statusCode) noexcept
{
    auto const accepted = isValidStatus(statusCode);
    if (accepted)
        _status = statusCode;
    return setResult(accepted);
}

typed::HostResult<typed::Own<generated::http::types::IFields>> HostResponse::getHeaders(
    typed::HostCall& call) noexcept
{
    return immutableFields(call, _headers, _environment.fields());
}

} // namespace isoline::wasi::http
