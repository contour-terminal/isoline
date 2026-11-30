// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/PlatformCodeMemory.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/platform/Membarrier.hpp>
#include <isoline/platform/ThisPlatform.hpp>

namespace isoline::execution
{

namespace
{

    /// Who a sealed code's pages are released through: the one that mapped them.
    enum class Mapper : uint8_t
    {
        VirtualMemory, ///< IVirtualMemory::reserve(): released by IVirtualMemory::release().
        JitMemory,     ///< IJitMemory::mapJit(): released by IJitMemory::release().
    };

    /// Pages one seal mapped, released when destroyed: whatever step refuses, nothing stays mapped. It is
    /// made before anything is mapped, so that the mapping has an owner from the moment it exists, and no
    /// allocation can fail between the two.
    class MappedPages
    {
      public:
        explicit MappedPages(CodeMemoryServices const& services) noexcept:
            _virtualMemory { services.virtualMemory }, _jitMemory { services.jitMemory }
        {
        }

        MappedPages(MappedPages const&) = delete;
        MappedPages(MappedPages&&) = delete;
        MappedPages& operator=(MappedPages const&) = delete;
        MappedPages& operator=(MappedPages&&) = delete;

        ~MappedPages()
        {
            if (!_mapping)
                return;
            // A refused release leaves the pages mapped; there is no one left to report it to.
            [[maybe_unused]] auto const released = _mapping->mapper == Mapper::JitMemory
                                                       ? _jitMemory.release(_mapping->region)
                                                       : _virtualMemory.release(_mapping->region);
        }

        /// Owns @p region from now on (Require: it owns none yet; a second mapping would leak the first).
        /// A well-formed row maps once, first (isWellFormed()), so seal() never fails it.
        /// @param region The pages just mapped.
        /// @param mapper Who mapped them, and so releases them.
        void adopt(platform::Region region, Mapper mapper) noexcept
        {
            Require(!_mapping.has_value());
            _mapping = Mapping { .region = region, .mapper = mapper };
        }

        /// The pages (Require: adopted; a step before the mapping would write through no pages).
        [[nodiscard]] platform::Region region() const noexcept
        {
            Require(_mapping.has_value());
            return _mapping->region;
        }

      private:
        /// Pages, and who mapped them.
        struct Mapping
        {
            platform::Region region; ///< Where they are.
            Mapper mapper;           ///< Who mapped them.
        };

        std::optional<Mapping> _mapping;          ///< The pages; none until adopted.
        platform::IVirtualMemory& _virtualMemory; ///< Releases reserved pages.
        platform::IJitMemory& _jitMemory;         ///< Releases MAP_JIT pages.
    };

    /// Code sealed by a PlatformCodeMemory. Its members go in reverse order: the unwind registration first,
    /// then the pages it describes.
    class PlatformSealedCode final: public ISealedCode
    {
      public:
        PlatformSealedCode(std::unique_ptr<MappedPages> pages,
                           std::size_t codeBytes,
                           BranchTargetState branchTargets,
                           platform::IInstructionCache& instructionCache,
                           std::unique_ptr<platform::IUnwindHandle> unwind) noexcept:
            _pages { std::move(pages) },
            _codeBytes { codeBytes },
            _branchTargets { branchTargets },
            _instructionCache { instructionCache },
            _unwind { std::move(unwind) }
        {
        }

        PlatformSealedCode(PlatformSealedCode const&) = delete;
        PlatformSealedCode(PlatformSealedCode&&) = delete;
        PlatformSealedCode& operator=(PlatformSealedCode const&) = delete;
        PlatformSealedCode& operator=(PlatformSealedCode&&) = delete;
        ~PlatformSealedCode() override = default;

        [[nodiscard]] std::span<std::byte const> code() const noexcept override
        {
            return { _pages->region().base, _codeBytes };
        }

        [[nodiscard]] BranchTargetState branchTargets() const noexcept override { return _branchTargets; }

        void synchronizeThisThread() const noexcept override { _instructionCache.synchronizeThisThread(); }

      private:
        std::unique_ptr<MappedPages> _pages;              ///< The pages, released last.
        std::size_t _codeBytes;                           ///< How many of their bytes are code.
        BranchTargetState _branchTargets;                 ///< Whether its landing pads are enforced.
        platform::IInstructionCache& _instructionCache;   ///< What a thread synchronizes itself with.
        std::unique_ptr<platform::IUnwindHandle> _unwind; ///< Its unwind registration, undone first.
    };

