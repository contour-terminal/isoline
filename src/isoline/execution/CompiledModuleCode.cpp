// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/CompiledModuleCode.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

namespace isoline::execution
{

std::expected<std::shared_ptr<CompiledModuleCode const>, CodeMemoryError> CompiledModuleCode::create(
    std::shared_ptr<compiler::CompiledCode const> code, ICodeMemory& memory)
{
    Require(code != nullptr && code->code.size() == code->codeBytes);
    auto sealed = memory.seal(code->code);
    if (!sealed)
        return std::unexpected { sealed.error() };
    return create(std::move(code), std::move(*sealed));
}

std::shared_ptr<CompiledModuleCode const> CompiledModuleCode::create(
    std::shared_ptr<compiler::CompiledCode const> code, std::unique_ptr<ISealedCode> sealed)
{
    Require(code != nullptr && sealed != nullptr && sealed->code().size() == code->codeBytes);
    // Every entry lies past the pad, where UBSan's function check reads before it (LeadingPadBytes).
    auto const pastThePad = [](uint32_t offset) {
        return offset >= compiler::LeadingPadBytes;
    };
    Require(std::ranges::all_of(code->functionOffsets, pastThePad)
            && std::ranges::all_of(code->adapterOffsets, pastThePad)
            && (code->codeBytes == 0 || pastThePad(code->trampolineOffset)));
    return std::make_shared<CompiledModuleCode const>(std::move(code), std::move(sealed));
}

CompiledModuleCode::CompiledModuleCode(std::shared_ptr<compiler::CompiledCode const> code,
                                       std::unique_ptr<ISealedCode> sealed):
    runtime::ModuleCode { runtime::ExecutionEngine::Compiled },
    _code { std::move(code) },
    _sealed { std::move(sealed) }
{
    Require(_code != nullptr && _sealed != nullptr);
}

compiler::EntryTrampoline CompiledModuleCode::trampoline() const noexcept
{
    return reinterpret_cast<compiler::EntryTrampoline>(
        reinterpret_cast<std::uintptr_t>(at(_code->trampolineOffset)));
}

void const* CompiledModuleCode::function(uint32_t codeIndex) const
{
    Require(codeIndex < _code->functionOffsets.size());
    return at(_code->functionOffsets[codeIndex]);
}

void const* CompiledModuleCode::adapter(uint32_t codeIndex) const
{
    Require(codeIndex < _code->adapterOffsets.size());
    return at(_code->adapterOffsets[codeIndex]);
}

void const* CompiledModuleCode::at(uint64_t offset) const
{
    auto const code = _sealed->code();
    Require(offset < code.size());
    return code.subspan(static_cast<std::size_t>(offset)).data();
}

} // namespace isoline::execution
