// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/translation/TailCalls.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler::translation
{

machine::ContextReload contextReloadOf(validate::ValidatedModule const& module)
{
    auto const& decoded = module.module();
    auto const imports = decoded.importedCount(binary::ExternKind::Func);
    auto const reloads = [imports](binary::Instruction const& instruction) {
        if (std::ranges::contains(ContextSlotReaders, instruction.opcode))
            return true;
        auto const row = callFormOf(instruction.opcode);
        if (!row)
            return false;
        switch (row->reload)
        {
            case ReloadCause::Never: return false;
            case ReloadCause::ImportedCallee: return instruction.a < imports;
            case ReloadCause::Always: break;
        }
        return true; // ReloadCause::Always; -Wswitch holds a new cause to a case of its own
    };
    auto const any = std::ranges::any_of(
        decoded.code, [&](binary::Function const& body) { return std::ranges::any_of(body.body, reloads); });
    return any ? machine::ContextReload::AfterEveryCall : machine::ContextReload::None;
}

std::vector<machine::ContextOnReturn> contextOnReturnOf(validate::ValidatedModule const& module)
{
    using machine::ContextOnReturn;
    auto const& decoded = module.module();
    auto const imports = decoded.importedCount(binary::ExternKind::Func);
    auto result = std::vector<ContextOnReturn>(decoded.code.size(), ContextOnReturn::Kept);
    // The direct tail-call edges, callee to caller, for the propagation below.
    struct Edge
    {
        uint32_t callee; ///< The tail-called function's code index.
        uint32_t caller; ///< The calling function's code index.
    };
    auto edges = std::vector<Edge> {};
    for (auto const [codeIndex, body]: core::views::enumerate(decoded.code))
        for (auto const& instruction: body.body)
        {
            auto const row = callFormOf(instruction.opcode);
            if (!row || row->ending != CallEnding::Tail)
                continue;
            auto const leaves = [&] {
                switch (row->reload)
                {
                    case ReloadCause::Never: return false;
                    case ReloadCause::ImportedCallee: return instruction.a < imports;
                    case ReloadCause::Always: break;
                }
                return true; // ReloadCause::Always; -Wswitch holds a new cause to a case of its own
            }();
            if (leaves)
                result[codeIndex] = ContextOnReturn::MayDiffer;
            else if (row->callee == CalleeKind::Function)
                edges.push_back(Edge { .callee = static_cast<uint32_t>(instruction.a - imports),
                                       .caller = static_cast<uint32_t>(codeIndex) });
        }
    // A caller of a MayDiffer function by return_call may differ too: a worklist over the edges by callee.
    std::ranges::sort(edges, {}, &Edge::callee);
    auto pending = std::vector<uint32_t> {};
    for (auto const [codeIndex, onReturn]: core::views::enumerate(result))
        if (onReturn == ContextOnReturn::MayDiffer)
            pending.push_back(static_cast<uint32_t>(codeIndex));
    while (!pending.empty())
    {
        auto const callee = pending.back();
        pending.pop_back();
        for (auto const& edge: std::ranges::equal_range(edges, callee, {}, &Edge::callee))
        {
            if (result[edge.caller] == ContextOnReturn::MayDiffer)
                continue;
            result[edge.caller] = ContextOnReturn::MayDiffer;
            pending.push_back(edge.caller);
        }
    }
    return result;
}

} // namespace isoline::compiler::translation