    /// Whether @p offset is a call target's: a multiple of CallTargetAlignment.
    [[nodiscard]] constexpr bool isAlignedCallTarget(uint32_t offset) noexcept
    {
        return offset % CallTargetAlignment == 0;
    }

    /// Whether @p part is empty or lies within @p whole.
    [[nodiscard]] bool liesWithin(std::span<std::byte const> part, std::span<std::byte const> whole) noexcept
    {
        auto const before = std::less<> {};
        return part.empty()
               || (!before(part.data(), whole.data())
                   && !before(whole.data() + whole.size(), part.data() + part.size()));
    }

    /// What sealing does to code: what one seal() carries from step to step.
    struct SealState
    {
        std::unique_ptr<MappedPages> pages;              ///< The pages' owner, made before they are mapped.
        BranchTargetState branchTargets;                 ///< Whether the pads are enforced.
        std::unique_ptr<platform::IUnwindHandle> unwind; ///< The unwind registration, once made.
        ControlFlowGuardSealRow const* controlFlow;      ///< What the process's CFG asks of sealing.
    };

} // namespace

platform::Protection withCallTargets(platform::Protection protection,
                                     platform::IndirectCallTargets callTargets) noexcept
{
    auto const& wanted = platform::protectionRow(protection);
    auto const found =
        std::ranges::find_if(platform::ProtectionTable, [&](platform::ProtectionRow const& row) {
            return row.read == wanted.read && row.write == wanted.write && row.execute == wanted.execute
                   && row.landingPads == wanted.landingPads && row.commitment == wanted.commitment
                   && row.callTargets == callTargets;
        });
    ISOLINE_PRECONDITION(found != platform::ProtectionTable.end());
    return found->protection;
}

PlatformCodeMemory::PlatformCodeMemory(platform::CodeMemoryKind kind,
                                       platform::BranchTargetProtectionKind branchTargets,
                                       CodeMemoryServices services) noexcept:
    _kind { kind }, _branchTargets { branchTargets }, _services { services }
{
}

std::expected<std::unique_ptr<PlatformCodeMemory>, CodeMemoryError> PlatformCodeMemory::create(
    platform::PlatformRow const& row, CodeMemoryServices services)
{
    if (row.codeMemory == platform::CodeMemoryKind::Unavailable)
        return std::unexpected { CodeMemoryError::Unavailable };
    // A per-thread toggle the system lacks (a macOS virtual machine) is no protection at all: the pages
    // would be writable and executable to every thread. Page protection seals them instead.
    auto kind = row.codeMemory;
    if (platform::togglesJitPerThread(kind)
        && services.jitMemory.threadWriteProtection() == platform::CapabilityState::Unsupported)
        kind = sealStepRow(kind).withoutThreadToggle;
    return std::unique_ptr<PlatformCodeMemory> { new PlatformCodeMemory {
        kind, row.branchTargets, services } };
}

std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> PlatformCodeMemory::seal(
    SealRequest const& request)
{
    // Windows CFG marks 16-byte-aligned offsets only: a target between two would stay invalid, or validate
    // its neighbour.
    Require(std::ranges::all_of(request.callTargets, isAlignedCallTarget));
    auto const withinTheCode = [&request](uint32_t offset) {
        return offset < request.code.size();
    };
    Require(std::ranges::all_of(request.callTargets, withinTheCode));
    Require(liesWithin(request.unwindTable, request.code));

    auto const bytes = mappedBytesOf(request.code.size(), _services.virtualMemory.allocationGranularity());
    // The owner of the pages first: once mapped, no allocation stands between them and it.
    auto state = SealState {
        .pages = std::make_unique<MappedPages>(_services),
        .branchTargets = request.branchTargets == BranchTargetEnforcement::None
                             ? BranchTargetState::NotRequested
                             : BranchTargetState::Unenforced,
        .unwind = nullptr,
        .controlFlow =
            &ControlFlowGuardSealTable[std::to_underlying(_services.controlFlowGuard.enforcement())],
    };
    // Declared after the state, so that a refusal inside the scope restores Execute before the pages go.
    auto scope = std::optional<platform::JitWriteScope> {};
    auto const map = [&](std::expected<platform::Region, platform::VirtualMemoryFailure> region,
                         Mapper mapper) -> std::expected<void, CodeMemoryError> {
        if (!region)
            return std::unexpected { CodeMemoryError::MapRefused };
        state.pages->adopt(*region, mapper);
        return {};
    };
    auto const region = [&] {
        return state.pages->region();
    };
    for (auto const step: sealStepRow(_kind).steps)
    {
        auto done = std::expected<void, CodeMemoryError> {};
        switch (step)
        {
            case SealStep::Reserve:
                done = map(_services.virtualMemory.reserve(bytes), Mapper::VirtualMemory);
                break;
            case SealStep::MapJitReadWrite:
                done = map(_services.jitMemory.mapJit(bytes, platform::JitMapping::ReadWrite),
                           Mapper::JitMemory);
                break;
            case SealStep::MapJitReadWriteExecute:
                done = map(_services.jitMemory.mapJit(bytes, platform::JitMapping::ReadWriteExecute),
                           Mapper::JitMemory);
                break;
            case SealStep::PrepareCallTargets:
                if (auto const preparation = state.controlFlow->preparation;
                    preparation && !_services.virtualMemory.protect(region(), *preparation))
                    done = std::unexpected { CodeMemoryError::ProtectRefused };
                break;
            case SealStep::MakeWritable:
                if (!_services.virtualMemory.protect(region(), platform::Protection::ReadWrite))
                    done = std::unexpected { CodeMemoryError::ProtectRefused };
                break;
            case SealStep::OpenJitWrite:
                scope.emplace(_services.jitMemory, platform::JitWriteScope::Key {});
                break;
            case SealStep::Copy:
                if (!request.code.empty())
                    std::memcpy(region().base, request.code.data(), request.code.size());
                break;
            case SealStep::CloseJitWrite: scope.reset(); break;
            case SealStep::SynchronizeInstructionCache:
                if (!_services.instructionCache.synchronize(
                        std::span<std::byte const> { region().base, request.code.size() }))
                    done = std::unexpected { CodeMemoryError::InstructionCacheSyncRefused };
                break;
            case SealStep::MakeExecutable: {
                auto const& final = finalProtectionRow(
                    _branchTargets, request.branchTargets, _services.hardware.branchTargetIdentification());
                auto sealed = _services.virtualMemory.protect(
                    region(), withCallTargets(final.protection, state.controlFlow->callTargets));
                state.branchTargets = final.state;
                // A kernel without BTI refuses PROT_BTI as an unknown flag: the pads stay, unenforced.
                if (!sealed && sealed.error().error == platform::VirtualMemoryError::BranchTargetsUnsupported
                    && final.fallback == BranchTargetFallback::RetryReadExecute)
                {
                    sealed = _services.virtualMemory.protect(
                        region(),
                        withCallTargets(platform::Protection::ReadExecute, state.controlFlow->callTargets));
                    state.branchTargets = BranchTargetState::Unenforced;
                }
                if (!sealed)
                    done = std::unexpected { CodeMemoryError::ProtectRefused };
            }
            break;
            case SealStep::MarkCallTargets:
                if (state.controlFlow->marking == CallTargetMarking::Marked
                    && !_services.controlFlowGuard.markCallTargets(region(), request.callTargets))
                    done = std::unexpected { CodeMemoryError::ControlFlowGuardRefused };
                break;
            case SealStep::RegisterUnwindTable: {
                if (request.unwindTable.empty())
                    break;
                auto const offset =
                    static_cast<std::size_t>(request.unwindTable.data() - request.code.data());
                auto registered = _services.unwindRegistration.registerTable(
                    region(),
                    std::span<std::byte const> { region().base + offset, request.unwindTable.size() });
                if (!registered)
                    done = std::unexpected { CodeMemoryError::UnwindRegistrationRefused };
                else
                    state.unwind = std::move(*registered);
                break;
            }
        }
        if (!done)
            return std::unexpected { done.error() };
    }
    return std::make_unique<PlatformSealedCode>(std::move(state.pages),
                                                request.code.size(),
                                                state.branchTargets,
                                                _services.instructionCache,
                                                std::move(state.unwind));
}

namespace
{

