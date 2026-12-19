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
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/interpreter/Dispatch.hpp>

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
} // namespace

std::optional<runtime::ExecutionMode> modeNamed(std::string_view name) noexcept
{
    auto const found = std::ranges::find(ModeNames, name, &ModeName::name);
    return found == ModeNames.end() ? std::nullopt : std::optional { found->mode };
}

BoundsName const* boundsNamed(std::string_view name) noexcept
{
    auto const found = std::ranges::find(BoundsNames, name, &BoundsName::name);
    return found == BoundsNames.end() ? nullptr : &*found;
}

std::expected<RunOptions, std::string> parseOptions(std::span<char const* const> arguments)
{
    auto features = std::optional<FeatureSet> {};
    auto const* row = static_cast<api::engines::EngineRow const*>(nullptr);
    auto dispatch = std::optional<interpreter::Dispatch> {};
    auto mode = std::optional<runtime::ExecutionMode> {};
    auto const* bounds = static_cast<BoundsName const*>(nullptr);
    if (arguments.size() % 2 != 0)
        return std::unexpected { std::string { "every option takes one value" } };
    for (auto const pair: std::views::iota(std::size_t { 0 }, arguments.size() / 2))
    {
        auto const name = std::string_view { arguments[2 * pair] };
        auto const value = std::string_view { arguments[(2 * pair) + 1] };
        auto const repeated = std::format("{} is given twice", name);
        if (name == "--features")
        {
            if (features)
                return std::unexpected { repeated };
            auto named = featuresNamed(value);
            if (!named)
                return std::unexpected { named.error() };
            features = *named;
        }
        else if (name == "--engine")
        {
            if (row != nullptr)
                return std::unexpected { repeated };
            row = api::engines::rowNamed(value);
            if (row == nullptr)
                return std::unexpected { std::format("no engine is named '{}'", value) };
        }
        else if (name == "--dispatch")
        {
            if (dispatch)
                return std::unexpected { repeated };
            dispatch = interpreter::dispatchNamed(value);
            if (!dispatch)
                return std::unexpected { std::format("no dispatch is named '{}'", value) };
            if (!interpreter::isAvailable(*dispatch))
                return std::unexpected { std::format("this build did not compile the {} dispatch", value) };
        }
        else if (name == "--mode")
        {
            if (mode)
                return std::unexpected { repeated };
            mode = modeNamed(value);
            if (!mode)
                return std::unexpected { std::format("no execution mode is named '{}'", value) };
        }
        else if (name == "--bounds")
        {
            if (bounds != nullptr)
                return std::unexpected { repeated };
            bounds = boundsNamed(value);
            if (bounds == nullptr)
                return std::unexpected { std::format("no bounds mode is named '{}'", value) };
        }
        else
            return std::unexpected { std::format("unknown option '{}'", name) };
    }
    if (!features)
        return std::unexpected { std::string { "--features is required" } };
    if (row == nullptr)
        row = api::engines::rowOf(runtime::ExecutionEngine::Reference);
    if (api::engines::engineUseOf(row->engine).dispatch == api::engines::DispatchUse::None && dispatch)
        return std::unexpected { std::string { "--dispatch names the interpreter's dispatch" } };
    auto const guardPages = bounds != nullptr ? bounds->guardPages : std::nullopt;
    if (api::engines::engineUseOf(row->engine).compile != api::engines::CompileUse::Compiled && guardPages)
        return std::unexpected { std::string {
            "--bounds names guard pages, which only the compiled engine uses" } };
    return RunOptions { .features = *features,
                        .engine = SpecEngine { .row = row,
                                               .dispatch = dispatch.value_or(interpreter::bestDispatch()),
                                               .mode = mode.value_or(runtime::ExecutionMode::Production),
                                               .guardPages = guardPages } };
}

} // namespace isoline::spectest
