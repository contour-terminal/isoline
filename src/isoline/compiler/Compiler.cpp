// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/Compiler.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <limits>
#include <memory_resource>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/BodyUnits.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/FunctionArena.hpp>
#include <isoline/compiler/HostScratch.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/LiveInCharge.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/compiler/StackMapBuilder.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/HostAdapterTable.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/translation/ExceptionTranslation.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>

namespace isoline::compiler
{

namespace
{
    /// When the passes verify on this build (ISOLINE_COMPILE_VERIFICATION, set by CMake from the build type):
    /// after each pass in a debug build, once after the pipeline in a release one.
    constexpr auto BuildVerification = optimization::Verification::ISOLINE_COMPILE_VERIFICATION;

    /// How many functions @p module imports.
    [[nodiscard]] uint32_t importedFunctionsOf(binary::Module const& module) noexcept
    {
        return static_cast<uint32_t>(std::ranges::count_if(module.imports, [](binary::Import const& entry) {
            return entry.kind == binary::ExternKind::Func;
        }));
    }

    /// Cancelled, at @p function when one is being compiled.
    [[nodiscard]] CompileError cancelled(std::optional<uint32_t> function) noexcept
    {
        return CompileError { .code = CompileErrorCode::Cancelled, .function = function };
    }

    /// What a compile builds across its functions; every container draws on the compile's arena.
    struct ModuleState
    {
        ModuleState(validate::ValidatedModule const& module, std::pmr::memory_resource& arena):
            index { module.module(), arena },
            minimums { optimization::memoryMinimumBytesOf(module, arena) },
            pageSizes { optimization::memoryPageSizeLog2sOf(module, arena) },
            buffer { arena },
            labels { &arena },
            tailEntries { &arena }
        {
        }

        translation::ModuleIndex index;
        std::pmr::vector<uint64_t> minimums;
        std::pmr::vector<uint8_t> pageSizes;
        machine::CodeBuffer buffer;
        std::pmr::vector<machine::CodeLabel> labels;
        /// Per code index, the labels of the function's tail entries (machine::ModuleLabels::tailEntries).
        std::pmr::vector<machine::CodeLabel> tailEntries;
    };

    /// The arena's refusal as the compile's error, at @p function.
    [[nodiscard]] CompileError refusalOf(runtime::ICountingArena const& arena,
                                         std::optional<uint32_t> function)
    {
        auto const refusal = arena.lastRefusal();
        auto const code = refusal && refusal->reason == runtime::ArenaRefusalReason::Budget
                              ? CompileErrorCode::BudgetExceeded
                              : CompileErrorCode::HostMemoryExhausted;
        return CompileError { .code = code,
                              .function = function,
                              .requested = refusal ? refusal->requested : 0,
                              .limit = arena.budget() };
    }

    /// The imported functions' host-call scratch cells (CompiledCode::hostScratchValues).
    [[nodiscard]] std::vector<uint32_t> hostScratchValuesOf(binary::Module const& module)
    {
        auto values = std::vector<uint32_t> {};
        for (auto const& entry: module.imports)
        {
            if (entry.kind != binary::ExternKind::Func)
                continue;
            values.push_back(hostScratchCellsOf(module.funcType(entry.typeIndex)));
        }
        return values;
    }

    /// The offsets @p offsets as CompiledCode keeps them: within the artifact's cap, so each fits 32 bits.
    [[nodiscard]] std::vector<uint32_t> narrowed(std::span<uint64_t const> offsets)
    {
        auto narrow = std::vector<uint32_t> {};
        narrow.reserve(offsets.size());
        for (auto const offset: offsets)
        {
            Require(offset <= std::numeric_limits<uint32_t>::max());
            narrow.push_back(static_cast<uint32_t>(offset));
        }
        return narrow;
    }

    /// The live-in entries of a function's liveness, charged to the compile's arena on top of the function's
    /// reservation, CompileLiveInEntryBytes each: what the function allocates for them is then drawn on what
    /// it reserved.
    class ArenaLiveInCharge final: public ILiveInCharge
    {
      public:
        /// A charge on @p arena, which must outlive it.
        explicit ArenaLiveInCharge(runtime::ICountingArena& arena) noexcept: _arena { &arena } {}

        [[nodiscard]] std::expected<void, CompileError> charge(uint64_t entries) override
        {
            // maxLiveInEntries keeps the entries to 32 bits: their bytes stay far from uint64_t's range.
            auto const bytes = entries * CompileLiveInEntryBytes;
            if (auto const reserved = _arena->reserve(bytes); !reserved)
                return std::unexpected { CompileError { .code = CompileErrorCode::BudgetExceeded,
                                                        .requested = bytes,
                                                        .limit = _arena->budget() } };
            return {};
        }

      private:
        runtime::ICountingArena* _arena;
    };

    /// The offset or size @p value as CompiledCode keeps it (narrowed()).
    [[nodiscard]] uint32_t narrowedOffset(uint64_t value)
    {
        return narrowed(std::span { &value, 1 }).front();
    }

    /// The runs of @p buffer that are data, as CompiledCode keeps them.
    [[nodiscard]] std::vector<CodeRange> dataRangesOf(machine::CodeBuffer const& buffer)
    {
        auto ranges = std::vector<CodeRange> {};
        for (auto const& range: buffer.dataRanges())
            ranges.push_back(
                CodeRange { .offset = narrowedOffset(range.offset), .size = narrowedOffset(range.size) });
        return ranges;
    }

    /// One compile of one module.
    class ModuleCompile
    {
      public:
        ModuleCompile(CompileConfig const& config,
                      machine::ITarget const& target,
                      runtime::ICountingArena& arena,
                      CompileCancellation const& cancellation,
                      validate::ValidatedModule const& module,
                      std::span<runtime::ContextSlotImport const> contextSlots,
                      ICodeSealer* sealer):
            _config { config },
            _target { target },
            _arena { arena },
            _cancellation { cancellation },
            _interruption { cancellation },
            _module { module },
            _contextSlots { contextSlots },
            _sealer { sealer },
            _contextReload { translation::contextReloadOf(module) },
            // Only a module that reloads its context after every call reads it.
            _contextOnReturn { _contextReload == machine::ContextReload::AfterEveryCall
                                   ? translation::contextOnReturnOf(module)
                                   : std::vector<machine::ContextOnReturn> {} }
        {
        }

