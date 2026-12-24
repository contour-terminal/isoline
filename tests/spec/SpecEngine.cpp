// SPDX-License-Identifier: Apache-2.0
#include "SpecEngine.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

#include "SpecFeatures.hpp"
#include <isoline/api/EngineUse.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/DebugCode.hpp>

namespace isoline::spectest
{

std::expected<FeatureSet, std::string> featuresNamed(std::string_view value)
{
    auto const setName = value.substr(0, value.find(','));
    auto features = featureSetNamed(setName);
    if (!features)
        return std::unexpected { std::format("no feature set is named '{}'", setName) };
    for (auto const part: std::views::split(value, ',') | std::views::drop(1))
    {
        auto const text = std::string_view { part.begin(), part.end() };
        auto const row =
            std::ranges::find(FeatureTable, text.substr(text.starts_with('-') ? 1 : 0), &FeatureRow::name);
        if (!text.starts_with('-') || row == FeatureTable.end())
            return std::unexpected { std::format("'{}' switches off no feature", text) };
        features = features->without(row->feature);
    }
    if (!features->checkPrerequisites())
        return std::unexpected { std::format("'{}' switches off a feature another needs", value) };
    return *features;
}

namespace
{
    /// An execution mode, as a command line names it.
    struct ModeName
    {
        runtime::ExecutionMode mode; ///< The mode.
        std::string_view name;       ///< Its name.
    };

    constexpr auto ModeNames = std::to_array<ModeName>({
        { .mode = runtime::ExecutionMode::Production, .name = "production" },
        { .mode = runtime::ExecutionMode::Deterministic, .name = "deterministic" },
    });

    /// Whether the interpreter runs debug code, as a command line names it.
    struct DebugCodeName
    {
        runtime::DebugCode debugCode; ///< Whether it does.
        std::string_view name;        ///< Its name.
    };

    constexpr auto DebugCodeNames = std::to_array<DebugCodeName>({
        { .debugCode = runtime::DebugCode::Omitted, .name = "omitted" },
        { .debugCode = runtime::DebugCode::Emitted, .name = "emitted" },
    });
} // namespace

std::optional<runtime::ExecutionMode> modeNamed(std::string_view name) noexcept
{
    auto const found = std::ranges::find(ModeNames, name, &ModeName::name);
    return found == ModeNames.end() ? std::nullopt : std::optional { found->mode };
}

CollectorName const* collectorNamed(std::string_view name) noexcept
{
    auto const found = std::ranges::find(CollectorNames, name, &CollectorName::name);
    return found == CollectorNames.end() ? nullptr : &*found;
}

BoundsName const* boundsNamed(std::string_view name) noexcept
{
    auto const found = std::ranges::find(BoundsNames, name, &BoundsName::name);
    return found == BoundsNames.end() ? nullptr : &*found;
}

namespace
{
    /// What a command line's options named so far: each nothing until named, which it may be once.
    struct NamedOptions
    {
        std::optional<FeatureSet> features;
        api::engines::EngineRow const* row = nullptr;
        std::optional<interpreter::Dispatch> dispatch;
        std::optional<runtime::ExecutionMode> mode;
        std::optional<runtime::DebugCode> debugCode;
        BoundsName const* bounds = nullptr;
        CollectorName const* collector = nullptr;
    };

