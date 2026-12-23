// SPDX-License-Identifier: Apache-2.0
#include <isoline/debug/CodeMap.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/api/Module.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Module.hpp>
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
} // namespace

CodeMap::CodeMap(std::shared_ptr<binary::Module const> module,
                 std::shared_ptr<runtime::ModuleCode const> code):
    _module { std::move(module) },
    _code { std::move(code) },
    _firstOrdinals { binary::firstInstructionOrdinals(*_module) },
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

uint32_t CodeMap::codeSectionOffset() const noexcept
{
    return _module->codeSectionOffset.value_or(0);
}

std::span<api::CustomSection const> CodeMap::customSections() const noexcept
{
    return _module->customs;
}

} // namespace isoline::debug
