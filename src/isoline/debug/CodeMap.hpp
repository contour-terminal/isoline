// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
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

    /// The instruction whose bytes hold a byte, which need not be its first: locationOf() gives that.
    /// @param where The function and the byte's module offset.
    /// @return The instruction, counted as locationOf() counts; NoSuchFunction or ImportedFunction, or
    ///         NoSuchInstruction for a byte that is in none of the function's instructions: among its
    ///         declared locals, or anywhere outside its body (bodyOf()).
    [[nodiscard]] std::expected<uint32_t, BreakpointError> instructionAt(
        CodeLocation const& where) const noexcept;

    /// The name the module's name section gives a function, as it is written there: valid UTF-8, of any
    /// length, control characters included.
    ///
    /// The first call for any copy of this map decodes the names; any thread may make it.
    /// @param function The function's index, the imported functions first.
    /// @return The name, valid while any copy of this map lives; nothing for a function without one or with
    ///         the empty one, for a module whose name section is missing or damaged
    ///         (binary::functionNamesOf()), and for no function.
    [[nodiscard]] std::optional<std::string_view> functionName(uint32_t function) const;

    /// The decoded module, for one who reads more of it than this map does.
    /// @return The module, valid while any copy of this map lives.
    [[nodiscard]] binary::Module const& module() const noexcept;

    /// The function whose body holds a byte. A body begins with the function's declared locals, as DWARF
    /// counts it (DW_AT_low_pc), so not every byte of it belongs to an instruction. The size written before a
    /// body is in none; of one written in more bytes than it needs, the bytes too many count as the body's.
    /// @param offset The byte's module offset.
    /// @return The function's index, the imported functions first; nothing for a byte in no body.
    [[nodiscard]] std::optional<uint32_t> functionAt(uint32_t offset) const noexcept;

    /// The bytes of a function's body, those that functionAt() gives the function for.
    /// @param function The function's index, the imported functions first.
    /// @return Their module offsets; NoSuchFunction or ImportedFunction.
    [[nodiscard]] std::expected<OffsetRange, BreakpointError> bodyOf(uint32_t function) const noexcept;

    /// A function's decoded code, for one who asks which ways lead through it.
    /// @param function The function's index, the imported functions first.
    /// @return Its code, with Function::instructionOffsets, valid while any copy of this map lives;
    ///         NoSuchFunction or ImportedFunction.
    [[nodiscard]] std::expected<std::reference_wrapper<binary::Function const>, BreakpointError> codeOf(
        uint32_t function) const noexcept;

    /// Where the code section's contents begin, which the code offsets of DWARF count from.
    /// @return The module offset; 0 for a module without a code section.
    [[nodiscard]] uint32_t codeSectionOffset() const noexcept;

    /// The module's custom sections, its debug information among them.
    /// @return The sections, in module order, valid while any copy of this map lives.
    [[nodiscard]] std::span<api::CustomSection const> customSections() const noexcept;

  private:
    /// The function names, decoded when first asked for, which every copy of the map shares.
    struct FunctionNames;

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

    /// The bytes of a body, as bodyOf() gives them, by the function's index in the code section, which has
    /// it.
    [[nodiscard]] OffsetRange bodyAt(uint32_t codeIndex) const noexcept;

    std::shared_ptr<binary::Module const> _module;    ///< The module, its instruction offsets recorded.
    std::shared_ptr<runtime::ModuleCode const> _code; ///< Its debug code, whose stops ordinalOf() checks.
    std::vector<uint32_t> _firstOrdinals;             ///< binary::firstInstructionOrdinals() of the module.
    std::shared_ptr<FunctionNames> _functionNames;    ///< Its names, once asked for.
    uint32_t _importedFunctions;                      ///< How many functions precede the defined ones.
};

} // namespace isoline::debug
