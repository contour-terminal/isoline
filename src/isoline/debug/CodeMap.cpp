// SPDX-License-Identifier: Apache-2.0
#include <isoline/debug/CodeMap.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::debug
{

namespace
{
    /// Whether @p stops (runtime::ModuleCode::debugStops()) has the bit of @p ordinal.
    [[nodiscard]] bool isStop(std::span<uint64_t const> stops, uint32_t ordinal) noexcept
    {
        return ((stops[ordinal / 64] >> (ordinal % 64)) & 1U) != 0;
    }

    /// How many bytes a LEB128 number takes at least.
    [[nodiscard]] constexpr uint32_t encodedSize(uint32_t value) noexcept
    {
        return (std::max(static_cast<uint32_t>(std::bit_width(value)), 1U) + 6) / 7;
    }

    /// The most bytes a LEB128 number of 32 bits takes.
    constexpr auto LongestSize = encodedSize(std::numeric_limits<uint32_t>::max());

    /// The offset behind the last byte of @p function, whose `end` is one byte.
    [[nodiscard]] uint32_t endOf(binary::Function const& function) noexcept
    {
        return function.instructionOffsets.back() + 1;
    }
} // namespace

struct CodeMap::FunctionNames
{
    std::once_flag decode;              ///< Guards the one decoding.
    std::vector<binary::NameAssoc> map; ///< binary::functionNamesOf() of the module, after it.
};

CodeMap::CodeMap(std::shared_ptr<binary::Module const> module,
                 std::shared_ptr<runtime::ModuleCode const> code):
    _module { std::move(module) },
    _code { std::move(code) },
    _firstOrdinals { binary::firstInstructionOrdinals(*_module) },
    _functionNames { std::make_shared<FunctionNames>() },
    _importedFunctions { static_cast<uint32_t>(_module->importedCount(binary::ExternKind::Func)) }
{
}

std::expected<CodeMap, BreakpointError> CodeMap::of(api::Module const& module)
{
    // Not whether the code has stops: a module without functions has none either.
    if (module.engine().debugCode != runtime::DebugCode::Emitted)
        return std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoDebugCode } };
    return CodeMap { validate::ValidatedModule::moduleOf(module.validated()), module.code() };
}

std::expected<uint32_t, BreakpointError> CodeMap::ordinalOf(CodeLocation const& where) const
{
    auto const codeIndex = codeIndexOf(where.function);
    if (!codeIndex)
        return std::unexpected { codeIndex.error() };

    auto const& offsets = _module->code[*codeIndex].instructionOffsets;
    auto const firstOrdinal = _firstOrdinals[*codeIndex];
    auto const from =
        static_cast<uint32_t>(std::ranges::lower_bound(offsets, where.offset) - offsets.begin());
    // The first stop from there on: the instruction asked for, or the next one to offer instead.
    auto const candidates = std::views::iota(from, static_cast<uint32_t>(offsets.size()));
    auto const stop =
        std::ranges::find_if(candidates, [stops = _code->debugStops(), firstOrdinal](uint32_t instruction) {
            return isStop(stops, firstOrdinal + instruction);
        });
    if (stop == candidates.end())
        return std::unexpected { BreakpointError { .code = BreakpointErrorCode::NotAStop } };
    if (offsets[*stop] != where.offset)
        return std::unexpected { BreakpointError { .code = BreakpointErrorCode::NotAStop,
                                                   .nextStop = locationAt(*codeIndex, *stop) } };
    return firstOrdinal + *stop;
}

std::expected<uint32_t, BreakpointError> CodeMap::instructionCount(uint32_t function) const noexcept
{
    return codeIndexOf(function).transform([this](uint32_t codeIndex) {
        return static_cast<uint32_t>(_module->code[codeIndex].instructionOffsets.size());
    });
}

std::expected<CodeLocation, BreakpointError> CodeMap::locationOf(uint32_t function,
                                                                 uint32_t instruction) const noexcept
{
    auto const count = instructionCount(function);
    if (!count)
        return std::unexpected { count.error() };
    if (instruction >= *count)
        return std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchInstruction } };
    return locationAt(function - _importedFunctions, instruction);
}

