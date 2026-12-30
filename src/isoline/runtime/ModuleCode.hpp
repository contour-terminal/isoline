// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>

#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>

namespace isoline::runtime
{

/// The code an engine made of a validated module, for its executor (runtime::ICodeExecutor) to run.
///
/// Made once per module and shared by every instance of it (ModuleInstance::code), in any store, so it
/// is immutable. Each engine derives its own; an executor runs only code of its own engine, which
/// instantiate() checks.
///
/// The engine is a value of the code, not a virtual: every entry into the guest checks it (the executor's
/// own code only), and a virtual call there is an indirect call of every entry and every call through the
/// store.
class ModuleCode
{
  public:
    /// @param engine The engine whose code it is.
    explicit ModuleCode(ExecutionEngine engine) noexcept: _engine { engine } {}

    virtual ~ModuleCode() = default;

    /// The engine whose code this is.
    /// @return The engine.
    [[nodiscard]] ExecutionEngine engine() const noexcept { return _engine; }

    /// The instructions the code can stop before, for a debugger: one bit per instruction ordinal of the
    /// module (binary::firstInstructionOrdinals()), the lowest bit of a word first.
    /// @return The bits; empty where the code has no debug stop (DebugCode::Omitted).
    [[nodiscard]] virtual std::span<uint64_t const> debugStops() const noexcept { return {}; }

    /// The function imports whose calls the code makes as context slot accesses itself: it is right only
    /// where each is bound to that access, which instantiate() checks (LinkErrorCode::ContextSlotMismatch).
    /// @return The imports, ascending by function; empty where the code calls every import.
    [[nodiscard]] virtual std::span<ContextSlotImport const> contextSlots() const noexcept { return {}; }

  private:
    ExecutionEngine _engine; ///< The engine whose code this is.
};

} // namespace isoline::runtime
