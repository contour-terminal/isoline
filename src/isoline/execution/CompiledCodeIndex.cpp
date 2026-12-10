// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/CompiledCodeIndex.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>

#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

CodePart codePartOf(compiler::CompiledCode const& code, uint32_t offset) noexcept
{
    // The layout, in code order (CompiledCode): the pad, every function, the trampoline, every adapter, then
    // a Windows target's unwind table.
    if (offset >= compiler::LeadingPadBytes && offset < code.trampolineOffset)
        return CodePart::Function;
    auto const adaptersEnd = code.unwindTableBytes != 0 ? code.unwindTableOffset : code.codeBytes;
    if (!code.adapterOffsets.empty() && offset >= std::ranges::min(code.adapterOffsets)
        && offset < adaptersEnd)
        return CodePart::EntryAdapter;
    return CodePart::Other;
}

void CompiledCodeIndex::add(compiler::CompiledCode const& code, std::uintptr_t base)
{
    auto const entry = Entry { .begin = base, .end = base + code.codeBytes, .code = &code };
    auto const position = std::ranges::lower_bound(_entries, base, {}, &Entry::begin);
    if (position != _entries.end() && position->begin == base)
    {
        // A second instance of a module already added: its code is sealed once, at the same address.
        ISOLINE_PRECONDITION(position->code == &code);
        return;
    }
    // The code after it begins at or past its end, the code before it ends at or before its start.
    auto const nextBegin =
        position != _entries.end() ? position->begin : std::numeric_limits<std::uintptr_t>::max();
    auto const previousEnd = position != _entries.begin() ? std::prev(position)->end : 0;
    ISOLINE_PRECONDITION(entry.end <= nextBegin && previousEnd <= base);
    _entries.insert(position, entry);
}

std::optional<CodeLookup> CompiledCodeIndex::find(std::uintptr_t returnAddress) const noexcept
{
    // The last entry that begins at or below the address, if the address lies before its end.
    auto const after = std::ranges::upper_bound(_entries, returnAddress, {}, &Entry::begin);
    if (after == _entries.begin())
        return std::nullopt;
    auto const& entry = *std::prev(after);
    if (returnAddress >= entry.end)
        return std::nullopt;
    auto const offset = static_cast<uint32_t>(returnAddress - entry.begin);
    return CodeLookup { .code = entry.code, .base = entry.begin, .part = codePartOf(*entry.code, offset) };
}

} // namespace isoline::execution