        /// Compiles every function, then the trampoline and the adapters.
        [[nodiscard]] std::expected<CompiledCode, CompileError> run()
        {
            if (auto const consistent = checkConsistent(_config.target.features); !consistent)
                return std::unexpected { consistent.error() };
            if (auto const checked = checkModuleWithin(_module, _target.loweredFeatures()); !checked)
                return std::unexpected { checked.error() };
            try
            {
                auto compiled = compileModule();
                _arena.release(_arena.reserved());
                return compiled;
            }
            catch (std::bad_alloc const&)
            {
                // What was allocated unwound with the throw; what is left of the reservation goes back.
                _arena.release(_arena.reserved());
                return std::unexpected { refusalOf(_arena, _current) };
            }
        }

      private:
        [[nodiscard]] std::expected<CompiledCode, CompileError> compileModule()
        {
            auto const& module = _module.module();
            auto const functionCount = static_cast<uint32_t>(module.code.size());
            auto state = ModuleState { _module, _arena };
            Require(translation::areContextSlotImports(state.index, _contextSlots));
            auto& buffer = state.buffer;
            state.labels.reserve(functionCount);
            for ([[maybe_unused]] auto const function: std::views::iota(uint32_t { 0 }, functionCount))
                state.labels.push_back(buffer.createLabel());
            if (auto const* const row = machine::targetRowOf(_config.target.architecture);
                row != nullptr && row->tailEntries == machine::TailEntries::EveryFunction)
            {
                state.tailEntries.reserve(functionCount);
                for ([[maybe_unused]] auto const label:
                     std::views::iota(std::size_t { 0 }, functionCount * machine::TailEntryKinds))
                    state.tailEntries.push_back(buffer.createLabel());
            }
            auto constants = machine::VectorConstantPool { buffer, _arena };
            auto hostAdapters = machine::HostAdapterTable { buffer, _arena };
            auto const labels = machine::ModuleLabels { .functions = state.labels,
                                                        .tailEntries = state.tailEntries,
                                                        .trapExit = buffer.createLabel(),
                                                        .contextOnReturn = _contextOnReturn,
                                                        .vectorConstants = &constants,
                                                        .hostAdapters = &hostAdapters };
            // Never executed: zeros, which no target needs to decode.
            buffer.emit(std::array<uint8_t, LeadingPadBytes> {});
            auto functions = std::vector<uint64_t> {};
            functions.reserve(functionCount);
            // Per code index, the code its function took: its adapter's cap is what is left of it.
            auto functionBytes = std::vector<uint64_t> {};
            functionBytes.reserve(functionCount);
            for (auto const codeIndex: std::views::iota(uint32_t { 0 }, functionCount))
            {
                _current = codeIndex;
                if (_cancellation.poll() == CancellationState::Cancelled)
                    return std::unexpected { cancelled(codeIndex) };
                buffer.bind(state.labels[codeIndex]);
                functions.push_back(buffer.offset());
                auto const sitesBefore = buffer.faultSites().size();
                if (auto const compiled = compileFunction(state, labels, codeIndex); !compiled)
                    return std::unexpected { compiled.error() };
                auto const& records = _records[codeIndex];
                functionBytes.push_back((buffer.offset() - functions.back())
                                        + ((buffer.faultSites().size() - sitesBefore) * sizeof(FaultSite))
                                        + (records.entries * StackMapEntryBytes)
                                        + (records.slots * StackMapSlotBytes));
                if (auto const capped = checkCap(buffer, functionBytes.back(), codeIndex); !capped)
                    return std::unexpected { capped.error() };
            }
            _current = std::nullopt;
            // The vector constants the functions reach (P5b Decision D11), data after them.
            auto const pool = constants.emit();
            // The trampoline is a call target (CallTargetAlignment) after zeros (EntryPrefixBytes), never the
            // constants of the pool or a function's literals; the pad, like the leading one, never runs.
            static constexpr auto Pad = std::array<uint8_t, EntryPrefixBytes + CallTargetAlignment> {};
            auto const prefix = buffer.offset() == LeadingPadBytes ? 0 : EntryPrefixBytes;
            buffer.emit(std::span { Pad }.first(
                prefix
                + ((CallTargetAlignment - ((buffer.offset() + prefix) % CallTargetAlignment))
                   % CallTargetAlignment)));
            auto const trampoline = buffer.offset();
            _target.emitEntryTrampoline(buffer, labels.trapExit);
            if (auto const capped = checkCap(buffer, buffer.offset() - trampoline, std::nullopt); !capped)
                return std::unexpected { capped.error() };
            auto adapters = std::vector<uint64_t> {};
            adapters.reserve(functionCount);
            auto adapterAreas = std::vector<uint64_t> {};
            adapterAreas.reserve(functionCount);
            for (auto const codeIndex: std::views::iota(uint32_t { 0 }, functionCount))
            {
                auto const& type = module.funcType(module.functions[codeIndex]);
                adapters.push_back(buffer.offset());
                if (auto emitted = _target.emitEntryAdapter(type, buffer); !emitted)
                {
                    emitted.error().function = codeIndex;
                    return std::unexpected { emitted.error() };
                }
                adapterAreas.push_back(_target.entryAdapterAreaBytes(type));
                if (auto const capped = checkCap(
                        buffer, functionBytes[codeIndex] + (buffer.offset() - adapters.back()), codeIndex);
                    !capped)
                    return std::unexpected { capped.error() };
            }
            auto typedEntries = emitTypedEntries(buffer, labels.trapExit);
            if (!typedEntries)
                return std::unexpected { typedEntries.error() };
            auto adapterOffsets = emitHostAdapters(buffer, hostAdapters);
            if (!adapterOffsets)
                return std::unexpected { adapterOffsets.error() };
            // A Windows target's unwind table follows the code, DWORD-aligned, as data: its RVAs do not move
            // when the fixups are resolved, and it is sealed with the code.
            auto const unwindTable = unwindTableOf(buffer);
            for ([[maybe_unused]] auto const zero: std::views::iota(std::size_t { 0 }, unwindTable.pad))
                buffer.emitData(0, 1);
            auto const unwindTableOffset = unwindTable.bytes.empty() ? uint64_t { 0 } : buffer.offset();
            for (auto const byte: unwindTable.bytes)
                buffer.emitData(std::to_integer<uint64_t>(byte), 1);
            // The table belongs to no function: only the module's bound applies to it.
            return checkModuleCap(buffer).and_then([&] { return buffer.resolve(); }).transform([&] {
                auto code = codeOf(buffer,
                                   functions,
                                   trampoline,
                                   labels.trapExit,
                                   adapters,
                                   std::move(adapterAreas),
                                   *std::move(typedEntries),
                                   *std::move(adapterOffsets),
                                   unwindTableOffset,
                                   unwindTable.bytes.size(),
                                   pool);
                // Each function's Dispatched tail entry, where the target gives its functions tail entries:
                // what a row's tailCode points at (runtime::FunctionDispatch).
                if (!state.tailEntries.empty())
                    for (auto const codeIndex: std::views::iota(uint32_t { 0 }, functionCount))
                    {
                        auto const offset = buffer.labelOffset(
                            state.tailEntries[(std::size_t { codeIndex } * machine::TailEntryKinds)
                                              + std::to_underlying(machine::TailEntryKind::Dispatched)]);
                        Require(offset.has_value()); // every function's lowering binds its tail entries
                        code.tailCodeOffsets.push_back(narrowedOffset(*offset));
                    }
                return code;
            });
        }

