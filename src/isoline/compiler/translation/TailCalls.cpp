// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/translation/TailCalls.hpp>

#include <algorithm>
#include <cstdint>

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

} // namespace isoline::compiler::translation
