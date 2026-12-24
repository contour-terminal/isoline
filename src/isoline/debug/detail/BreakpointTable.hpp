// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/detail/Stepper.hpp>
#include <isoline/runtime/DebugHook.hpp>

namespace isoline::binary
{
struct Module;
} // namespace isoline::binary

namespace isoline::runtime
{
class ModuleCode;
struct ModuleInstance;
} // namespace isoline::runtime

namespace isoline::debug::detail
{

/// The breakpoints of a debugger, and the modules and instances it knows, by which it turns an engine's
/// positions into its client's locations.
///
/// Each module has one bit per instruction ordinal, set while a breakpoint is there, and always at a throw
/// where throws stop, which the debug stops of every instance of it read. So a stop's cost does not depend on
/// the number of breakpoints, and nothing is patched into code that stores share.
class BreakpointTable
{
  public:
    /// A table without breakpoints.
    /// @param attention What every instance's stops read beside the bits (runtime::InstanceDebugState); must
    ///                  outlive the table.
    /// @param throws Whether every throw and throw_ref stops too, whatever breakpoints are there.
    BreakpointTable(std::atomic<uint32_t> const& attention, StopOnThrow throws) noexcept:
        _attention { &attention }, _throws { throws }
    {
    }

    /// Enters @p module, unless it is, so that its instances can be (addInstance()). It stays until
    /// forgetInstances(), or until its last breakpoint is cleared while it has no instance.
    /// @param module The module.
    /// @return Nothing; NoDebugCode where its engine makes no debug code.
    [[nodiscard]] std::expected<void, BreakpointError> addModule(api::Module const& module);

    /// Sets a breakpoint, beside any other already there.
    /// @param module The module.
    /// @param where The instruction to stop before.
    /// @return The breakpoint; or why it was refused (CodeMap::of(), CodeMap::ordinalOf()), which leaves a
    ///         module entered for it alone forgotten.
    [[nodiscard]] std::expected<BreakpointId, BreakpointError> set(api::Module const& module,
                                                                   CodeLocation const& where);

    /// Clears a breakpoint: its instruction stops no longer, unless another is there or it throws and throws
    /// stop. A module is forgotten with its last breakpoint where it has no instance.
    /// @param breakpoint The breakpoint.
    /// @return Nothing; NoSuchBreakpoint where it is not set.
    [[nodiscard]] std::expected<void, BreakpointError> clear(BreakpointId breakpoint) noexcept;

    /// Enters an instance of a module the table has (checked).
    /// @param instance The instance.
    /// @param address Its address.
    /// @return What its stops read, valid until forgetInstances().
    [[nodiscard]] runtime::InstanceDebugState const* addInstance(runtime::ModuleInstance const& instance,
                                                                 uint32_t address);

    /// Forgets every instance, whose store is gone, and every module without a breakpoint.
    void forgetInstances() noexcept;

    /// The module of an instance.
    /// @param instance The instance's address.
    /// @return Its module, valid until forgetInstances(); null where the table has no such instance.
    [[nodiscard]] api::Module const* moduleOf(uint32_t instance) const noexcept;

    /// The location of a position in an instance the table has (checked).
    /// @param position The position.
    /// @return Its location.
    [[nodiscard]] CodeLocation locationOf(runtime::DebugPosition const& position) const;

    /// The body of the function of a position in an instance the table has (checked).
    /// @param position The position.
    /// @return Its bytes.
    [[nodiscard]] OffsetRange bodyAt(runtime::DebugPosition const& position) const;

    /// Whether the instruction at a position in an instance the table has (checked) replaces its frame.
    /// @param position The position.
    /// @return TailCall for a tail call.
    [[nodiscard]] FrameEnd frameEndAt(runtime::DebugPosition const& position) const;

    /// Whether an instruction of an instance the table has (checked) stops by itself: a breakpoint is there,
    /// or it throws and throws stop.
    /// @param position The instruction.
    /// @return Whether it does.
    [[nodiscard]] bool isSetAt(runtime::DebugPosition const& position) const;