        /// Emits the typed entry of each type a function of the module has and the target offers one for
        /// (machine::ITarget::hasTypedEntry()), each after a pad to CallTargetAlignment that ends in zeros
        /// (EntryPrefixBytes) and lies in a frame of its own, as the entry is a call target of the host's.
        /// @param buffer The module's code buffer, past the last adapter.
        /// @param trapExit The module's trap exit.
        /// @return Per code index, its type's entry's offset, 0 for none; or the cap the code passed.
        [[nodiscard]] std::expected<std::vector<uint32_t>, CompileError> emitTypedEntries(
            machine::CodeBuffer& buffer, machine::CodeLabel trapExit) const
        {
            static constexpr auto Pad = std::array<uint8_t, EntryPrefixBytes + CallTargetAlignment> {};
            auto const& module = _module.module();
            auto byType = std::vector<std::optional<uint32_t>>(module.types.size());
            auto offsets = std::vector<uint32_t> {};
            offsets.reserve(module.functions.size());
            for (auto const typeIndex: module.functions)
            {
                auto& entry = byType[typeIndex];
                if (!entry && !_target.hasTypedEntry(module.funcType(typeIndex)))
                    entry = 0;
                if (!entry)
                {
                    buffer.recordFrame(ReturnAddressSigning::None);
                    buffer.emit(std::span { Pad }.first(
                        EntryPrefixBytes
                        + ((CallTargetAlignment
                            - ((buffer.offset() + EntryPrefixBytes) % CallTargetAlignment))
                           % CallTargetAlignment)));
                    buffer.closeFrame();
                    auto const start = buffer.offset();
                    _target.emitTypedEntry(module.funcType(typeIndex), buffer, trapExit);
                    if (auto const capped = checkCap(buffer, buffer.offset() - start, std::nullopt); !capped)
                        return std::unexpected { capped.error() };
                    entry = narrowedOffset(start);
                }
                offsets.push_back(*entry);
            }
            return offsets;
        }

        /// Emits the typed leaf host adapters the functions' host-call paths reached (@p adapters), each in a
        /// frame of its own at its label (docs/design/typed-host-functions.md).
        /// @param buffer The module's code buffer, past the typed entries.
        /// @param adapters The module's adapters.
        /// @return Their offsets, ascending; or the cap the code passed.
        [[nodiscard]] std::expected<std::vector<uint32_t>, CompileError> emitHostAdapters(
            machine::CodeBuffer& buffer, machine::HostAdapterTable const& adapters) const
        {
            auto offsets = std::vector<uint32_t> {};
            offsets.reserve(adapters.entries().size());
            for (auto const& adapter: adapters.entries())
            {
                auto const start = buffer.offset();
                _target.emitHostAdapter(adapter.parameters, adapter.results, buffer, adapter.label);
                buffer.closeFrame();
                if (auto const capped = checkCap(buffer, buffer.offset() - start, std::nullopt); !capped)
                    return std::unexpected { capped.error() };
                offsets.push_back(narrowedOffset(start));
            }
            return offsets;
        }

        /// A target's unwind table: the zeros that align it after the code, then its bytes.
        struct UnwindTable
        {
            std::size_t pad = 0;          ///< The zeros before it.
            std::vector<std::byte> bytes; ///< The table; empty for none.
        };

        /// The unwind table of @p buffer's frames in the target's format (unwindTableFormatOf()), to be
        /// placed right after its code.
        [[nodiscard]] UnwindTable unwindTableOf(machine::CodeBuffer const& buffer) const
        {
            if (unwindTableFormatOf(_config.target) == UnwindTableFormat::None)
                return {};
            auto const pad =
                (UnwindTableAlignment - (buffer.offset() % UnwindTableAlignment)) % UnwindTableAlignment;
            auto const tableOffset = buffer.offset() + pad;
            Require(tableOffset <= std::numeric_limits<uint32_t>::max());
            return UnwindTable { .pad = static_cast<std::size_t>(pad),
                                 .bytes = encodeWindowsUnwindInfo(
                                     machine::platformArchitectureOf(_config.target.architecture),
                                     buffer.frames(),
                                     buffer.unwindRecords(),
                                     static_cast<uint32_t>(tableOffset)) };
        }

