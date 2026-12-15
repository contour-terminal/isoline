// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/translation/TailCalls.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstdint>
#include <utility>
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

std::vector<machine::ReturnContext> returnContextsOf(validate::ValidatedModule const& module)
{
    auto const& decoded = module.module();
    auto const imports = decoded.importedCount(binary::ExternKind::Func);
    auto contexts = std::vector<machine::ReturnContext>(decoded.code.size(), machine::ReturnContext::Own);
    // The direct tail calls between the module's functions, as (callee, caller) pairs, and the functions
    // whose own tail call may leave another instance's context.
    auto calls = std::vector<std::pair<uint32_t, uint32_t>> {};
    auto pending = std::vector<uint32_t> {};
    for (auto const [index, body]: core::views::enumerate(decoded.code))
    {
        auto const caller = static_cast<uint32_t>(index);
        for (auto const& instruction: body.body)
        {
            auto const row = callFormOf(instruction.opcode);
            if (!row || row->ending != CallEnding::Tail)
                continue;
            auto const leaves = row->reload == ReloadCause::Always
                                || (row->reload == ReloadCause::ImportedCallee && instruction.a < imports);
            if (leaves && contexts[caller] == machine::ReturnContext::Own)
            {
                contexts[caller] = machine::ReturnContext::MayBeForeign;
                pending.push_back(caller);
            }
            else if (!leaves && row->callee == CalleeKind::Function && instruction.a >= imports)
                calls.emplace_back(instruction.a - imports, caller);
        }
    }
    // Back along the tail calls, once per function: whoever tail-calls one that may leave another context may
    // too. Linear in the calls: each function is pushed once, and its callers found by binary search.
    std::ranges::sort(calls);
    while (!pending.empty())
    {
        auto const callee = pending.back();
        pending.pop_back();
        auto const [first, last] =
            std::ranges::equal_range(calls, callee, {}, &std::pair<uint32_t, uint32_t>::first);
        for (auto const& call: std::ranges::subrange(first, last))
            if (contexts[call.second] == machine::ReturnContext::Own)
            {
                contexts[call.second] = machine::ReturnContext::MayBeForeign;
                pending.push_back(call.second);
            }
    }
    return contexts;
}

} // namespace isoline::compiler::translation
