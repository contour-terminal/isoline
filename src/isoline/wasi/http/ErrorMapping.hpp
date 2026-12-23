// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:http's error mapping (P14b Tasks 11-12, the P13 map): core::http's HttpErrorCode is in the WIT
// `error-code`'s order, so HttpErrorRows holds one row per code at the index of its enumerator, naming the
// case it becomes; HeaderErrorRows and RequestOptionsErrorRows name the `header-error` and
// `request-options-error` case of each refusal the host's fields and request options make.

#include <core/http/Message.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/wasi/generated/http/types.hpp>

namespace isoline::wasi::http
{

namespace typed = ::isoline::component::api::typed;
using generated::http::types::ErrorCode;
using generated::http::types::HeaderError;
using generated::http::types::RequestOptionsError;

/// One row of HttpErrorRows.
struct HttpErrorRow
{
    core::http::HttpErrorCode from = core::http::HttpErrorCode::InternalError; ///< The code; the row's index.
    std::string_view to;                                                       ///< The WIT case it becomes.
};

/// Every HttpErrorCode, one row each, in enumerator order: the WIT `error-code`'s order (the P13 map).
inline constexpr auto HttpErrorRows = std::to_array<HttpErrorRow>({
    { .from = core::http::HttpErrorCode::DnsTimeout, .to = "DNS-timeout" },
    { .from = core::http::HttpErrorCode::DnsError, .to = "DNS-error" },
    { .from = core::http::HttpErrorCode::DestinationNotFound, .to = "destination-not-found" },
    { .from = core::http::HttpErrorCode::DestinationUnavailable, .to = "destination-unavailable" },
    { .from = core::http::HttpErrorCode::DestinationIpProhibited, .to = "destination-IP-prohibited" },
    { .from = core::http::HttpErrorCode::DestinationIpUnroutable, .to = "destination-IP-unroutable" },
    { .from = core::http::HttpErrorCode::ConnectionRefused, .to = "connection-refused" },
    { .from = core::http::HttpErrorCode::ConnectionTerminated, .to = "connection-terminated" },
    { .from = core::http::HttpErrorCode::ConnectionTimeout, .to = "connection-timeout" },
    { .from = core::http::HttpErrorCode::ConnectionReadTimeout, .to = "connection-read-timeout" },
    { .from = core::http::HttpErrorCode::ConnectionWriteTimeout, .to = "connection-write-timeout" },
    { .from = core::http::HttpErrorCode::ConnectionLimitReached, .to = "connection-limit-reached" },
    { .from = core::http::HttpErrorCode::TlsProtocolError, .to = "TLS-protocol-error" },
    { .from = core::http::HttpErrorCode::TlsCertificateError, .to = "TLS-certificate-error" },
    { .from = core::http::HttpErrorCode::TlsAlertReceived, .to = "TLS-alert-received" },
    { .from = core::http::HttpErrorCode::RequestDenied, .to = "HTTP-request-denied" },
    { .from = core::http::HttpErrorCode::RequestLengthRequired, .to = "HTTP-request-length-required" },
    { .from = core::http::HttpErrorCode::RequestBodySize, .to = "HTTP-request-body-size" },
    { .from = core::http::HttpErrorCode::RequestMethodInvalid, .to = "HTTP-request-method-invalid" },
    { .from = core::http::HttpErrorCode::RequestUriInvalid, .to = "HTTP-request-URI-invalid" },
    { .from = core::http::HttpErrorCode::RequestUriTooLong, .to = "HTTP-request-URI-too-long" },
    { .from = core::http::HttpErrorCode::RequestHeaderSectionSize, .to = "HTTP-request-header-section-size" },
    { .from = core::http::HttpErrorCode::RequestHeaderSize, .to = "HTTP-request-header-size" },
    { .from = core::http::HttpErrorCode::RequestTrailerSectionSize,
      .to = "HTTP-request-trailer-section-size" },
    { .from = core::http::HttpErrorCode::RequestTrailerSize, .to = "HTTP-request-trailer-size" },
    { .from = core::http::HttpErrorCode::ResponseIncomplete, .to = "HTTP-response-incomplete" },
    { .from = core::http::HttpErrorCode::ResponseHeaderSectionSize,
      .to = "HTTP-response-header-section-size" },
    { .from = core::http::HttpErrorCode::ResponseHeaderSize, .to = "HTTP-response-header-size" },
    { .from = core::http::HttpErrorCode::ResponseBodySize, .to = "HTTP-response-body-size" },
    { .from = core::http::HttpErrorCode::ResponseTrailerSectionSize,
      .to = "HTTP-response-trailer-section-size" },
    { .from = core::http::HttpErrorCode::ResponseTrailerSize, .to = "HTTP-response-trailer-size" },
    { .from = core::http::HttpErrorCode::ResponseTransferCoding, .to = "HTTP-response-transfer-coding" },
    { .from = core::http::HttpErrorCode::ResponseContentCoding, .to = "HTTP-response-content-coding" },
    { .from = core::http::HttpErrorCode::ResponseTimeout, .to = "HTTP-response-timeout" },
    { .from = core::http::HttpErrorCode::UpgradeFailed, .to = "HTTP-upgrade-failed" },
    { .from = core::http::HttpErrorCode::ProtocolError, .to = "HTTP-protocol-error" },
    { .from = core::http::HttpErrorCode::LoopDetected, .to = "loop-detected" },
    { .from = core::http::HttpErrorCode::ConfigurationError, .to = "configuration-error" },
    { .from = core::http::HttpErrorCode::InternalError, .to = "internal-error" },
});

/// The last HttpErrorCode before Last: a code core-cpp adds after it fails the assertion below.
inline constexpr auto LastHttpErrorCode = core::http::HttpErrorCode::InternalError;
static_assert(std::to_underlying(LastHttpErrorCode) + 1
                  == std::to_underlying(core::http::HttpErrorCode::Last),
              "an HttpErrorCode was added: give it a row in HttpErrorRows");
static_assert(meta::firstMisplacedRow<LastHttpErrorCode>(HttpErrorRows, &HttpErrorRow::from)
                  == meta::NoMisplacedRow,
              "HttpErrorRows must hold one row per HttpErrorCode, at the index of its enumerator");

/// Why the host's fields refuse a mutation (D5): each a row of HeaderErrorRows.
enum class HeaderRefusal : uint8_t
{
    Immutable,     ///< The fields are an immutable child (`get-headers`, an incoming message's).
    InvalidSyntax, ///< The name is not a token, or a value holds what core::http::Fields refuses.
    Forbidden,     ///< The name is one of ForbiddenFieldRows.
    SizeExceeded,  ///< Past HttpLimits::maxHeadBytes or maxFields, or a line past maxFieldBytes.
};

/// One row of HeaderErrorRows.
struct HeaderErrorRow
{
    HeaderRefusal from = HeaderRefusal::Immutable; ///< The refusal; the row's index.
    std::string_view to;                           ///< The `header-error` case it becomes.
};

/// Every HeaderRefusal, one row each, in enumerator order (the P13 map's `header-error` table).
inline constexpr auto HeaderErrorRows = std::to_array<HeaderErrorRow>({
    { .from = HeaderRefusal::Immutable, .to = "immutable" },
    { .from = HeaderRefusal::InvalidSyntax, .to = "invalid-syntax" },
    { .from = HeaderRefusal::Forbidden, .to = "forbidden" },
    { .from = HeaderRefusal::SizeExceeded, .to = "size-exceeded" },
});
static_assert(meta::firstMisplacedRow<HeaderRefusal::SizeExceeded>(HeaderErrorRows, &HeaderErrorRow::from)
                  == meta::NoMisplacedRow,
              "HeaderErrorRows must hold one row per HeaderRefusal, at the index of its enumerator");

/// Why the host's request options refuse a mutation: each a row of RequestOptionsErrorRows. The host honours
/// every timeout, so `not-supported` has no refusal.
enum class OptionsRefusal : uint8_t
{
    Immutable, ///< The options are an immutable child (`request.get-options`).
};

/// One row of RequestOptionsErrorRows.
struct OptionsErrorRow
{
    OptionsRefusal from = OptionsRefusal::Immutable; ///< The refusal; the row's index.
    std::string_view to;                             ///< The `request-options-error` case it becomes.
};

/// Every OptionsRefusal, one row each (the P13 map's `request-options-error` table).
inline constexpr auto RequestOptionsErrorRows = std::to_array<OptionsErrorRow>({
    { .from = OptionsRefusal::Immutable, .to = "immutable" },
});
static_assert(meta::firstMisplacedRow<OptionsRefusal::Immutable>(RequestOptionsErrorRows,
                                                                 &OptionsErrorRow::from)
                  == meta::NoMisplacedRow,
              "RequestOptionsErrorRows must hold one row per OptionsRefusal, at the index of its enumerator");

namespace detail
{
    /// The index of @p Variant's case labelled @p label; the variant's size when none is.
    template <typename Variant, std::size_t... Index>
    [[nodiscard]] constexpr std::size_t caseIndexOf(std::string_view label,
                                                    std::index_sequence<Index...> /*cases*/)
    {
        auto found = sizeof...(Index);
        for (auto const [index, caseLabel]:
             std::views::zip(std::views::iota(std::size_t { 0 }),
                             std::array { std::variant_alternative_t<Index, Variant>::Label... }))
            if (caseLabel == label && found == sizeof...(Index))
                found = index;
        return found;
    }
} // namespace detail

/// The index of @p Variant's case labelled @p label; the variant's size when none is.
template <typename Variant>
[[nodiscard]] constexpr std::size_t caseIndexOf(std::string_view label)
{
    return detail::caseIndexOf<Variant>(label, std::make_index_sequence<std::variant_size_v<Variant>> {});
}

/// Whether every row of @p rows names a case of @p Variant.
template <typename Variant, typename Rows>
[[nodiscard]] constexpr bool rowsNameCases(Rows const& rows)
{
    return std::ranges::all_of(
        rows, [](auto const& row) { return caseIndexOf<Variant>(row.to) < std::variant_size_v<Variant>; });
}
static_assert(rowsNameCases<ErrorCode>(HttpErrorRows),
              "every HttpErrorRows row must name an error-code case");
static_assert(rowsNameCases<HeaderError>(HeaderErrorRows), "every HeaderErrorRows row must name a case");
static_assert(rowsNameCases<RequestOptionsError>(RequestOptionsErrorRows),
              "every RequestOptionsErrorRows row must name a case");

/// What the guest is told of @p error: its code's case, with the payload the case carries.
[[nodiscard]] ErrorCode errorCodeOf(core::http::HttpError const& error);

/// What core::http is told of @p error, a guest's: the case's code and its payload (the inverse of
/// errorCodeOf()).
[[nodiscard]] core::http::HttpError httpErrorOf(ErrorCode const& error);

/// The `header-error` of @p refusal.
[[nodiscard]] HeaderError headerErrorOf(HeaderRefusal refusal);

/// The `request-options-error` of @p refusal.
[[nodiscard]] RequestOptionsError optionsErrorOf(OptionsRefusal refusal);

} // namespace isoline::wasi::http