        /// The module's code once resolved, with its metadata: its unwind table @p unwindTableBytes at
        /// @p unwindTableOffset of it (none when empty), and its vector constants at @p pool.
        [[nodiscard]] CompiledCode codeOf(machine::CodeBuffer const& buffer,
                                          std::span<uint64_t const> functions,
                                          uint64_t trampoline,
                                          machine::CodeLabel trapExit,
                                          std::span<uint64_t const> adapters,
                                          std::vector<uint64_t> adapterAreas,
                                          std::vector<uint32_t> typedEntries,
                                          std::vector<uint32_t> hostAdapterOffsets,
                                          uint64_t unwindTableOffset,
                                          uint64_t unwindTableBytes,
                                          machine::DataRange pool) const
        {
            // Bound by every target's trampoline (ITarget::emitEntryTrampoline()), and resolved with it.
            auto const trapExitOffset = buffer.labelOffset(trapExit);
            Require(trapExitOffset.has_value());
            auto const& module = _module.module();
            auto const functionCount = static_cast<uint32_t>(module.code.size());
            auto frameCosts = std::vector<uint64_t> {};
            frameCosts.reserve(functionCount);
            for (auto const codeIndex: std::views::iota(uint32_t { 0 }, functionCount))
                frameCosts.push_back(_module.frameCost(codeIndex));
            auto const bytes = std::as_bytes(buffer.bytes());
            auto const trampolineOffset = narrowed(std::span { &trampoline, 1 }).front();
            auto callTargets = hostCallTargetsOf(trampolineOffset, typedEntries);
            auto compiled = CompiledCode {
                .config = _config,
                .code = {},
                .codeBytes = narrowedOffset(bytes.size()),
                .functionOffsets = narrowed(functions),
                .adapterOffsets = narrowed(adapters),
                .trampolineOffset = trampolineOffset,
                .trapExitOffset = narrowedOffset(*trapExitOffset),
                .frameCosts = std::move(frameCosts),
                .tailCodeOffsets = {},
                .typedEntryOffsets = std::move(typedEntries),
                .hostAdapterOffsets = std::move(hostAdapterOffsets),
                .hostScratchValues = hostScratchValuesOf(module),
                .adapterAreaBytes = std::move(adapterAreas),
                .dataRanges = dataRangesOf(buffer),
                .constantPoolOffset = narrowedOffset(pool.offset),
                .constantPoolBytes = narrowedOffset(pool.size),
                .faultSites = std::vector<FaultSite>(buffer.faultSites().begin(), buffer.faultSites().end()),
                .frames = std::vector<FrameDescription>(buffer.frames().begin(), buffer.frames().end()),
                .unwindRecords =
                    std::vector<UnwindRecord>(buffer.unwindRecords().begin(), buffer.unwindRecords().end()),
                .callTargets = std::move(callTargets),
                .unwindTableOffset = narrowedOffset(unwindTableOffset),
                .unwindTableBytes = narrowedOffset(unwindTableBytes),
                // The target's landing pads, for sealing to enforce.
                .branchTargets = _target.branchTargets(),
                .wideValues = wideValuesOf(_module),
                .contextReload = _contextReload,
                .contextSlots = { _contextSlots.begin(), _contextSlots.end() },
            };
            if (!_placed.empty())
            {
                // Each function's slots were held to the cap as it was placed: nothing is refused here. The
                // landing pads are its lowering's (P5b Tasks 14 and 15).
                auto functionSites = std::vector<FunctionSites> {};
                for (auto const& placed: _placed)
                    functionSites.push_back(FunctionSites { .codeIndex = placed.codeIndex,
                                                            .handlers = placed.handlers,
                                                            .catches = placed.catches,
                                                            .sites = placed.sites });
                auto tables = buildExceptionTables(functionSites, _config.limits);
                Require(tables.has_value());
                compiled.exceptionSites = std::move(tables->exceptionSites);
                compiled.handlers = std::move(tables->handlers);
                compiled.catches = std::move(tables->catches);
                compiled.landingPads = std::move(tables->landingPads);
                compiled.stackMaps = std::move(tables->stackMaps);
                compiled.stackMapSlots = std::move(tables->stackMapSlots);
            }
            // Sealed from the buffer, the code is never copied: the copy would lie outside the budget.
            if (_sealer != nullptr)
                _sealer->seal(bytes, compiled);
            else
                compiled.code.assign(bytes.begin(), bytes.end());
            return compiled;
        }

        /// Compiles the function of @p codeIndex at the buffer's offset, its bound reserved first.
        [[nodiscard]] std::expected<void, CompileError> compileFunction(ModuleState& state,
                                                                        machine::ModuleLabels const& labels,
                                                                        uint32_t codeIndex)
        {
            auto const& source = _module.module().code[codeIndex];
            auto const units = binary::bodyUnits(source);
            if (units > _config.limits.maxFunctionBodyUnits)
                return std::unexpected { CompileError { .code = CompileErrorCode::FunctionTooLarge,
                                                        .function = codeIndex,
                                                        .requested = units,
                                                        .limit = _config.limits.maxFunctionBodyUnits } };
            // The function's bound, charged before any of its work: what is left of the previous one's goes
            // back first, so that a reservation never piles on another.
            _arena.release(_arena.reserved());
            auto const reservation = compileReservationOf(
                state.index, source, _config.target.architecture, _config.target.features);
            if (auto const reserved = _arena.reserve(reservation); !reserved)
                return std::unexpected { CompileError { .code = CompileErrorCode::BudgetExceeded,
                                                        .function = codeIndex,
                                                        .requested = reservation,
                                                        .limit = _arena.budget() } };
            auto const input = FunctionInput { .module = _module,
                                               .index = state.index,
                                               .config = _config,
                                               .target = _target,
                                               .cancellation = _cancellation,
                                               .memoryMinimumBytes = state.minimums,
                                               .memoryPageSizeLog2s = state.pageSizes,
                                               .verification = BuildVerification,
                                               .importedFunctions = importedFunctionsOf(_module.module()),
                                               .codeIndex = codeIndex,
                                               .contextReload = _contextReload,
                                               .contextOnReturn = _contextOnReturn,
                                               .contextSlots = _contextSlots };
            auto charge = ArenaLiveInCharge { _arena };
            auto const allocator = registerallocation::LinearScanAllocator { _config.limits, charge };
            // Every temporary of the function, from its own monotonic arena: given back chunk by chunk once
            // the function is done or cancelled, not allocation by allocation. Declared first, so it outlives
            // everything allocated from it.
            auto memory = FunctionArena { _arena, _cancellation };
            auto selected = selectFunction(input, memory);
            return selected.and_then([&](SelectedFunction& function) {
                _memoryAccesses.push_back(function.memoryAccesses);
                _records.push_back(FunctionRecords {});
                return allocator
                    .allocate(function.function, _target, _module.frameCost(codeIndex), _interruption, memory)
                    .and_then([&](machine::FrameLayout const& frame) {
                        auto const frames = state.buffer.frames().size();
                        auto const recorded =
                            RecordedSoFar { .returnAddresses = state.buffer.returnAddresses().size(),
                                            .landingPads = state.buffer.landingPads().size() };
                        auto own = labels;
                        if (!state.tailEntries.empty())
                            own.ownTailEntries = std::span { state.tailEntries }.subspan(
                                std::size_t { codeIndex } * machine::TailEntryKinds, machine::TailEntryKinds);
                        return _target.encode(function.function, frame, own, state.buffer, _interruption)
                            .and_then([&] {
                                return placeSafepoints(
                                    function, frame, state.buffer, codeIndex, frames, recorded);
                            });
                    })
                    .transform_error([&](CompileError error) {
                        // Allocation and encoding know no code index: the function they refused is this one.
                        error.function = codeIndex;
                        return error;
                    });
            });
        }

        /// How many return addresses and landing pads the buffer held before a function's encoding.
        struct RecordedSoFar
        {
            std::size_t returnAddresses = 0; ///< CodeBuffer::returnAddresses()'s size.
            std::size_t landingPads = 0;     ///< CodeBuffer::landingPads()'s size.
        };

