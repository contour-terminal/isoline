// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/sockets/ErrorMapping.hpp>

#include <utility>

namespace isoline::wasi::sockets
{

namespace
{
    namespace lookup = generated::sockets::ipNameLookup;
    namespace typed = component::api::typed;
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

} // namespace isoline::wasi::sockets
