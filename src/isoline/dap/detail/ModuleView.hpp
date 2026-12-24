// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <optional>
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

} // namespace isoline::dap::detail