        /// Records the safepoints of @p function, allocated with @p frame and just encoded into @p buffer
        /// (its frame description the one at index @p frame, its return addresses and landing pads from
        /// @p recorded on): each keyed by its return address, its roots' cells as frame-pointer-relative
        /// slots, its landing pads in its exception edges' order (P5b Decision D15), and the frame's spill
        /// range, which those slots lie in (P5b Decision D16). A function without safepoints
        /// records nothing, so every frame and every record stays P5's
        /// (StackMaps.noTablesWithoutExceptionHandling).
        /// @return Nothing; or TooManyStackMapSlots.
        [[nodiscard]] std::expected<void, CompileError> placeSafepoints(SelectedFunction const& selected,
                                                                        machine::FrameLayout const& frame,
                                                                        machine::CodeBuffer& buffer,
                                                                        uint32_t codeIndex,
                                                                        std::size_t frameIndex,
                                                                        RecordedSoFar recorded)
        {
            auto const& function = selected.function;
            if (function.safepoints().empty())
                return {};
            auto const rule = _target.stackRule();
            auto const range = spillRangeOf(frame, rule);
            buffer.setSpillRange(static_cast<uint32_t>(frameIndex), range.offset, range.bytes);
            // Each call's return address, which its encoder recorded (CodeBuffer::recordReturnAddress()), by
            // its instruction: one lookup per safepoint.
            constexpr auto NoReturnAddress = std::numeric_limits<uint64_t>::max();
            auto returnOffsets = std::vector<uint64_t>(function.instructionCount(), NoReturnAddress);
            for (auto const& address: buffer.returnAddresses().subspan(recorded.returnAddresses))
                returnOffsets[address.instruction] = address.offset;
            // Each safepoint's landing pads, which its encoder recorded in one run (CodeBuffer::
            // recordLandingPad()), by its instruction: where the run starts and how long it is.
            auto const pads = buffer.landingPads().subspan(recorded.landingPads);
            auto padRuns = std::vector<std::pair<std::size_t, std::size_t>>(function.instructionCount());
            for (auto const [position, pad]: core::views::enumerate(pads))
            {
                auto& run = padRuns[pad.instruction];
                if (run.second == 0)
                    run.first = static_cast<std::size_t>(position);
                Require(run.first + run.second
                        == static_cast<std::size_t>(position)); // one run per safepoint
                ++run.second;
            }
            auto placed = PlacedFunction { .codeIndex = codeIndex,
                                           .handlers = selected.handlers,
                                           .catches = selected.catches };
            auto slots = uint64_t { 0 };
            for (auto const& safepoint: function.safepoints())
            {
                auto const returnOffset = returnOffsets[safepoint.instruction];
                Require(returnOffset != NoReturnAddress);
                auto& cells = placed.slots.emplace_back();
                appendRootSlots(function, safepoint, frame, rule, cells);
                slots += cells.size();
                auto& landing = placed.pads.emplace_back();
                auto const [padsBegin, padsCount] = padRuns[safepoint.instruction];
                for (auto const& pad: pads.subspan(padsBegin, padsCount))
                    landing.push_back(narrowedOffset(pad.offset));
                placed.sites.push_back(SiteRecord { .returnOffset = narrowedOffset(returnOffset),
                                                    .kind = safepoint.kind,
                                                    .labelDepth = safepoint.labelDepth,
                                                    .handler = safepoint.handler,
                                                    .opaqueCount = safepoint.opaqueCount,
                                                    .slots = cells,
                                                    .landingPads = landing });
            }
            // A backstop: translation refused the function once its roots, a slot each, passed the cap
            // (withinStackMapSlotCap()), and neither the passes nor selection add a root.
            if (slots > _config.limits.maxStackMapSlots)
                // uncovered-begin(stack-map-slots-refused-in-translation)
                return std::unexpected { CompileError { .code = CompileErrorCode::TooManyStackMapSlots,
                                                        .requested = slots,
                                                        .limit = _config.limits.maxStackMapSlots } };
            // uncovered-end(stack-map-slots-refused-in-translation)
            _records[codeIndex] = FunctionRecords { .entries = placed.sites.size(), .slots = slots };
            _placed.push_back(std::move(placed));
            return {};
        }

        /// Nothing while @p bytes, the code of @p function and what of its adapter is built (the entry
        /// trampoline's without a function), with its fault sites (sizeof(FaultSite) each), are within its
        /// cap and the module's code within MaxModuleCodeBytes; ArtifactTooLarge otherwise, at @p function,
        /// or at none past the module's.
        [[nodiscard]] std::expected<void, CompileError> checkCap(machine::CodeBuffer const& buffer,
                                                                 uint64_t bytes,
                                                                 std::optional<uint32_t> function) const
        {
            return checkModuleCap(buffer).and_then([&]() -> std::expected<void, CompileError> {
                auto shape = function ? artifactShapeOf(_module.module(), *function) : ArtifactShape {};
                if (function)
                {
                    shape.memoryAccesses = _memoryAccesses[*function];
                    shape.stackMapEntries = _records[*function].entries;
                    shape.stackMapSlots = _records[*function].slots;
                }
                auto const cap = artifactCapOf(_config.limits, _config.target.architecture, shape);
                if (bytes <= cap)
                    return {};
                return std::unexpected { CompileError { .code = CompileErrorCode::ArtifactTooLarge,
                                                        .function = function,
                                                        .requested = bytes,
                                                        .limit = cap } };
            });
        }

        /// Nothing while the module's code in @p buffer is within MaxModuleCodeBytes; ArtifactTooLarge, at no
        /// function, otherwise.
        [[nodiscard]] static std::expected<void, CompileError> checkModuleCap(
            machine::CodeBuffer const& buffer)
        {
            if (buffer.offset() <= MaxModuleCodeBytes)
                return {};
            // uncovered-begin(module-code-past-offsets)
            return std::unexpected { CompileError { .code = CompileErrorCode::ArtifactTooLarge,
                                                    .requested = buffer.offset(),
                                                    .limit = MaxModuleCodeBytes } };
            // uncovered-end(module-code-past-offsets)
        }

