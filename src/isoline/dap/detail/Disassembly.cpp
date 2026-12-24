// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Disassembly.hpp>

#include <algorithm>
#include <limits>
#include <ranges>
#include <utility>

#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeMap.hpp>

namespace isoline::dap::detail
{

Disassembly::Disassembly(uint32_t number, debug::CodeMap const& code, std::size_t mostBytes):
    _base { uint64_t { number } << 32U },
    _code { &code },
    _imported { static_cast<uint32_t>(code.module().importedCount(binary::ExternKind::Func)) },
    _printer { code.module(), text::WriterOptions { .maxTextBytes = mostBytes } }
{
    auto const& functions = code.module().code;
    _firsts.reserve(functions.size() + 1);
    auto place = int64_t { 0 };
    for (auto const& each: functions)
    {
        _firsts.push_back(place);
        place += static_cast<int64_t>(each.instructionOffsets.size());
    }
    _firsts.push_back(place);
}

std::vector<ListedInstruction> Disassembly::list(uint32_t offset, int64_t skipped, std::size_t count) const
{
    // Far out there is nothing on either side; farther, the sum could not be told.
    constexpr auto Far = int64_t { 1 } << 40;
    auto const first = placeAt(offset) + std::clamp(skipped, -Far, Far);
    auto rows = std::vector<ListedInstruction> {};
    rows.reserve(count);
    for (auto const index: std::views::iota(int64_t { 0 }, static_cast<int64_t>(count)))
        rows.push_back(at(first + index));
    return rows;
}

int64_t Disassembly::placeAt(uint32_t offset) const
{
    auto const& functions = _code->module().code;
    if (functions.empty())
        return int64_t { offset };
    auto const first = functions.front().instructionOffsets.front();
    if (offset < first)
        return int64_t { offset } - first;
    // The function whose instructions begin last at or before the offset.
    auto const next = std::ranges::upper_bound(
        functions, offset, {}, [](binary::Function const& each) { return each.instructionOffsets.front(); });
    auto const function = next - functions.begin() - 1;
    auto const& offsets = functions[static_cast<std::size_t>(function)].instructionOffsets;
    auto const start = _firsts[static_cast<std::size_t>(function)];
    // The last instruction of a function, its end, is one byte.
    if (offset > offsets.back())
        return next == functions.end() ? _firsts.back() + int64_t { offset } - offsets.back() - 1
                                       : _firsts[static_cast<std::size_t>(function) + 1];
    return start + (std::ranges::upper_bound(offsets, offset) - offsets.begin()) - 1;
}

ListedInstruction Disassembly::at(int64_t place) const
{
    auto const& functions = _code->module().code;
    // Beyond the code, an offset as far from it as the place is, but within the module's addresses.
    auto const beyond = [this](int64_t offset) {
        auto const within =
            std::clamp(offset, int64_t { 0 }, int64_t { std::numeric_limits<uint32_t>::max() });
        return ListedInstruction { .address = _base + static_cast<uint64_t>(within) };
    };
    if (functions.empty())
        return beyond(place);
    if (place < 0)
        return beyond(int64_t { functions.front().instructionOffsets.front() } + place);
    if (place >= _firsts.back())
        return beyond(int64_t { functions.back().instructionOffsets.back() } + 1 + place - _firsts.back());
    auto const function = std::ranges::upper_bound(_firsts, place) - _firsts.begin() - 1;
    auto const index = static_cast<std::size_t>(place - _firsts[static_cast<std::size_t>(function)]);
    auto const location =
        debug::CodeLocation { .function = _imported + static_cast<uint32_t>(function),
                              .offset =
                                  functions[static_cast<std::size_t>(function)].instructionOffsets[index] };
    return { .address = _base + location.offset,
             .text = _printer.textOf(location.function, static_cast<uint32_t>(index))
                         .value_or("(an instruction too long to show)"),
             .location = location };
}

} // namespace isoline::dap::detail
