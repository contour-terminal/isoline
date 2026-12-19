// SPDX-License-Identifier: Apache-2.0
#include <array>

#include <isoline/interpreter/AggregateOperations.hpp>
#include <isoline/interpreter/TailCall.hpp>

namespace isoline::interpreter
{

std::array<Handler, OperationCount> const& aggregateHandlers() noexcept
{
    static constexpr auto Handlers = familyHandlers<OperationFamily::Aggregates>();
    return Handlers;
}

} // namespace isoline::interpreter