        CompileConfig const& _config;
        machine::ITarget const& _target;
        runtime::ICountingArena& _arena;
        CompileCancellation const& _cancellation;
        CancellationInterruption _interruption; ///< _cancellation, as allocation and encoding ask it.
        validate::ValidatedModule const& _module;
        std::span<runtime::ContextSlotImport const> _contextSlots; ///< The imports that are slot accesses.
        ICodeSealer* _sealer; ///< Where the code is sealed from the buffer; none to hold it in CompiledCode.
        /// Whether the module's functions reload their context after every call (P5b Decision D7).
        machine::ContextReload _contextReload;
        /// Per code index, whether its function returns with its caller's context (P5b Decision D7); empty
        /// where the module does not reload its context.
        std::vector<machine::ContextOnReturn> _contextOnReturn;
        /// Per code index compiled so far, the guest memory accesses translation counted in its function.
        std::vector<uint64_t> _memoryAccesses;
        /// Per code index compiled so far, its stack-map records' count (P5b Decision D22's cap growth).
        struct FunctionRecords
        {
            uint64_t entries = 0; ///< Its safepoints' entries.
            uint64_t slots = 0;   ///< Their slots.
        };
        std::vector<FunctionRecords> _records;
        /// One function's safepoints as its encoding placed them, until the module's records are built. A
        /// site's slots point into slots' vectors, whose buffers stay put as the functions are moved.
        struct PlacedFunction
        {
            uint32_t codeIndex = 0;                     ///< The function.
            std::vector<HandlerRecord> handlers {};     ///< Its handlers, which its sites' indices name.
            std::vector<CatchRecord> catches {};        ///< Their clauses.
            std::vector<SiteRecord> sites {};           ///< Its safepoints.
            std::vector<std::vector<int32_t>> slots {}; ///< Per site, its slots.
            std::vector<std::vector<uint32_t>> pads {}; ///< Per site, its landing pads' code offsets.
        };
        /// The functions with safepoints compiled so far (none where the compile's features leave exception
        /// handling out).
        std::vector<PlacedFunction> _placed;
        std::optional<uint32_t> _current {}; ///< The function being compiled, which a refusal names.
    };
} // namespace

namespace
{
    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: CompileWeightImmediates)
                if (std::to_underlying(row.immediate) != index++)
                    return false;
            return index == std::to_underlying(binary::LastImmediateKind) + std::size_t { 1 };
        }(),
        "CompileWeightImmediates must hold one row per ImmediateKind, at the index of its enumerator");

    // No opcode the compiler compiles reserves as Plain by omission: one whose immediate does not decide its
    // class has a row. It walks moduleFeatures(), which leaves the Intermediate tail calls out: when their
    // row turns Staged or Compiled, it demands the weight rows of return_call, return_call_indirect and
    // return_call_ref. The row lookup is a lambda of the check, not a function: MSVC refuses a consteval call
    // inside the lambda as not a constant expression (C7595), and a constexpr function no code calls at run
    // time is a function no test covers.
    static_assert(
        std::ranges::all_of(binary::OpcodeTable,
                            [](binary::OpcodeInfo const& info) {
                                return !moduleFeatures().includes(info.required)
                                       || CompileWeightImmediates[std::to_underlying(info.immediate)].weight
                                              != ImmediateWeight::NeedsRow
                                       || std::ranges::any_of(CompileWeightOpcodes,
                                                              [&](CompileWeightOpcode const& row) {
                                                                  return row.opcode == info.opcode;
                                                              });
                            }),
        "an opcode the compiler compiles whose immediate names a function, a table, a segment, a memory, a "
        "type or a tag needs a CompileWeightOpcodes row (and a weight probe, Hostile_test.cpp)");

    /// Every opcode's weight class, by its index: CompileWeightOpcodes' rows, its immediate's elsewhere
    /// (Plain for a row-less opcode the compiler does not compile, which is refused before it reserves).
    constexpr auto WeightClassOfOpcode = [] {
        auto classes = std::array<CompileWeightClass, binary::OpcodeCount> {};
        for (auto const& info: binary::OpcodeTable)
            classes[std::to_underlying(info.opcode)] =
                CompileWeightImmediates[std::to_underlying(info.immediate)].weight
                        == ImmediateWeight::MemoryAccess
                    ? CompileWeightClass::MemoryAccess
                    : CompileWeightClass::Plain;
        for (auto const& row: CompileWeightOpcodes)
            classes[std::to_underlying(row.opcode)] = row.weightClass;
        return classes;
    }();

    /// Where a call's callee type is found, which decides how many arguments it passes.
    enum class CalleeType : uint8_t
    {
        None,       ///< No call: it passes no arguments.
        OfFunction, ///< The type of the function its immediate names (call, return_call).
        Immediate,  ///< The type its immediate names (call_indirect, call_ref and their return_ forms).
    };

    /// Where the callee type of @p info's instructions is found: a call of any form is of the Call or the
    /// CallIndirect class, and its immediate names the callee or its type.
    [[nodiscard]] consteval CalleeType calleeTypeOf(binary::OpcodeInfo const& info) noexcept
    {
        auto const weightClass = WeightClassOfOpcode[std::to_underlying(info.opcode)];
        if (weightClass != CompileWeightClass::Call && weightClass != CompileWeightClass::CallIndirect)
            return CalleeType::None;
        switch (info.immediate)
        {
            case binary::ImmediateKind::FunctionIndex: return CalleeType::OfFunction;
            case binary::ImmediateKind::CallIndirect:
            case binary::ImmediateKind::TypeIndex: return CalleeType::Immediate;
            default: return CalleeType::None;
        }
    }

    // Every call names its callee or its type: a row added to the Call or CallIndirect class with another
    // immediate fails the build, rather than reserving none of its arguments.
    static_assert([]() consteval {
        for (auto const& info: binary::OpcodeTable)
        {
            auto const weightClass = WeightClassOfOpcode[std::to_underlying(info.opcode)];
            if ((weightClass == CompileWeightClass::Call || weightClass == CompileWeightClass::CallIndirect)
                && calleeTypeOf(info) == CalleeType::None)
                return false;
        }
        return true;
    }());

    /// Every opcode's CalleeType, by its index.
    constexpr auto CalleeTypeOfOpcode = []() consteval {
        auto callees = std::array<CalleeType, binary::OpcodeCount> {};
        for (auto const& info: binary::OpcodeTable)
            callees[std::to_underlying(info.opcode)] = calleeTypeOf(info);
        return callees;
    }();

    // A body has at most a few million units (DecodeLimits, maxFunctionBodyUnits) and a weight is a few
    // kilobytes: their products and sums stay far from uint64_t's range.
    static_assert(std::ranges::all_of(CompileWeights, [](CompileWeightRow const& row) {
        return std::ranges::all_of(row.bytesPerUnit, [](uint64_t bytes) { return bytes < (1U << 20); });
    }));
    static_assert(std::ranges::all_of(CompileWeightsWithFeature, [](CompileWeightWithFeature const& row) {
        return row.bytesPerUnit < (1U << 20U);
    }));
} // namespace

