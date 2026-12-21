// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/CompiledModuleCode.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/BoundsMode.hpp>

namespace isoline::execution
{

bool needsRegistration(compiler::CompiledCode const& code) noexcept
{
    return code.config.boundsMode == compiler::BoundsMode::GuardPages && !code.faultSites.empty();
}

std::vector<binary::Sharing> memorySharingOf(binary::Module const& module)
{
    auto sharing = std::vector<binary::Sharing> {};
    sharing.reserve(module.importedCount(binary::ExternKind::Memory) + module.memories.size());
    for (auto const& import: module.imports)
        if (import.kind == binary::ExternKind::Memory)
            sharing.push_back(import.memory.sharing);
    for (auto const& memory: module.memories)
        sharing.push_back(memory.sharing);
    return sharing;
}

std::span<std::byte const> registeredUnwindTableOf(
    compiler::CompiledCode const& compiled,
    std::span<std::byte const> code,
    std::optional<compiler::machine::Architecture> host) noexcept
{
    if (host != compiled.config.target.architecture)
        return {};
    return code.subspan(compiled.unwindTableOffset, compiled.unwindTableBytes);
}

SealRequest sealRequestOf(compiler::CompiledCode const& compiled, std::span<std::byte const> code)
{
    // The trampoline and the typed entries are the addresses host code calls indirectly
    // (CompiledCode::callTargets): under Control Flow Guard, the only valid call targets. A Windows target's
    // unwind table lies in the code, registered once it is sealed; the landing pads the code carries the
    // platform enforces where it can (branchTargets()).
    Require(code.size() == compiled.codeBytes);
    Require(code.empty()
            || compiled.callTargets
                   == compiler::hostCallTargetsOf(compiled.trampolineOffset, compiled.typedEntryOffsets));
    Require(uint64_t { compiled.unwindTableOffset } + compiled.unwindTableBytes <= code.size());
    return SealRequest { .code = code,
                         .callTargets = compiled.callTargets,
                         .unwindTable = registeredUnwindTableOf(compiled, code, HostArchitecture),
                         .branchTargets = compiled.branchTargets };
}

namespace
{
    /// Each function's entries in @p sealed, the code of @p code, by code index (Require: neither null, and
    /// every offset within the code): one bounds-checked lookup of the code's base for all of them.
    [[nodiscard]] std::vector<runtime::DispatchEntry> dispatchEntriesOf(compiler::CompiledCode const* code,
                                                                        ISealedCode const* sealed)
    {
        Require(code != nullptr && sealed != nullptr);
        auto const bytes = sealed->code();
        auto const& offsets = code->functionOffsets;
        auto const& tailOffsets = code->tailCodeOffsets;
        Require(tailOffsets.empty() || tailOffsets.size() == offsets.size());
        auto const entryAt = [&](uint32_t offset) -> void const* {
            Require(offset < bytes.size());
            return bytes.subspan(offset).data();
        };
        auto entries = std::vector<runtime::DispatchEntry> {};
        entries.reserve(offsets.size());
        for (auto const codeIndex: std::views::iota(std::size_t { 0 }, offsets.size()))
            entries.push_back(runtime::DispatchEntry {
                .code = entryAt(offsets[codeIndex]),
                .tailCode = tailOffsets.empty() ? nullptr : entryAt(tailOffsets[codeIndex]) });
        return entries;
    }
} // namespace

std::expected<std::shared_ptr<CompiledModuleCode const>, CodeMemoryError> CompiledModuleCode::create(
    std::shared_ptr<compiler::CompiledCode const> code,
    ICodeMemory& memory,
    std::shared_ptr<FaultHandler> const& handler,
    std::vector<binary::Sharing> memorySharing)
{
    Require(code != nullptr && code->code.size() == code->codeBytes);
    auto sealed = memory.seal(sealRequestOf(*code, code->code));
    if (!sealed)
        return std::unexpected { sealed.error() };
    return create(std::move(code), std::move(*sealed), handler, std::move(memorySharing));
}

std::expected<std::shared_ptr<CompiledModuleCode const>, CodeMemoryError> CompiledModuleCode::create(
    std::shared_ptr<compiler::CompiledCode const> code,
    std::unique_ptr<ISealedCode> sealed,
    std::shared_ptr<FaultHandler> const& handler,
    std::vector<binary::Sharing> memorySharing)
{
    Require(code != nullptr && sealed != nullptr && sealed->code().size() == code->codeBytes);
    auto const guarded = code->config.boundsMode == compiler::BoundsMode::GuardPages;
    Require(!guarded || handler != nullptr);
    // Every entry lies past the pad, where UBSan's function check reads before it (LeadingPadBytes).
    auto const pastThePad = [](uint32_t offset) {
        return offset >= compiler::LeadingPadBytes;
    };
    Require(std::ranges::all_of(code->functionOffsets, pastThePad)
            && std::ranges::all_of(code->adapterOffsets, pastThePad)
            && (code->codeBytes == 0 || pastThePad(code->trampolineOffset)));
    // The one entry C++ calls indirectly follows zeros, where UBSan's function check reads a signature
    // (EntryPrefixBytes).
    Require(code->codeBytes == 0 || compiler::hasZeroEntryPrefix(sealed->code(), code->trampolineOffset));
    auto registration = std::optional<CodeRegistration> {};
    if (needsRegistration(*code))
    {
        // Before the code is handed to any executor: a fault at its first access already finds it.
        auto const bytes = sealed->code();
        auto const begin = reinterpret_cast<std::uintptr_t>(bytes.data());
        auto registered = handler->registerCode(CodeRegion { .begin = begin,
                                                             .end = begin + bytes.size(),
                                                             .sites = code->faultSites,
                                                             .layout = code->config.layout,
                                                             .sharing = memorySharing });
        if (!registered)
            return std::unexpected { CodeMemoryError::RegistryFull };
        registration.emplace(std::move(*registered));
    }
    return std::make_shared<CompiledModuleCode const>(
        std::move(code), std::move(sealed), std::move(memorySharing), std::move(registration));
}

CompiledModuleCode::CompiledModuleCode(std::shared_ptr<compiler::CompiledCode const> code,
                                       std::unique_ptr<ISealedCode> sealed,
                                       std::vector<binary::Sharing> memorySharing,
                                       std::optional<CodeRegistration> registration):
    runtime::ModuleCode { runtime::ExecutionEngine::Compiled },
    _code { std::move(code) },
    _sealed { std::move(sealed) },
    _memorySharing { std::move(memorySharing) },
    _registration { std::move(registration) },
    _entries { dispatchEntriesOf(_code.get(), _sealed.get()) }
{
    Require(_code != nullptr && _sealed != nullptr);
    Require(_registration.has_value() == needsRegistration(*_code));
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

BranchTargetState CompiledModuleCode::branchTargets() const noexcept
{
    return _sealed->branchTargets();
}

void CompiledModuleCode::synchronizeThisThread() const noexcept
{
    _sealed->synchronizeThisThread();
}

void const* CompiledModuleCode::at(uint64_t offset) const
{
    auto const code = _sealed->code();
    Require(offset < code.size());
    return code.subspan(static_cast<std::size_t>(offset)).data();
}

} // namespace isoline::execution