std::expected<uint32_t, BreakpointError> CodeMap::codeIndexOf(uint32_t function) const noexcept
{
    if (function < _importedFunctions)
        return std::unexpected { BreakpointError { .code = BreakpointErrorCode::ImportedFunction } };
    auto const codeIndex = function - _importedFunctions;
    if (codeIndex >= _module->code.size())
        return std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchFunction } };
    return codeIndex;
}

CodeLocation CodeMap::locationAt(uint32_t codeIndex, uint32_t instruction) const noexcept
{
    ISOLINE_PRECONDITION(codeIndex < _module->code.size()
                         && instruction < _module->code[codeIndex].instructionOffsets.size());
    return CodeLocation { .function = _importedFunctions + codeIndex,
                          .offset = _module->code[codeIndex].instructionOffsets[instruction] };
}

OffsetRange CodeMap::bodyAt(uint32_t codeIndex) const noexcept
{
    auto const& code = _module->code;
    ISOLINE_PRECONDITION(codeIndex < code.size());
    // The module keeps where the first instruction is, not where the locals before it begin. But the entry
    // begins where the last one ended, with the size of the body, which tells its own length: the fewest
    // bytes that hold the size of what is left behind them.
    auto const entry = codeIndex == 0 ? codeSectionOffset() + encodedSize(static_cast<uint32_t>(code.size()))
                                      : endOf(code[codeIndex - 1]);
    auto const end = endOf(code[codeIndex]);
    auto const lengths = std::views::iota(1U, LongestSize);
    auto const length = std::ranges::find_if(lengths, [entry, end](uint32_t candidate) {
        return encodedSize(end - entry - candidate) <= candidate;
    });
    return OffsetRange { .begin = entry + (length == lengths.end() ? LongestSize : *length), .end = end };
}

std::expected<OffsetRange, BreakpointError> CodeMap::bodyOf(uint32_t function) const noexcept
{
    return codeIndexOf(function).transform([this](uint32_t codeIndex) { return bodyAt(codeIndex); });
}

std::expected<std::reference_wrapper<binary::Function const>, BreakpointError> CodeMap::codeOf(
    uint32_t function) const noexcept
{
    return codeIndexOf(function).transform(
        [this](uint32_t codeIndex) { return std::cref(_module->code[codeIndex]); });
}

std::expected<uint32_t, BreakpointError> CodeMap::instructionAt(CodeLocation const& where) const noexcept
{
    return codeIndexOf(where.function)
        .and_then([this,
                   offset = where.offset](uint32_t codeIndex) -> std::expected<uint32_t, BreakpointError> {
            auto const& offsets = _module->code[codeIndex].instructionOffsets;
            // The last instruction, the body's end, is one byte (endOf()).
            if (offset < offsets.front() || offset >= endOf(_module->code[codeIndex]))
                return std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchInstruction } };
            return static_cast<uint32_t>(std::ranges::upper_bound(offsets, offset) - offsets.begin()) - 1;
        });
}

std::optional<std::string_view> CodeMap::functionName(uint32_t function) const
{
    // The names may hold indices of functions that do not exist.
    if (function >= _importedFunctions && !codeIndexOf(function))
        return std::nullopt;
    std::call_once(_functionNames->decode,
                   [this] { _functionNames->map = binary::functionNamesOf(*_module); });
    auto const& names = _functionNames->map;
    auto const found = std::ranges::lower_bound(names, function, {}, &binary::NameAssoc::index);
    if (found == names.end() || found->index != function || found->name.empty())
        return std::nullopt;
    return found->name;
}

binary::Module const& CodeMap::module() const noexcept
{
    return *_module;
}

std::optional<uint32_t> CodeMap::functionAt(uint32_t offset) const noexcept
{
    auto const& code = _module->code;
    auto const found = std::ranges::upper_bound(code, offset, {}, endOf);
    if (found == code.end())
        return std::nullopt;
    auto const codeIndex = static_cast<uint32_t>(found - code.begin());
    if (offset < bodyAt(codeIndex).begin)
        return std::nullopt;
    return _importedFunctions + codeIndex;
}

uint32_t CodeMap::codeSectionOffset() const noexcept
{
    return _module->codeSectionOffset.value_or(0);
}

std::span<api::CustomSection const> CodeMap::customSections() const noexcept
{
    return _module->customs;
}

} // namespace isoline::debug