    /// Whether the instruction at a position in an instance the table has (checked) is one a thread waits in
    /// itself, and not in a host function it calls: memory.atomic.wait32 or wait64.
    /// @param position The position.
    /// @return Whether it is.
    [[nodiscard]] bool waitsAt(runtime::DebugPosition const& position) const;

    /// Which instruction that throws stops at a position in an instance the table has (checked).
    /// @param position The position.
    /// @return It; nothing at any other instruction, and nowhere where throws do not stop.
    [[nodiscard]] std::optional<ThrowInstruction> throwAt(runtime::DebugPosition const& position) const;

    /// The breakpoint set last, whether it still is or not.
    /// @return It; BreakpointId {} before the first.
    [[nodiscard]] BreakpointId newest() const noexcept { return { .value = _lastBreakpoint }; }

    /// The next of the breakpoints at an instruction of an instance the table has (checked), in the order
    /// they were set.
    /// @param position A position at the instruction.
    /// @param after The one before it; BreakpointId {} for the first there.
    /// @param newest The last to consider.
    /// @return The breakpoint; none where none follows.
    [[nodiscard]] std::optional<BreakpointId> nextAt(runtime::DebugPosition const& position,
                                                     BreakpointId after,
                                                     BreakpointId newest) const;

  private:
    /// A module, and what the stops of its instances read.
    struct ModuleRow
    {
        api::Module module; ///< Keeps its code alive.
        CodeMap map;
        std::vector<uint64_t> bits;           ///< One bit per instruction ordinal. Its storage never moves.
        runtime::InstanceDebugState state {}; ///< Into bits.
        /// The breakpoints by ordinal, in the order they were set, which is their numbers'.
        std::map<uint32_t, std::vector<BreakpointId>> breakpoints {};

        uint32_t instances = 0; ///< How many the store has.
    };

    /// Where a breakpoint is.
    struct Place
    {
        ModuleRow* row = nullptr; ///< Its module's.
        uint32_t ordinal = 0;     ///< Its instruction's.
    };

    /// The row of @p module, entered where it is not there; NoDebugCode as addModule().
    [[nodiscard]] std::expected<ModuleRow*, BreakpointError> rowOf(api::Module const& module);

    /// The row of the module of the instance at @p address, which the table has (checked).
    [[nodiscard]] ModuleRow const& rowOfInstance(uint32_t address) const;

    /// The instruction at @p position, in the module of @p row.
    [[nodiscard]] static binary::Instruction const& instructionAt(ModuleRow const& row,
                                                                  runtime::DebugPosition const& position);

    /// The ordinal of the instruction at @p position, in the module of @p row.
    [[nodiscard]] static uint32_t ordinalAt(ModuleRow const& row, runtime::DebugPosition const& position);

    /// Sets the bit of every throw and throw_ref of the module of @p row.
    static void setThrowBits(ModuleRow& row);

    /// Whether the instruction @p ordinal of the module of @p row throws, and so has a bit without a
    /// breakpoint: none does where throws do not stop.
    [[nodiscard]] bool isThrowStop(ModuleRow const& row, uint32_t ordinal) const noexcept;

    /// Forgets the module of @p row where it has neither a breakpoint nor an instance.
    void forgetUnused(ModuleRow const& row) noexcept;

    std::atomic<uint32_t> const* _attention;
    StopOnThrow _throws;
    /// By the module's code, which every copy of a module shares. A map, whose rows stay where they are.
    std::map<runtime::ModuleCode const*, ModuleRow> _modules;
    std::map<uint32_t, ModuleRow*> _instances; ///< The store's instances' modules, by address.
    std::map<uint32_t, Place> _places;         ///< The breakpoints, by number.
    uint32_t _lastBreakpoint = 0;              ///< The number given last.
};

} // namespace isoline::debug::detail