    /// Sealed code that keeps the system code memory whose seams it releases through alive. Its members go
    /// in reverse order: the code first, then the seams.
    class KeptAliveSealedCode final: public ISealedCode
    {
      public:
        KeptAliveSealedCode(std::shared_ptr<void const> owner, std::unique_ptr<ISealedCode> code) noexcept:
            _owner { std::move(owner) }, _code { std::move(code) }
        {
        }

        [[nodiscard]] std::span<std::byte const> code() const noexcept override { return _code->code(); }

        [[nodiscard]] BranchTargetState branchTargets() const noexcept override
        {
            return _code->branchTargets();
        }

        void synchronizeThisThread() const noexcept override { _code->synchronizeThisThread(); }

      private:
        std::shared_ptr<void const> _owner; ///< The code memory and its seams.
        std::unique_ptr<ISealedCode> _code; ///< The code.
    };

    /// The system's seams and the platform code memory over them.
    class SystemCodeMemory final: public ICodeMemory, public std::enable_shared_from_this<SystemCodeMemory>
    {
      public:
        SystemCodeMemory(platform::PlatformRow const& row,
                         std::shared_ptr<platform::IVirtualMemory> virtualMemory,
                         std::unique_ptr<platform::IMembarrier> membarrier,
                         std::unique_ptr<platform::IInstructionCache> instructionCache):
            _virtualMemory { std::move(virtualMemory) },
            _membarrier { std::move(membarrier) },
            _instructionCache { std::move(instructionCache) },
            _hardware { platform::makeSystemHardwareCapabilities() },
            _controlFlowGuard { platform::makeSystemControlFlowGuard() },
            _unwindRegistration { platform::makeSystemUnwindRegistration() },
            _memory { PlatformCodeMemory::create(
                          row,
                          CodeMemoryServices { .virtualMemory = *_virtualMemory,
                                               .jitMemory = _jitMemory,
                                               .instructionCache = *_instructionCache,
                                               .hardware = *_hardware,
                                               .controlFlowGuard = *_controlFlowGuard,
                                               .unwindRegistration = *_unwindRegistration })
                          .value_or(nullptr) }
        {
            // makeSystemCodeMemoryOf() builds none for a row without code.
            Require(_memory != nullptr);
        }

