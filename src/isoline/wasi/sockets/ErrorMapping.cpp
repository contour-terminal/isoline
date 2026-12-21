// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/sockets/ErrorMapping.hpp>

#include <algorithm>
#include <cstddef>
#include <tuple>
#include <utility>
#include <variant>

namespace isoline::wasi::sockets
{

namespace
{
    namespace lookup = generated::sockets::ipNameLookup;
    namespace typed = component::api::typed;
    namespace types = generated::sockets::types;

    /// Whether every alternative of the error-code carries the label SocketErrorLabels gives its enumerator.
    template <std::size_t... Index>
    [[nodiscard]] consteval bool labelsMatch(std::index_sequence<Index...> /*indices*/) noexcept
    {
        return ((std::variant_alternative_t<Index, types::ErrorCode>::Label == SocketErrorLabels[Index])
                && ...);
    }
    static_assert(std::variant_size_v<types::ErrorCode> == SocketErrorLabels.size(),
                  "SocketError must hold one enumerator per case of wasi:sockets/types' error-code");
    static_assert(labelsMatch(std::make_index_sequence<SocketErrorLabels.size()> {}),
                  "SocketError's enumerators must follow the WIT's cases in order");

    /// The error-code whose case is the @p index -th, its payload empty.
    template <std::size_t... Index>
    [[nodiscard]] types::ErrorCode caseAt(std::size_t index, std::index_sequence<Index...> /*indices*/)
    {
        auto code = types::ErrorCode {};
        std::ignore = ((index == Index ? (code.template emplace<Index>(), true) : false) || ...);
        return code;
    }
} // namespace

lookup::ErrorCode lookupErrorCodeOf(LookupError error, std::optional<std::string> words)
{
    switch (error)
    {
        case LookupError::AccessDenied: return typed::Case<"access-denied", typed::Unit> {};
        case LookupError::InvalidArgument: return typed::Case<"invalid-argument", typed::Unit> {};
        case LookupError::NameUnresolvable: return typed::Case<"name-unresolvable", typed::Unit> {};
        case LookupError::TemporaryResolverFailure:
            return typed::Case<"temporary-resolver-failure", typed::Unit> {};
        case LookupError::PermanentResolverFailure:
            return typed::Case<"permanent-resolver-failure", typed::Unit> {};
        case LookupError::Other: break;
    }
    return typed::Case<"other", std::optional<std::string>> { std::move(words) };
}

lookup::ErrorCode lookupErrorOf(core::net::NetError const& error)
{
    auto const index = static_cast<std::size_t>(std::to_underlying(error.code));
    auto const to = index < LookupErrorRows.size() ? LookupErrorRows[index].to : LookupError::Other;
    return lookupErrorCodeOf(to, error.toString());
}

SocketError socketErrorOf(core::net::NetError const& error) noexcept
{
    if (error.code == core::net::NetErrorCode::SystemError)
    {
        auto const rows = socketSystemRows();
        auto const row = std::ranges::find(rows, error.systemCode, &SocketSystemRow::systemCode);
        if (row != rows.end())
            return row->to;
    }
    auto const index = static_cast<std::size_t>(std::to_underlying(error.code));
    return index < SocketErrorRows.size() ? SocketErrorRows[index].to : SocketError::Other;
}

types::ErrorCode socketErrorCodeOf(SocketError error, std::optional<std::string> words)
{
    auto code = caseAt(std::to_underlying(error), std::make_index_sequence<SocketErrorLabels.size()> {});
    if (auto* const other = std::get_if<typed::Case<"other", std::optional<std::string>>>(&code))
        other->value = std::move(words);
    return code;
}

types::ErrorCode socketErrorCodeOf(SocketError error)
{
    return socketErrorCodeOf(error, std::nullopt);
}

types::ErrorCode socketErrorCodeOf(core::net::NetError const& error)
{
    return socketErrorCodeOf(socketErrorOf(error), error.toString());
}

} // namespace isoline::wasi::sockets
