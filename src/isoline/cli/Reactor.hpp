// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <string_view>
#include <variant>

#include <isoline/api/Module.hpp>
#include <isoline/api/Types.hpp>

// WASI's application ABI (legacy, "reactor"): a core module that exports `_initialize` is initialized by one
// call of it, before any other of its exports is called. It is where a C++ module runs its global
// constructors. Header only, so that a test of the debug server, which `cli` links, decides alike.
namespace isoline::cli
{

/// The export that initializes a reactor.
inline constexpr auto ReactorInitializer = std::string_view { "_initialize" };

/// Whether `_initialize` is to be called before one export of a module is.
/// @param module The module.
/// @param invoked The export that is to be called.
/// @return Whether @p module exports `_initialize` as a function without parameters and results, @p invoked
/// is
///         not that function, and the module exports no function `_start`, which would make it a command.
[[nodiscard]] inline bool initializesBefore(api::Module const& module, std::string_view invoked)
{
    auto const exports = module.exports();
    auto const functionType = [&exports](std::string_view name) -> api::FuncType const* {
        auto const found = std::ranges::find(exports, name, &api::ExportDescription::name);
        if (found == exports.end())
            return nullptr;
        auto const* const type = std::get_if<api::FuncType const*>(&found->type);
        return type == nullptr ? nullptr : *type;
    };
    if (invoked == ReactorInitializer || functionType("_start") != nullptr)
        return false;
    auto const* const type = functionType(ReactorInitializer);
    return type != nullptr && type->params.empty() && type->results.empty();
}

} // namespace isoline::cli
