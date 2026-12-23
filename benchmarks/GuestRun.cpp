// SPDX-License-Identifier: Apache-2.0
#include "GuestRun.hpp"

#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::benchmarks
{

namespace
{

    /// The name of each step a run can fail at, in GuestRunError's order.
    constexpr auto GuestRunErrorNames =
        std::to_array<std::string_view>({ "load", "instantiate", "export", "call", "prepare" });
    static_assert(GuestRunErrorNames.size() == static_cast<std::size_t>(GuestRunError::PrepareFailed) + 1);

    /// outOfBoundsModule()'s bytes: (memory 1) (func (export "run") (param i32) (result i64)
    /// (i64.load offset=65536 (local.get 0))).
    constexpr auto OutOfBoundsModuleBytes = std::to_array<uint8_t>({
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,       // magic, version
        0x01, 0x06, 0x01, 0x60, 0x01, 0x7f, 0x01, 0x7e,       // type: (i32) -> i64
        0x03, 0x02, 0x01, 0x00,                               // function 0 of type 0
        0x05, 0x03, 0x01, 0x00, 0x01,                         // memory: 1 page
        0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e, 0x00, 0x00, // export "run" = function 0
        0x0a, 0x0b, 0x01, 0x09, 0x00, 0x20, 0x00, 0x29, 0x03, 0x80, 0x80, 0x04, 0x0b, // code
    });

    /// Whether @p error is the trap of an out-of-bounds memory access.
    bool isOutOfBounds(api::CallError const& error)
    {
        auto const* const trapped = std::get_if<runtime::Trap>(&error.detail);
        return trapped != nullptr && trapped->code == runtime::TrapCode::OutOfBoundsMemoryAccess;
    }

    /// What each kind of load error is, in api::LoadError's order.
    constexpr auto LoadErrorNames = std::to_array<std::string_view>({ "the module is too large",
                                                                      "out of host memory",
                                                                      "the module is malformed",
                                                                      "the module is invalid",
                                                                      "lowering it is past a compile limit",
                                                                      "the compiler refused it",
                                                                      "the engine cannot run on this host",
                                                                      "the precompiled code was refused" });
    static_assert(LoadErrorNames.size() == std::variant_size_v<api::LoadError>);

    /// What each way a call can fail is, in api::CallFailure's order.
    constexpr auto CallFailureNames = std::to_array<std::string_view>({ "trap",
                                                                        "interrupted",
                                                                        "host failure",
                                                                        "uncaught exception",
                                                                        "argument mismatch",
                                                                        "foreign handle",
                                                                        "store deleted" });
    static_assert(CallFailureNames.size() == static_cast<std::size_t>(api::CallFailure::StoreDeleted) + 1);

    /// A run that failed at @p error for @p detail.
    std::unexpected<GuestRunFailure> failure(GuestRunError error, std::string detail)
    {
        return std::unexpected { GuestRunFailure { .error = error, .detail = std::move(detail) } };
    }

    /// How @p error reads in a report: its failure, and its trap's message where it trapped.
    std::string describe(api::CallError const& error)
    {
        auto description = std::string { CallFailureNames[static_cast<std::size_t>(error.failure())] };
        if (auto const* const trapped = std::get_if<runtime::Trap>(&error.detail))
            description += std::format(": {}", runtime::specMessage(*trapped));
        return description;
    }

    /// Calls @p run @p invocations times on @p store, each call to end as @p Outcome says. The outcome is a
    /// template argument so that the loop tests it once, not at every call: the host→guest call row counts
    /// this loop's body, and a test the engine does not make is no part of the engine's call.
    /// @return Nothing, or the first call that ended otherwise (CallFailed).
    template <RunOutcome Outcome>
    std::expected<void, GuestRunFailure> callEach(api::Store& store,
                                                  api::Function const& run,
                                                  std::span<api::Value const> args,
                                                  std::span<api::Value> results,
                                                  uint32_t invocations)
    {
        for ([[maybe_unused]] auto const invocation: std::views::iota(uint32_t { 0 }, invocations))
        {
            auto const called = store.call(run, args, results);
            if constexpr (Outcome == RunOutcome::TrapsOutOfBounds)
            {
                if (called)
                    return failure(GuestRunError::CallFailed, "run() returned where it should have trapped");
                if (!isOutOfBounds(called.error()))
                    return failure(GuestRunError::CallFailed, describe(called.error()));
            }
            else if (!called)
                return failure(GuestRunError::CallFailed, describe(called.error()));
        }
        return {};
    }

    /// The client of the debugger a run of debug code has (DebugCode::Emitted): it counts the stops, of which
    /// there are to be none.
    class IdleDebugHandler final: public debug::IDebugHandler
    {
      public:
        [[nodiscard]] debug::Resume onStop(debug::PausedGuest& /*guest*/) override
        {
            ++_stops;
            return {};
        }

        /// How often the guest stopped.
        [[nodiscard]] uint64_t stops() const noexcept { return _stops; }

      private:
        uint64_t _stops = 0;
    };

    /// A module of one function that returns, `(module (func))`: what a debugger's breakpoint is in while a
    /// guest runs. Not the guest's own, of whose functions no run says beforehand which it leaves out.
    constexpr auto NeverCalledModuleBytes = std::to_array<uint8_t>({
        0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00, // the magic number and the version
        0x01, 0x04, 0x01, 0x60, 0x00, 0x00,             // the type section: [] -> []
        0x03, 0x02, 0x01, 0x00,                         // the function section
        0x0A, 0x04, 0x01, 0x02, 0x00, 0x0B,             // the code section: no locals, end
    });

    /// Instantiates NeverCalledModuleBytes in @p store and sets a breakpoint of @p debugger in its function.
    /// @return Nothing, or that one of them failed.
    std::expected<void, GuestRunFailure> setIdleBreakpoint(api::Engine const& engine,
                                                           api::Store& store,
                                                           debug::Debugger& debugger)
    {
        auto const module = engine.load(std::as_bytes(std::span { NeverCalledModuleBytes }));
        if (!module)
            return failure(GuestRunError::LoadFailed, std::string { LoadErrorNames[module.error().index()] });
        auto const breakpoint = debug::CodeMap::of(*module)
                                    .and_then([](debug::CodeMap const& map) { return map.locationOf(0, 0); })
                                    .and_then([&](debug::CodeLocation const& where) {
                                        return debugger.setBreakpoint(*module, where);
                                    });
        if (!breakpoint || !store.instantiate(*module, api::Imports {}))
            return failure(GuestRunError::InstantiateFailed, "no breakpoint could be set");
        return {};
    }

    /// Splits @p text into its lines, without their line ends.
    std::vector<std::string_view> linesOf(std::string_view text)
    {
        auto lines = std::vector<std::string_view> {};
        for (auto const line: text | std::views::split('\n'))
        {
            auto view = std::string_view { line.begin(), line.end() };
            if (view.ends_with('\r'))
                view.remove_suffix(1);
            lines.push_back(view);
        }
        return lines;
    }

    /// @p text without its leading and trailing blanks.
    std::string_view trimmed(std::string_view text)
    {
        auto const first = text.find_first_not_of(" \t");
        if (first == std::string_view::npos)
            return {};
        auto const last = text.find_last_not_of(" \t");
        return text.substr(first, last - first + 1);
    }

    /// Whether @p text is a SHA-256 in lowercase hex.
    bool isSha256(std::string_view text)
    {
        return text.size() == 64 && std::ranges::all_of(text, [](char c) {
                   return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
               });
    }

    /// What the value of a guest's attribute row is.
    enum class AttributeValue : uint8_t
    {
        Text,   ///< Any text.
        Sha256, ///< A SHA-256 in lowercase hex.
    };

    /// A row of a guest's entry beyond its hash row: the suffix that makes its key, the GuestRow field it
    /// sets, and what its value is.
    struct GuestAttribute
    {
        std::string_view suffix;
        std::string GuestRow::* field;
        AttributeValue value;
    };

    /// Every attribute row a guest of the lock can have. Adding one is adding a row and its GuestRow field.
    constexpr auto GuestAttributes = std::to_array<GuestAttribute>({
        { .suffix = ".features", .field = &GuestRow::features, .value = AttributeValue::Text },
        { .suffix = ".source", .field = &GuestRow::source, .value = AttributeValue::Text },
        { .suffix = ".source-sha256", .field = &GuestRow::sourceSha256, .value = AttributeValue::Sha256 },
    });

} // namespace

std::string_view nameOf(GuestRunError error) noexcept
{
    return GuestRunErrorNames[static_cast<std::size_t>(error)];
}

api::EngineConfig configuredForEngine(api::EngineConfig config, compiler::machine::CpuFeatures cpu)
{
    auto const* const row = api::engines::rowOf(config.engine);
    if (row != nullptr
        && api::engines::engineUseOf(row->engine).compile == api::engines::CompileUse::Compiled)
    {
        config.features = api::compiledFeatures();
        config.cpuFeatures = cpu;
    }
    return config;
}

BoundsRow const* boundsNamed(std::string_view name) noexcept
{
    auto const row = std::ranges::find(BoundsTable, name, &BoundsRow::name);
    return row == BoundsTable.end() ? nullptr : std::to_address(row);
}

api::EngineConfig withBounds(api::EngineConfig config,
                             BoundsRow const& row,
                             std::shared_ptr<execution::FaultHandler> faultHandler,
                             uint64_t pageSize)
{
    config.store.maxMemoryBytes = row.memoryCapBytes;
    if (row.checks == BoundsChecks::GuardPages)
        config.guardPages =
            api::GuardPageMode { .layout = runtime::layoutOf(row.layout, row.memoryCapBytes, pageSize),
                                 .faultHandler = std::move(faultHandler) };
    return config;
}

std::span<std::byte const> outOfBoundsModule() noexcept
{
    return std::as_bytes(std::span { OutOfBoundsModuleBytes });
}

std::expected<GuestRunResult, GuestRunFailure> runGuest(api::EngineConfig const& config,
                                                        GuestRunRequest const& request,
                                                        core::IClock const& clock)
{
    auto const engine = api::Engine { config };
    auto const preparation = engine.prepareThread();
    if (!preparation)
        return failure(GuestRunError::PrepareFailed,
                       std::format("the thread could not be prepared (error {})",
                                   std::to_underlying(preparation.error())));
    auto const allocator = engine.defaultMemoryAllocator();
    auto idleHandler = IdleDebugHandler {};
    auto debugger = std::optional<debug::Debugger> {};
    auto options = api::StoreOptions {};
    if (config.debugCode == api::DebugCode::Emitted)
        options.debugger = &debugger.emplace(idleHandler);

    auto const loadStart = clock.now();
    auto const module = engine.load(request.module);
    if (!module)
        return failure(GuestRunError::LoadFailed, std::string { LoadErrorNames[module.error().index()] });
    auto store = api::Store { engine, *allocator, options };
    auto const instance = store.instantiate(*module, api::Imports {});
    if (!instance)
        return failure(GuestRunError::InstantiateFailed,
                       std::format("instantiation failed (error kind {})", instance.error().index()));
    auto const load = clock.now() - loadStart;
    if (debugger)
        if (auto const set = setIdleBreakpoint(engine, store, *debugger); !set)
            return std::unexpected { set.error() };
    if (request.onInstantiated)
        request.onInstantiated(store);

    auto const run = instance->function("run");
    if (!run)
        return failure(GuestRunError::NoRunExport, "the guest exports no function named run");

    auto const args = std::array { api::Value { api::I32 { request.iterations } } };
    auto results = std::array { api::Value { api::I64 {} } };
    auto const invokeStart = clock.now();
    auto const called =
        request.outcome == RunOutcome::TrapsOutOfBounds
            ? callEach<RunOutcome::TrapsOutOfBounds>(store, *run, args, results, request.invocations)
            : callEach<RunOutcome::Returns>(store, *run, args, results, request.invocations);
    if (!called)
        return std::unexpected { called.error() };
    auto const invoke = clock.now() - invokeStart;
    if (idleHandler.stops() != 0)
        return failure(GuestRunError::CallFailed,
                       "the guest stopped under a debugger that asked for nothing");
    if (request.outcome == RunOutcome::TrapsOutOfBounds)
        return GuestRunResult { .checksum = 0, .load = load, .invoke = invoke };

    auto const* const checksum = std::get_if<api::I64>(results.data());
    if (checksum == nullptr)
        return failure(GuestRunError::CallFailed, "run() did not return an i64");
    return GuestRunResult { .checksum = checksum->bits, .load = load, .invoke = invoke };
}

std::expected<std::vector<GuestRow>, GuestLockError> parseGuestLock(std::string_view text)
{
    // Each guest with the line of its hash row, which a missing attribute row is reported at, and each
    // attribute row with the guest it names, its row of GuestAttributes and its line.
    struct AttributeEntry
    {
        std::string file;
        std::size_t attribute = 0;
        std::string value;
        std::size_t line = 0;
    };
    auto hashRows = std::vector<std::pair<GuestRow, std::size_t>> {};
    auto attributes = std::vector<AttributeEntry> {};
    auto lineNumber = std::size_t { 0 };
    for (auto const line: linesOf(text))
    {
        ++lineNumber;
        auto const content = trimmed(line.substr(0, line.find('#')));
        if (content.empty())
            continue;
        auto const equals = content.find('=');
        if (equals == std::string_view::npos)
            return std::unexpected { GuestLockError { .line = lineNumber,
                                                      .reason = "not a `key = value` row" } };
        auto const key = trimmed(content.substr(0, equals));
        auto const value = trimmed(content.substr(equals + 1));
        auto const attribute = std::ranges::find_if(
            GuestAttributes, [key](auto const& row) { return key.ends_with(row.suffix); });
        if (attribute != GuestAttributes.end())
        {
            if (attribute->value == AttributeValue::Sha256 && !isSha256(value))
                return std::unexpected { GuestLockError {
                    .line = lineNumber, .reason = "the value is not a SHA-256 in lowercase hex" } };
            attributes.push_back(
                AttributeEntry { .file = std::string { key.substr(0, key.size() - attribute->suffix.size()) },
                                 .attribute = static_cast<std::size_t>(attribute - GuestAttributes.begin()),
                                 .value = std::string { value },
                                 .line = lineNumber });
            continue;
        }
        if (!key.ends_with(".wasm"))
            return std::unexpected { GuestLockError { .line = lineNumber,
                                                      .reason = "the key names no .wasm guest" } };
        if (!isSha256(value))
            return std::unexpected { GuestLockError {
                .line = lineNumber, .reason = "the value is not a SHA-256 in lowercase hex" } };
        hashRows.emplace_back(GuestRow { .file = std::string { key }, .sha256 = std::string { value } },
                              lineNumber);
    }
    for (auto const& entry: attributes)
    {
        if (std::ranges::none_of(hashRows, [&](auto const& row) { return row.first.file == entry.file; }))
            return std::unexpected { GuestLockError {
                .line = entry.line, .reason = std::format("{} has no hash row", entry.file) } };
    }
    auto rows = std::vector<GuestRow> {};
    for (auto& [row, rowLine]: hashRows)
    {
        for (auto const& entry: attributes)
        {
            if (entry.file == row.file)
                row.*GuestAttributes[entry.attribute].field = entry.value;
        }
        if (row.features.empty())
            return std::unexpected { GuestLockError {
                .line = rowLine, .reason = std::format("{} has no features row", row.file) } };
        if (row.source.empty() != row.sourceSha256.empty())
            return std::unexpected { GuestLockError {
                .line = rowLine, .reason = std::format("{} has a source or its SHA-256 alone", row.file) } };
        rows.push_back(std::move(row));
    }
    return rows;
}

std::expected<FeatureSet, std::string> featuresOf(GuestRow const& row)
{
    auto features = FeatureSet::none();
    for (auto const part: std::string_view { row.features } | std::views::split(','))
    {
        auto const name = trimmed(std::string_view { part.begin(), part.end() });
        auto const known = std::ranges::find(WasmToolsFeatureTable, name, &WasmToolsFeatureRow::name);
        if (known == WasmToolsFeatureTable.end())
            return std::unexpected { std::format("{} names the feature '{}', which no row of "
                                                 "WasmToolsFeatureTable has",
                                                 row.file,
                                                 name) };
        if (known->feature)
            features = features.with(*known->feature);
    }
    return features;
}

} // namespace isoline::benchmarks
