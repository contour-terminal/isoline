// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

/// A module of the program, and what is known of its code.
struct ModuleView
{
    std::string name {};                                ///< For people.
    std::string symbolStatus {};                        ///< What is known of its source, for people.
    api::Module module;                                 ///< It.
    std::optional<debug::CodeMap> map {};               ///< Nothing for a module without debug code.
    std::unique_ptr<symbols::ISymbolSource> symbols {}; ///< Null where it has no source.
};

/// The place of the first module that has the code of another one. A program may list a module twice, whose
/// code stops as one: what is kept by module is kept by the first.
/// @param modules The modules.
/// @param module The place of one of them.
[[nodiscard]] inline std::size_t firstWithCodeOf(std::span<ModuleView const> modules, std::size_t module)
{
    auto const found = std::ranges::find_if(
        modules, [&](ModuleView const& each) { return each.module.code() == modules[module].module.code(); });
    return static_cast<std::size_t>(found - modules.begin());
}

} // namespace isoline::dap::detail
