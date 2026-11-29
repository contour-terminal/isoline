// SPDX-License-Identifier: Apache-2.0
#pragma once

// The code map: what each run of a module's compiled code is, in code order (the pad, every function, the
// entry trampoline, its trap exit, then every entry adapter), with the name a person or a profiler knows it
// by. It is the artifact's own metadata (CompiledCode's offsets) named from the module's name section, and
// what the perf map, the jitdump records (execution/Profiler.hpp) and the code dumps (CodeDump.hpp) are
// written from. The runtime stubs generated code calls are no part of it: they are the library's C++
// functions, which a profiler symbolizes from the binary's own symbols.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/compiler/CompiledCode.hpp>

namespace isoline::compiler
{

/// What a run of a module's code is.
enum class CodeRegionKind : uint8_t
{
    Pad,          ///< The bytes before the first entry, which nothing runs (LeadingPadBytes).
    Function,     ///< A function of the code section.
    Trampoline,   ///< The entry trampoline: how the host enters the module's code.
    TrapExit,     ///< The trap exit: where a trap leaves the module's code for the host.
    EntryAdapter, ///< A function's entry adapter, which the trampoline calls.
};

/// The last CodeRegionKind enumerator.
inline constexpr auto LastCodeRegionKind = CodeRegionKind::EntryAdapter;

/// One row of CodeRegionKinds: a kind and how the dumps name it.
struct CodeRegionKindRow
{
    CodeRegionKind kind;   ///< The kind; equal to the row's index.
    std::string_view name; ///< Its name in a code map's text.
};

/// Every CodeRegionKind, in enumerator order.
inline constexpr auto CodeRegionKinds = std::to_array<CodeRegionKindRow>({
    { .kind = CodeRegionKind::Pad, .name = "pad" },
    { .kind = CodeRegionKind::Function, .name = "function" },
    { .kind = CodeRegionKind::Trampoline, .name = "trampoline" },
    { .kind = CodeRegionKind::TrapExit, .name = "trap exit" },
    { .kind = CodeRegionKind::EntryAdapter, .name = "entry adapter" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: CodeRegionKinds)
            if (static_cast<std::size_t>(row.kind) != index++)
                return false;
        return index == static_cast<std::size_t>(LastCodeRegionKind) + 1;
    }(),
    "CodeRegionKinds must hold one row per CodeRegionKind, at the index of its enumerator");

/// The name of @p kind (CodeRegionKinds).
[[nodiscard]] constexpr std::string_view nameOf(CodeRegionKind kind) noexcept
{
    return CodeRegionKinds[static_cast<std::size_t>(kind)].name;
}

/// One run of a module's code.
struct CodeRegion
{
    CodeRegionKind kind = CodeRegionKind::Pad; ///< What it is.
    /// The function of a Function or an EntryAdapter region, in the module's function index space (its
    /// imported functions first); none for the others.
    std::optional<uint32_t> functionIndex {};
    /// Its name: a function's from the name section, `func[N]` where that names none; an adapter's is its
    /// function's with ` (entry adapter)` after it; the others' their kind's. Control characters a name
    /// section may hold read as `?`, so that a name is always one line of a perf map.
    std::string name;
    uint32_t offset = 0; ///< Where it starts in the code.
    uint32_t size = 0;   ///< How many bytes it spans.

    /// Whether both are the same region.
    [[nodiscard]] bool operator==(CodeRegion const&) const = default;
};

/// The function names @p module's name section gives, by ascending function index: none when it has no
/// name section, or one that does not decode (names are advisory, so a malformed section names nothing).
/// @param module The module.
/// @return The names.
[[nodiscard]] std::vector<binary::NameAssoc> functionNamesOf(binary::Module const& module);

/// The map of @p code, in code order: its regions are adjacent and cover the code exactly.
/// @param code The compiled code.
/// @param functionNames The names of the module's functions, by ascending function index (functionNamesOf()).
/// @return The regions.
[[nodiscard]] std::vector<CodeRegion> codeMapOf(CompiledCode const& code,
                                                std::span<binary::NameAssoc const> functionNames);

/// The function region @p selector names: one whose name it is, else the function of the index it spells in
/// decimal.
/// @param map A code map (codeMapOf()).
/// @param selector A function's name, or its function index.
/// @return The region's index in @p map; none when no compiled function is named so (an imported one is not).
[[nodiscard]] std::optional<std::size_t> findFunction(std::span<CodeRegion const> map,
                                                      std::string_view selector);

} // namespace isoline::compiler
