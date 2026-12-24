// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/ErrorMapping.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>

namespace isoline::wasi::http
{

namespace
{
    namespace types = generated::http::types;

    /// @p size narrowed to the u32 a section-size or field-size payload carries (saturating).
    [[nodiscard]] std::optional<uint32_t> narrowed(std::optional<uint64_t> size)
    {
        return size.transform([](uint64_t value) {
            return static_cast<uint32_t>(std::min<uint64_t>(value, std::numeric_limits<uint32_t>::max()));
        });
    }

    /// @p text as an optional: none when empty.
    [[nodiscard]] std::optional<std::string> unlessEmpty(std::string const& text)
    {
        if (text.empty())
            return std::nullopt;
        return text;
    }

    /// The field-size payload of @p error.
    [[nodiscard]] types::FieldSizePayload fieldSizeOf(core::http::HttpError const& error)
    {
        return types::FieldSizePayload { .fieldName = error.fieldName, .fieldSize = narrowed(error.size) };
    }

    /// The payload of type @p Payload @p error carries (the P13 map's payload column).
    template <typename Payload>
    [[nodiscard]] Payload payloadOf(core::http::HttpError const& error)
    {
        if constexpr (std::is_same_v<Payload, typed::Unit>)
            return typed::Unit {};
        else if constexpr (std::is_same_v<Payload, types::DnsErrorPayload>)
            return types::DnsErrorPayload { .rcode = error.dnsRcode, .infoCode = error.dnsInfoCode };
        else if constexpr (std::is_same_v<Payload, types::TlsAlertReceivedPayload>)
            return types::TlsAlertReceivedPayload {
                .alertId = error.tls.and_then([](auto const& tls) { return tls.alert; }),
                .alertMessage = error.tls.and_then([](auto const& tls) { return unlessEmpty(tls.message); }),
            };
        else if constexpr (std::is_same_v<Payload, std::optional<uint64_t>>)
            return error.size;
        else if constexpr (std::is_same_v<Payload, std::optional<uint32_t>>)
            return narrowed(error.size);
        else if constexpr (std::is_same_v<Payload, types::FieldSizePayload>)
            return fieldSizeOf(error);
        else if constexpr (std::is_same_v<Payload, std::optional<types::FieldSizePayload>>)
        {
            if (!error.fieldName && !error.size)
                return std::nullopt;
            return fieldSizeOf(error);
        }
        else
        {
            static_assert(std::is_same_v<Payload, std::optional<std::string>>,
                          "a payload type without a row");
            // internal-error carries the detail; the two coding cases their coding.
            if (error.code == core::http::HttpErrorCode::InternalError)
                return unlessEmpty(error.detail);
            return error.coding;
        }
    }

    /// Fills @p error from the payload @p payload of its case.
    template <typename Payload>
    void fillFrom(core::http::HttpError& error, Payload const& payload)
    {
        if constexpr (std::is_same_v<Payload, typed::Unit>)
            return;
        else if constexpr (std::is_same_v<Payload, types::DnsErrorPayload>)
        {
            error.dnsRcode = payload.rcode;
            error.dnsInfoCode = payload.infoCode;
        }
        else if constexpr (std::is_same_v<Payload, types::TlsAlertReceivedPayload>)
            error.tls = core::net::TlsFailure { .kind = core::net::TlsFailureKind::AlertReceived,
                                                .alert = payload.alertId,
                                                .message = payload.alertMessage.value_or(std::string {}) };
        else if constexpr (std::is_same_v<Payload, std::optional<uint64_t>>)
            error.size = payload;
        else if constexpr (std::is_same_v<Payload, std::optional<uint32_t>>)
            error.size = payload.transform([](uint32_t value) { return uint64_t { value }; });
        else if constexpr (std::is_same_v<Payload, types::FieldSizePayload>)
        {
            error.fieldName = payload.fieldName;
            error.size = payload.fieldSize.transform([](uint32_t value) { return uint64_t { value }; });
        }
        else if constexpr (std::is_same_v<Payload, std::optional<types::FieldSizePayload>>)
        {
            if (payload)
                fillFrom(error, *payload);
        }
        else
        {
            static_assert(std::is_same_v<Payload, std::optional<std::string>>,
                          "a payload type without a row");
            if (error.code == core::http::HttpErrorCode::InternalError)
                error.detail = payload.value_or(std::string {});
            else
                error.coding = payload;
        }
    }

    /// The ErrorCode of case @p Index for @p error.
    template <std::size_t Index>
    [[nodiscard]] ErrorCode makeErrorCode(core::http::HttpError const& error)
    {
        using Case = std::variant_alternative_t<Index, ErrorCode>;
        return ErrorCode { std::in_place_index<Index>,
                           Case { .value = payloadOf<typename Case::Payload>(error) } };
    }

    /// The ErrorCode of case @p index for @p error, from a table of every case's maker.
    template <std::size_t... Index>
    [[nodiscard]] ErrorCode errorCodeAt(std::size_t index,
                                        core::http::HttpError const& error,
                                        std::index_sequence<Index...> /*cases*/)
    {
        using Maker = ErrorCode (*)(core::http::HttpError const&);
        static constexpr auto Makers = std::array<Maker, sizeof...(Index)> { &makeErrorCode<Index>... };
        return Makers.at(index)(error);
    }

    /// The case index of each row, in the rows' order.
    constexpr auto HttpRowCases = [] {
        auto cases = std::array<std::size_t, HttpErrorRows.size()> {};
        for (auto const& [index, row]: std::views::zip(std::views::iota(std::size_t { 0 }), HttpErrorRows))
            cases.at(index) = caseIndexOf<ErrorCode>(row.to);
        return cases;
    }();

    /// The unit case of @p Variant labelled @p label (which every caller's rows assert exists).
    template <typename Variant, std::size_t... Index>
    [[nodiscard]] Variant unitCase(std::string_view label, std::index_sequence<Index...> /*cases*/)
    {
        using Maker = Variant (*)();
        static constexpr auto Makers = std::array<Maker, sizeof...(Index)> { []() -> Variant {
            using Case = std::variant_alternative_t<Index, Variant>;
            return Variant { std::in_place_index<Index>, Case {} };
        }... };
        return Makers.at(caseIndexOf<Variant>(label))();
    }
} // namespace

ErrorCode errorCodeOf(core::http::HttpError const& error)
{
    auto index = static_cast<std::size_t>(error.code);
    if (index >= HttpErrorRows.size())
        index = static_cast<std::size_t>(core::http::HttpErrorCode::InternalError);
    return errorCodeAt(
        HttpRowCases.at(index), error, std::make_index_sequence<std::variant_size_v<ErrorCode>> {});
}

core::http::HttpError httpErrorOf(ErrorCode const& error)
{
    auto result = core::http::HttpError {};
    auto const row = std::ranges::find(HttpRowCases, error.index());
    result.code = HttpErrorRows.at(static_cast<std::size_t>(row - HttpRowCases.begin())).from;
    std::visit([&result](auto const& alternative) { fillFrom(result, alternative.value); }, error);
    return result;
}

HeaderError headerErrorOf(HeaderRefusal refusal)
{
    return unitCase<HeaderError>(HeaderErrorRows.at(std::to_underlying(refusal)).to,
                                 std::make_index_sequence<std::variant_size_v<HeaderError>> {});
}

RequestOptionsError optionsErrorOf(OptionsRefusal refusal)
{
    return unitCase<RequestOptionsError>(
        RequestOptionsErrorRows.at(std::to_underlying(refusal)).to,
        std::make_index_sequence<std::variant_size_v<RequestOptionsError>> {});
}

} // namespace isoline::wasi::http