        [[nodiscard]] std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> seal(
            SealRequest const& request) override
        {
            return _memory->seal(request).transform([this](std::unique_ptr<ISealedCode> code) {
                return std::unique_ptr<ISealedCode> { std::make_unique<KeptAliveSealedCode>(
                    shared_from_this(), std::move(code)) };
            });
        }

      private:
        std::shared_ptr<platform::IVirtualMemory> _virtualMemory;
        platform::SystemJitMemory _jitMemory {};
        std::unique_ptr<platform::IMembarrier> _membarrier;
        std::unique_ptr<platform::IInstructionCache> _instructionCache;
        std::unique_ptr<platform::IHardwareCapabilities> _hardware;
        std::unique_ptr<platform::IControlFlowGuard> _controlFlowGuard;
        std::unique_ptr<platform::IUnwindRegistration> _unwindRegistration;
        std::unique_ptr<PlatformCodeMemory> _memory;
    };

} // namespace

std::expected<std::shared_ptr<ICodeMemory>, CodeMemoryError> makeSystemCodeMemory(
    std::shared_ptr<platform::IVirtualMemory> virtualMemory)
{
    return makeSystemCodeMemoryOf(platform::ThisPlatform, std::move(virtualMemory));
}

std::expected<std::shared_ptr<ICodeMemory>, CodeMemoryError> makeSystemCodeMemoryOf(
    platform::PlatformRow const& row, std::shared_ptr<platform::IVirtualMemory> virtualMemory)
{
    Require(virtualMemory != nullptr);
    if (row.codeMemory == platform::CodeMemoryKind::Unavailable)
        return std::unexpected { CodeMemoryError::Unavailable }; // uncovered(system-code-memory-unavailable)
    auto membarrier = platform::makeSystemMembarrier();
    return platform::makeSystemInstructionCache(*membarrier)
        .transform_error([](platform::InstructionCacheFailure const&) {
            // uncovered-begin(system-instruction-cache-refused)
            return CodeMemoryError::InstructionCacheSyncRefused;
        })
        // uncovered-end(system-instruction-cache-refused)
        .transform([&](std::unique_ptr<platform::IInstructionCache> cache) {
            return std::shared_ptr<ICodeMemory> { std::make_shared<SystemCodeMemory>(
                row, std::move(virtualMemory), std::move(membarrier), std::move(cache)) };
        });
}

} // namespace isoline::execution