CompileWeightClass classOf(binary::Opcode opcode) noexcept
{
    return WeightClassOfOpcode[std::to_underlying(opcode)];
}

uint64_t callArgumentsOf(translation::ModuleIndex const& index, binary::Function const& function) noexcept
{
    auto const& module = index.module();
    auto arguments = uint64_t { 0 };
    for (auto const& instruction: function.body)
    {
        auto const callee = CalleeTypeOfOpcode[std::to_underlying(instruction.opcode)];
        if (callee == CalleeType::None)
            continue;
        auto const type =
            callee == CalleeType::OfFunction ? index.functionType(instruction.a) : instruction.a;
        ISOLINE_PRECONDITION(type < module.types.size());
        arguments += module.funcType(type).params.size();
    }
    return arguments;
}

uint64_t compileReservationOf(translation::ModuleIndex const& index,
                              binary::Function const& function,
                              machine::Architecture architecture,
                              machine::CpuFeatures features) noexcept
{
    auto const& module = index.module();
    ISOLINE_PRECONDITION(function.typeIndex < module.types.size());
    auto const weight = [architecture, features](CompileWeightClass weightClass) {
        return compileWeightOf(weightClass, architecture, features);
    };
    auto bytes = CompileFunctionOverheadBytes[std::to_underlying(architecture)];
    for (auto const& instruction: function.body)
        bytes += weight(WeightClassOfOpcode[std::to_underlying(instruction.opcode)]);
    bytes += weight(CompileWeightClass::SwitchLabel) * function.brTableLabels.size();
    bytes += weight(CompileWeightClass::Plain) * (function.catchClauses.size() + function.selectTypes.size());
    bytes += weight(CompileWeightClass::Local) * uint64_t { function.localCount };
    bytes += weight(CompileWeightClass::Parameter) * module.funcType(function.typeIndex).params.size();
    bytes += weight(CompileWeightClass::CallArgument) * callArgumentsOf(index, function);
    return bytes;
}

uint64_t compileReservationOf(binary::Module const& module,
                              binary::Function const& function,
                              machine::Architecture architecture,
                              machine::CpuFeatures features)
{
    auto const index = translation::ModuleIndex { module, *std::pmr::new_delete_resource() };
    return compileReservationOf(index, function, architecture, features);
}

ArtifactShape artifactShapeOf(binary::Module const& module, uint32_t codeIndex) noexcept
{
    ISOLINE_PRECONDITION(codeIndex < module.code.size() && codeIndex < module.functions.size());
    auto const& function = module.code[codeIndex];
    auto const& type = module.funcType(module.functions[codeIndex]);
    return ArtifactShape { .bodyUnits = binary::bodyUnits(function),
                           .locals =
                               uint64_t { function.localCount } + type.params.size() + type.results.size() };
}

uint64_t artifactCapOf(CompileLimits const& limits,
                       machine::Architecture architecture,
                       ArtifactShape shape) noexcept
{
    auto const& row = ArtifactExpansionTable[std::to_underlying(architecture)];
    // A body has at most a few million units and a function at most a few million locals (DecodeLimits),
    // and an expansion is a few hundred bytes: the products and their sum stay far from uint64_t's range.
    auto const derived = (row.bytesPerUnit * shape.bodyUnits) + (row.bytesPerLocal * shape.locals);
    // An access is at least three bytes of its function (DecodeLimits bounds those), so the allowance stays
    // as far from uint64_t's range.
    return std::min(limits.artifactBytesCeiling, std::max(limits.artifactBytesFloor, derived))
           + (uint64_t { limits.artifactBytesPerMemoryAccess } * shape.memoryAccesses)
           + (uint64_t { StackMapEntryBytes } * shape.stackMapEntries)
           + (uint64_t { StackMapSlotBytes } * shape.stackMapSlots);
}

std::expected<void, CompileError> checkArtifactCaps(CompiledCode const& code,
                                                    binary::Module const& module) noexcept
{
    auto const& limits = code.config.limits;
    auto const architecture = code.config.target.architecture;
    auto const functions = code.functionOffsets.size();
    ISOLINE_PRECONDITION(functions == module.code.size() && code.adapterOffsets.size() == functions);
    auto const padding = ArtifactPaddingBytes;
    auto const tail = code.unwindTableBytes == 0 ? uint64_t { code.codeBytes } : code.unwindTableOffset;
    auto const over = [](std::optional<uint32_t> function, uint64_t bytes, uint64_t cap) {
        return std::unexpected { CompileError { .code = CompileErrorCode::ArtifactTooLarge,
                                                .function = function,
                                                .requested = bytes,
                                                .limit = cap } };
    };
    for (auto const codeIndex: std::views::iota(std::size_t { 0 }, functions))
    {
        auto const next = codeIndex + 1;
        auto const functionEnd = next < functions ? code.functionOffsets[next] : code.trampolineOffset;
        auto const adapterEnd = next < functions ? code.adapterOffsets[next] : tail;
        // The sites are ascending (checkStructure()), so a function's are one run: two binary searches, not
        // a scan of every site per function.
        auto const sites = std::ranges::distance(
            std::ranges::lower_bound(
                code.faultSites, code.functionOffsets[codeIndex], {}, &FaultSite::codeOffset),
            std::ranges::lower_bound(code.faultSites, functionEnd, {}, &FaultSite::codeOffset));
        auto const bytes = uint64_t { functionEnd - code.functionOffsets[codeIndex] }
                           + (adapterEnd - code.adapterOffsets[codeIndex])
                           + (static_cast<uint64_t>(sites) * sizeof(FaultSite));
        auto shape = artifactShapeOf(module, static_cast<uint32_t>(codeIndex));
        shape.memoryAccesses = shape.bodyUnits;
        auto const cap = artifactCapOf(limits, architecture, shape) + padding;
        if (bytes > cap)
            return over(static_cast<uint32_t>(codeIndex), bytes, cap);
    }
    auto const trampolineEnd = functions == 0 ? tail : code.adapterOffsets.front();
    auto const trampolineCap = artifactCapOf(limits, architecture, ArtifactShape {}) + padding;
    if (auto const bytes = uint64_t { trampolineEnd } - code.trampolineOffset; bytes > trampolineCap)
        return over(std::nullopt, bytes, trampolineCap);
    return {};
}

