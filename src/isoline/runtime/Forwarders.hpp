// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include <isoline/binary/Module.hpp>

namespace isoline::runtime
{

/// What a forwarder calls: one fixed element of one table of its module, through call_indirect.
///
/// A forwarder is a function that declares no locals and whose body is local.get of each of its parameters,
/// in order, the element's index as a constant, call_indirect and end: it passes its arguments on unchanged
/// and returns what the element returns. wit-component's shim module is made of them, one per import of a
/// component's main module that takes a memory or a realloc, so that the main module can import a function
/// whose canonical options name the main module's own memory, which exists only once it is instantiated.
struct Forwarder
{
    uint32_t table = 0;     ///< The table's index in the module.
    uint64_t element = 0;   ///< The element's index in the table.
    uint32_t typeIndex = 0; ///< The type call_indirect checks the element against, as the module names it.

    bool operator==(Forwarder const&) const = default;
};

/// The forwarder function @p codeIndex of @p module is.
/// @param module The module.
/// @param codeIndex The function's index in the code section (checked: in range).
/// @return What it forwards to; none when it is no forwarder.
[[nodiscard]] std::optional<Forwarder> forwarderOf(binary::Module const& module, uint32_t codeIndex) noexcept;

/// The tables code of @p module writes: each it names as the table an instruction of TableWrites changes
/// (table.set, table.grow, table.fill, table.copy's destination, table.init), in one scan of its code. An
/// active element segment writes a table only while the module is instantiated, so it is not counted.
/// @param module The module.
/// @return Their indices in the module, imported or defined, ascending and each once: the tables some
///         function of the module may change once the module is instantiated.
/// @throws std::bad_alloc When they cannot be stored.
[[nodiscard]] std::vector<uint32_t> writtenTables(binary::Module const& module);

/// What Store::bindForwarder() did with a function import.
enum class ForwarderBinding : uint8_t
{
    NotForwarder, ///< The function bound to the import is a host function or no forwarder: kept.
    Unfilled,     ///< The forwarder's element is past the table's end, or null: kept, so a call traps there.
    TypeMismatch, ///< The element's function is not of the forwarder's type: kept, so a call traps there.
    Bound,        ///< The import is bound to the element's function itself.
};

} // namespace isoline::runtime
