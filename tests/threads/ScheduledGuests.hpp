// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "InterleavingScheduler.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

// What the scheduler's and the litmus tests share: guests on one shared memory, in stores the scheduler
// observes and parks. Catch2's assertions are not thread-safe, so what an agent runs asserts nothing.
namespace isoline::testing::threads
{

/// The reference engine with the threads proposal.
[[nodiscard]] inline api::Engine threadsEngine()
{
    return api::Engine { api::EngineConfig { .features = FeatureSet::wasm3().with(Feature::Threads),
                                             .engine = api::ExecutionEngine::Reference } };
}

/// The module @p text in the text format, loaded by @p engine.
[[nodiscard]] inline api::Module loadText(api::Engine const& engine, std::string_view text)
{
    auto const bytes = text::compileText(text, text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto loaded = engine.load(*bytes);
    REQUIRE(loaded.has_value());
    return *loaded;
}

/// A shared memory of one page, made by the host for @p engine.
[[nodiscard]] inline api::SharedMemory sharedMemoryOf(api::Engine const& engine)
{
    auto created = api::SharedMemory::create(
        engine, api::MemoryType { .limits = { .min = 1, .max = 1 }, .sharing = binary::Sharing::Shared });
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// Imports binding @p memory as env.mem.
[[nodiscard]] inline api::Imports importsOf(api::SharedMemory const& memory)
{
    auto imports = api::Imports {};
    imports.define("env", "mem", memory);
    return imports;
}

/// The options of a store @p scheduler serializes: its poll observer and its wait environment.
[[nodiscard]] inline api::StoreOptions scheduledBy(InterleavingScheduler& scheduler)
{
    auto options = api::StoreOptions {};
    options.observer = &scheduler;
    options.waitEnvironment = &scheduler;
    return options;
}

/// What a call returned: its i32 results, or the trap it ended with.
using CallOutcome = std::variant<std::vector<uint32_t>, api::TrapCode>;

/// Calls @p instance's export @p name with the i32 @p args. Asserts nothing, so an agent may call it.
/// @return Its i32 results or its trap; nullopt when there is no such export or it failed otherwise.
[[nodiscard]] inline std::optional<CallOutcome> callExport(api::Instance const& instance,
                                                           std::string_view name,
                                                           std::vector<api::Value> const& args = {})
{
    auto const function = instance.function(name);
    if (!function)
        return std::nullopt;
    auto results = std::vector<api::Value>(function->type().results.size());
    if (auto const called = instance.call(*function, args, results); !called)
    {
        auto const* const trap = std::get_if<api::Trap>(&called.error().detail);
        if (trap == nullptr)
            return std::nullopt;
        return CallOutcome { trap->code };
    }
    auto words = std::vector<uint32_t> {};
    for (auto const& result: results)
        words.push_back(std::get<api::I32>(result).bits);
    return CallOutcome { std::move(words) };
}

} // namespace isoline::testing::threads
