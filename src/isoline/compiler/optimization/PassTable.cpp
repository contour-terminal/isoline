// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/optimization/PassTable.hpp>

#include <cstdint>
#include <expected>
#include <memory_resource>
#include <span>
#include <string_view>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler::optimization
{

namespace
{
    /// Cancelled, in @p context's function.
    [[nodiscard]] std::unexpected<CompileError> cancelled(PassContext const& context) noexcept
    {
        return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled,
                                                .function = context.codeIndex } };
    }

    /// Verifies @p function, naming @p pass in the error when it is ill-formed, and stopping when the compile
    /// is cancelled.
    [[nodiscard]] PassOutcome verified(intermediate::Function const& function,
                                       PassContext const& context,
                                       std::string_view pass)
    {
        auto const checked = intermediate::verify(
            function, context.memoryMinimumBytes, context.memoryPageSizeLog2s, context.interruption);
        if (!checked)
            return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                    .function = context.codeIndex,
                                                    .pass = pass,
                                                    .rule = checked.error().code } };
        if (*checked == intermediate::WalkControl::Stop)
            return cancelled(context);
        return {};
    }
} // namespace

PassOutcome runPasses(intermediate::Function& function, PassContext& context, std::span<PassRow const> passes)
{
    for (auto const& row: passes)
    {
        if (context.interruption.control() == intermediate::WalkControl::Stop)
            return cancelled(context);
        if (auto ran = row.run(function, context); !ran)
            return ran;
        if (context.verification == Verification::AfterEachPass)
            if (auto checked = verified(function, context, row.name); !checked)
                return checked;
    }
    if (context.verification == Verification::AtEnd)
        if (auto checked = verified(function, context, "end"); !checked)
            return checked;
    if (function.compact(context.interruption) == intermediate::WalkControl::Stop)
        return cancelled(context);
    return {};
}

std::pmr::vector<uint64_t> memoryMinimumBytesOf(validate::ValidatedModule const& module,
                                                std::pmr::memory_resource& memory)
{
    auto const& binary = module.module();
    auto minimums = std::pmr::vector<uint64_t> { &memory };
    auto const add = [&](binary::MemoryType const& type) {
        minimums.push_back(intermediate::minimumBytesOf(type.limits.min, type.pageSizeLog2));
    };
    for (auto const& import: binary.imports)
        if (import.kind == binary::ExternKind::Memory)
            add(import.memory);
    for (auto const& type: binary.memories)
        add(type);
    return minimums;
}

std::pmr::vector<uint8_t> memoryPageSizeLog2sOf(validate::ValidatedModule const& module,
                                                std::pmr::memory_resource& memory)
{
    auto const& binary = module.module();
    auto sizes = std::pmr::vector<uint8_t> { &memory };
    for (auto const& import: binary.imports)
        if (import.kind == binary::ExternKind::Memory)
            sizes.push_back(import.memory.pageSizeLog2);
    for (auto const& type: binary.memories)
        sizes.push_back(type.pageSizeLog2);
    return sizes;
}

PassOutcome runPasses(intermediate::Function& function, PassContext& context)
{
    return runPasses(function, context, PassTable);
}

} // namespace isoline::compiler::optimization