namespace
{
    /// Whether @p input's module records an exception site at every call: as its translation decides it,
    /// where the compile's features hold exception handling or the module uses it (P5b Decisions D6, D16).
    [[nodiscard]] machine::SiteTables siteTablesOf(FunctionInput const& input) noexcept
    {
        auto const sites =
            translation::exceptionSitesFor(input.config.features, input.target.loweredFeatures())
                    == translation::ExceptionSites::AtEveryCall
                ? translation::ExceptionSites::AtEveryCall
                : input.index.exceptionSites();
        return sites == translation::ExceptionSites::AtEveryCall ? machine::SiteTables::Present
                                                                 : machine::SiteTables::None;
    }
} // namespace

std::expected<SelectedFunction, CompileError> selectFunction(FunctionInput const& input,
                                                             std::pmr::memory_resource& memory)
{
    // Guard-page code is the target row's to offer (machine::offersGuardPages()): a backend without its
    // sequences refuses it here, never miscompiles it.
    if (input.config.boundsMode == BoundsMode::GuardPages
        && !machine::offersGuardPages(input.targetRows, input.config.target.architecture))
        return std::unexpected { CompileError { .code = CompileErrorCode::UnsupportedTarget } };
    // What the target lowers ahead of CompilerFeatureTable translates too: a test target's
    // (compiledFeaturesFor()).
    auto const targetFeatures = input.target.loweredFeatures();
    auto const lowered = translatedFeaturesWith(compiledFeaturesFor(input.config.features, targetFeatures));
    auto translated = translation::translate(
        translation::TranslationInput {
            .module = input.module,
            .index = input.index,
            .codeIndex = input.codeIndex,
            .mode = input.config.mode,
            .limits = input.config.limits,
            .cancellation = input.cancellation,
            .boundsMode = input.config.boundsMode,
            .layout = input.config.layout,
            .storeAtomicity = runtime::storeFaultAtomicityOf(
                machine::platformArchitectureOf(input.config.target.architecture)),
            .features = lowered,
            .observerPolls = input.config.observerPolls,
            .exceptionSites = translation::exceptionSitesFor(input.config.features, targetFeatures),
            .tracedReferences = translation::tracedReferencesFor(input.config.features, targetFeatures),
            .contextSlots = input.contextSlots },
        memory);
    auto const interruption = CancellationInterruption { input.cancellation };
    auto const selection = machine::SelectionContext { .config = input.config,
                                                       .module = input.module,
                                                       .codeIndex = input.codeIndex,
                                                       .importedFunctions = input.importedFunctions,
                                                       .interruption = interruption,
                                                       .memory = memory,
                                                       .memoryMinimumBytes = input.memoryMinimumBytes,
                                                       .contextReload = input.contextReload,
                                                       .contextOnReturn = input.contextOnReturn,
                                                       .siteTables = siteTablesOf(input),
                                                       .lowered = input.target.loweredFeatures() };
    return translated.and_then([&](intermediate::Function& function) {
        auto const memoryAccesses = translation::memoryAccessesOf(function);
        auto const* const row = machine::targetRowOf(input.targetRows, input.config.target.architecture);
        auto const loopRegisterBudget =
            row != nullptr ? machine::loopRegisterBudgetOf(input.target, *row) : 0;
        auto passes = optimization::PassContext { .module = input.module,
                                                  .config = input.config,
                                                  .interruption = interruption,
                                                  .memory = memory,
                                                  .verification = input.verification,
                                                  .codeIndex = input.codeIndex,
                                                  .memoryMinimumBytes = input.memoryMinimumBytes,
                                                  .memoryPageSizeLog2s = input.memoryPageSizeLog2s,
                                                  .loopRegisterBudget = loopRegisterBudget };
        return optimization::runPasses(function, passes, optimization::PassTable)
            .and_then([&] { return input.target.select(function, selection); })
            .and_then(
                [&](machine::MachineFunction&& selected) -> std::expected<SelectedFunction, CompileError> {
                    // Its handlers and their clauses, which the stack maps name, kept before the IR goes.
                    auto handlers =
                        std::vector<HandlerRecord>(function.handlers().begin(), function.handlers().end());
                    auto catches =
                        std::vector<CatchRecord>(function.catches().begin(), function.catches().end());
                    // The IR is done with: given back pool by pool, polled, before the allocation's first
                    // question.
                    auto poll = intermediate::InterruptionPoll { &interruption };
                    if (function.release(poll) == intermediate::WalkControl::Stop)
                        return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
                    return SelectedFunction { .function = std::move(selected),
                                              .memoryAccesses = memoryAccesses,
                                              .handlers = std::move(handlers),
                                              .catches = std::move(catches) };
                });
    });
}

Compiler::Compiler(CompileConfig config,
                   machine::ITarget const& target,
                   runtime::ICountingArena& arena,
                   CompileCancellation const& cancellation):
    _config { config }, _target { &target }, _arena { &arena }, _cancellation { &cancellation }
{
    Require(target.description() == _config.target);
    // A feature no plan of the compiler compiles is refused before any compile; one it does not compile yet
    // is refused module by module, by use (checkModule()).
    Require(plannedFeatures().includes(_config.features));
}

std::expected<void, CompileError> checkConsistent(machine::CpuFeatures features) noexcept
{
    if (machine::missingImplications(features) != machine::CpuFeatures {})
        return std::unexpected { CompileError { .code = CompileErrorCode::InconsistentCpuFeatures } };
    return {};
}

std::expected<CompiledCode, CompileError> Compiler::compile(
    validate::ValidatedModule const& module, std::span<runtime::ContextSlotImport const> contextSlots) const
{
    return compileWith(module, contextSlots, nullptr);
}

std::expected<CompiledCode, CompileError> Compiler::compile(
    validate::ValidatedModule const& module,
    std::span<runtime::ContextSlotImport const> contextSlots,
    ICodeSealer& sealer) const
{
    return compileWith(module, contextSlots, &sealer);
}

std::expected<CompiledCode, CompileError> Compiler::compileWith(
    validate::ValidatedModule const& module,
    std::span<runtime::ContextSlotImport const> contextSlots,
    ICodeSealer* sealer) const
{
    // Constant folding runs on host float arithmetic: the IEEE defaults, whatever the caller's environment.
    auto const environment = runtime::FloatEnvironmentScope { runtime::libraryRoundingMode() };
    return ModuleCompile { _config, *_target, *_arena, *_cancellation, module, contextSlots, sealer }.run();
}

} // namespace isoline::compiler
