// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>

namespace isoline::api
{
class Module;
} // namespace isoline::api

namespace isoline::runtime
{
class ModuleCode;
} // namespace isoline::runtime

namespace isoline::debug
{

namespace detail
{
    class BreakpointTable;
} // namespace detail

/// Where the instructions of one module lie: between the locations a debugger's client names and the
/// instruction ordinals its engine stops at (binary::firstInstructionOrdinals()).
///
/// It keeps the module's code alive, and is immutable, so any thread may read it.
class CodeMap
{
  public:
    /// The map of @p module.
    /// @param module The module.
    /// @return Its map; NoDebugCode where its engine makes no debug code.
    [[nodiscard]] static std::expected<CodeMap, BreakpointError> of(api::Module const& module);

    /// The ordinal of the instruction at @p where, which debug code can stop before.
    /// @param where The location.
    /// @return The ordinal; NoSuchFunction, ImportedFunction, or NotAStop with the function's next stop.
    [[nodiscard]] std::expected<uint32_t, BreakpointError> ordinalOf(CodeLocation const& where) const;

    /// How many instructions a function has, dead ones and the end that closes its body included.
    /// @param function The function's index, the imported functions first.
    /// @return Their count, at least 1; NoSuchFunction or ImportedFunction.
    [[nodiscard]] std::expected<uint32_t, BreakpointError> instructionCount(uint32_t function) const noexcept;

    /// The location of an instruction, a dead one included.
    /// @param function The function's index, the imported functions first.
    /// @param instruction The instruction, counted from 0 in the order of the function's body.
    /// @return Its location; NoSuchFunction, ImportedFunction, or NoSuchInstruction from instructionCount()
    ///         on.
    [[nodiscard]] std::expected<CodeLocation, BreakpointError> locationOf(
        uint32_t function, uint32_t instruction) const noexcept;

    /// Where the code section's contents begin, which the code offsets of DWARF count from.
    /// @return The module offset; 0 for a module without a code section.
    [[nodiscard]] uint32_t codeSectionOffset() const noexcept;

    /// The module's custom sections, its debug information among them.
    /// @return The sections, in module order, valid while any copy of this map lives.
    [[nodiscard]] std::span<api::CustomSection const> customSections() const noexcept;

  private:
    /// Turns an engine's positions into ordinals, and looks at the instructions there.
    friend class detail::BreakpointTable;

    /// Maps @p module, whose engine made @p code of it with debug stops.
    CodeMap(std::shared_ptr<binary::Module const> module, std::shared_ptr<runtime::ModuleCode const> code);

    /// Which of the functions the module defines @p function is.
    /// @return Its index in the code section; NoSuchFunction or ImportedFunction.
    [[nodiscard]] std::expected<uint32_t, BreakpointError> codeIndexOf(uint32_t function) const noexcept;

    /// The location of an instruction, as an engine names it.
    ///
    /// Precondition (checked): the module defines the function, and its body has the instruction.
    /// @param codeIndex The function, by its index in the code section.
    /// @param instruction The instruction, by its index in Function::body.
    /// @return Its location.
    [[nodiscard]] CodeLocation locationAt(uint32_t codeIndex, uint32_t instruction) const noexcept;

    std::shared_ptr<binary::Module const> _module;    ///< The module, its instruction offsets recorded.
    std::shared_ptr<runtime::ModuleCode const> _code; ///< Its debug code, whose stops ordinalOf() checks.
    std::vector<uint32_t> _firstOrdinals;             ///< binary::firstInstructionOrdinals() of the module.
    uint32_t _importedFunctions;                      ///< How many functions precede the defined ones.
};

} // namespace isoline::debug
