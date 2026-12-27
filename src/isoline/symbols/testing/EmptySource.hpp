// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols::testing
{

/// A source that knows nothing, for tests to give it the one answer they are about.
class EmptySource: public ISymbolSource
{
  public:
    [[nodiscard]] std::vector<std::string> files() override { return {}; }
    [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view /*path*/, std::span<uint32_t const> lines) override
    {
        return { lines.size(), std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFile } } };
    }
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
        std::string_view /*name*/) override
    {
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFunction } };
    }
    [[nodiscard]] std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(
        std::string_view /*path*/, uint32_t /*firstLine*/, uint32_t /*lastLine*/) override
    {
        return {};
    }
    [[nodiscard]] std::optional<SourcePosition> positionOf(debug::CodeLocation const& /*where*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::vector<LogicalFrame> stack(IStack& /*physical*/) override { return {}; }
    [[nodiscard]] std::optional<debug::OffsetRange> prologueAt(debug::CodeLocation const& /*where*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& /*frame*/,
                                    debug::CodeLocation const& /*where*/,
                                    debug::ResumeKind /*kind*/) override
    {
        return {};
    }
    [[nodiscard]] std::optional<StepPlan> finishStep(debug::CodeLocation const& /*where*/,
                                                     debug::ResumeKind /*kind*/,
                                                     SteppedFrame /*frame*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& /*frame*/) override { return {}; }
    [[nodiscard]] Children variables(LogicalFrame const& /*frame*/,
                                     Scope const& /*scope*/,
                                     IGuest& /*guest*/,
                                     uint64_t /*first*/,
                                     uint32_t /*count*/) override
    {
        return {};
    }
};

} // namespace isoline::symbols::testing