    /// Reads option @p name of value @p value into @p named.
    /// @return Nothing, or why it names nothing: an unknown or repeated option, or a value no table names.
    [[nodiscard]] std::expected<void, std::string> readOption(NamedOptions& named,
                                                              std::string_view name,
                                                              std::string_view value)
    {
        auto const repeated = std::format("{} is given twice", name);
        if (name == "--features")
        {
            if (named.features)
                return std::unexpected { repeated };
            auto features = featuresNamed(value);
            if (!features)
                return std::unexpected { features.error() };
            named.features = *features;
        }
        else if (name == "--engine")
        {
            if (named.row != nullptr)
                return std::unexpected { repeated };
            named.row = api::engines::rowNamed(value);
            if (named.row == nullptr)
                return std::unexpected { std::format("no engine is named '{}'", value) };
        }
        else if (name == "--dispatch")
        {
            if (named.dispatch)
                return std::unexpected { repeated };
            named.dispatch = interpreter::dispatchNamed(value);
            if (!named.dispatch)
                return std::unexpected { std::format("no dispatch is named '{}'", value) };
            if (!interpreter::isAvailable(*named.dispatch))
                return std::unexpected { std::format("this build did not compile the {} dispatch", value) };
        }
        else if (name == "--mode")
        {
            if (named.mode)
                return std::unexpected { repeated };
            named.mode = modeNamed(value);
            if (!named.mode)
                return std::unexpected { std::format("no execution mode is named '{}'", value) };
        }
        else if (name == "--debug-code")
        {
            if (named.debugCode)
                return std::unexpected { repeated };
            auto const found = std::ranges::find(DebugCodeNames, value, &DebugCodeName::name);
            if (found == DebugCodeNames.end())
                return std::unexpected { std::format("--debug-code is omitted or emitted, not '{}'", value) };
            named.debugCode = found->debugCode;
        }
        else if (name == "--bounds")
        {
            if (named.bounds != nullptr)
                return std::unexpected { repeated };
            named.bounds = boundsNamed(value);
            if (named.bounds == nullptr)
                return std::unexpected { std::format("no bounds mode is named '{}'", value) };
        }
        else if (name == "--collector")
        {
            if (named.collector != nullptr)
                return std::unexpected { repeated };
            named.collector = collectorNamed(value);
            if (named.collector == nullptr)
                return std::unexpected { std::format("no collector is named '{}'", value) };
        }
        else
            return std::unexpected { std::format("unknown option '{}'", name) };
        return {};
    }
} // namespace

std::expected<RunOptions, std::string> parseOptions(std::span<char const* const> arguments)
{
    if (arguments.size() % 2 != 0)
        return std::unexpected { std::string { "every option takes one value" } };
    auto named = NamedOptions {};
    for (auto const pair: std::views::iota(std::size_t { 0 }, arguments.size() / 2))
    {
        if (auto const read = readOption(named, arguments[2 * pair], arguments[(2 * pair) + 1]); !read)
            return std::unexpected { read.error() };
    }
    if (!named.features)
        return std::unexpected { std::string { "--features is required" } };
    auto const* const row =
        named.row != nullptr ? named.row : api::engines::rowOf(runtime::ExecutionEngine::Reference);
    if (api::engines::engineUseOf(row->engine).dispatch == api::engines::DispatchUse::None && named.dispatch)
        return std::unexpected { std::string { "--dispatch names the interpreter's dispatch" } };
    auto const debugCode = named.debugCode.value_or(runtime::DebugCode::Omitted);
    if (!api::engines::admitsDebugCode(row->engine, debugCode))
        return std::unexpected { std::string { "--debug-code names the interpreter's debug code" } };
    auto const guardPages = named.bounds != nullptr ? named.bounds->guardPages : std::nullopt;
    if (api::engines::engineUseOf(row->engine).compile != api::engines::CompileUse::Compiled && guardPages)
        return std::unexpected { std::string {
            "--bounds names guard pages, which only the compiled engine uses" } };
    return RunOptions { .features = *named.features,
                        .engine = SpecEngine {
                            .row = row,
                            .dispatch = named.dispatch.value_or(interpreter::bestDispatch()),
                            .mode = named.mode.value_or(runtime::ExecutionMode::Production),
                            .debugCode = debugCode,
                            .guardPages = guardPages,
                            .collector = named.collector != nullptr ? named.collector->factory
                                                                    : CollectorNames.front().factory } };
}

} // namespace isoline::spectest
