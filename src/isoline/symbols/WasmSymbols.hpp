// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols
{

/// The source behind a module that has none: the machine itself, as far as the module describes it.
///
/// It is for a module without debug information, and beside DwarfSymbols for one that has it, where optimised
/// code has lost a variable. It has no files and no lines, so every step is of one instruction. A step in
/// that comes from a module with a source goes on through its functions, up to what they call.
///
/// **Functions** have the names of the module's name section, as they can be shown: valid UTF-8 without
/// control characters. One without a name there, or with one of more than 16 KiB, is called by its number,
/// `function12`, the imported functions counted first.
///
/// **Variables** are what a frame has on the machine, in three scopes: `Locals`, the parameters first,
/// `Operands`, the bottom of the stack first, and `Globals`, the imported ones first. They are called by
/// their numbers, `local0`, `operand0`, `global0`. Their values come through IGuest::wasmValues(): of an
/// IGuest that has only the default of it, each is shown as not available. Where the operands cannot be read,
/// as those of an instruction that trapped, there are none, and the page ends with WalkEnd::NotReadable.
///
/// - A whole number is shown with a sign, as the machine does not say whether it has one, and is written with
///   or without one, or as `0x…`. A vector is one number of 128 bits, `0x…`, whose lowest digits are the
///   first lane.
/// - A NaN has its bits behind it, `nan 0x7fc00001`, as they may carry a program's own data. It is also
///   written so; `nan` alone is one without data.
/// - As a number to compute with (Value::number()), a whole one has a sign, as its text has. A vector and a
///   reference are none.
/// - A reference is shown by its kind, `function` or `struct`, or as `null`. What it refers to is not opened,
///   and it cannot be written; nor can an operand, or a constant global.
///
/// The values of a page are read together, as variables() is asked for it, and one is read again when it is
/// written through itself. What is changed by another way shows in the next page, as Value says.
///
/// Another source's LogicalFrame is not one of this: a client that shows both asks this one for the stack,
/// too, and takes the frame of the same LogicalFrame::physicalFrame.
///
/// **Threads.** One at a time, as every source.
class WasmSymbols final: public ISymbolSource
{
  public:
    /// @param map The module's code.
    explicit WasmSymbols(debug::CodeMap map);

    WasmSymbols(WasmSymbols const&) = delete;
    WasmSymbols& operator=(WasmSymbols const&) = delete;
    WasmSymbols(WasmSymbols&&) = delete;
    WasmSymbols& operator=(WasmSymbols&&) = delete;
    ~WasmSymbols() override;

    /// @return None.
    [[nodiscard]] std::vector<std::string> files() override { return {}; }

    /// @return NoDebugInformation for each line.
    [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view path, std::span<uint32_t const> lines) override;

    /// The first instruction of each function of a name. There is no telling which of a function's
    /// instructions set its variables up, so the place is before them.
    /// @param name A name as it is shown, or one taken apart as C++ writes it, without what the function is
    /// in or
    ///             its parameters.
    /// @return A place without a position in each; NoSuchFunction.
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
        std::string_view name) override;

    /// @return NoDebugInformation.
    [[nodiscard]] std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(
        std::string_view path, uint32_t firstLine, uint32_t lastLine) override;

    /// @return Nothing.
    [[nodiscard]] std::optional<SourcePosition> positionOf(debug::CodeLocation const& where) override;

    [[nodiscard]] std::vector<LogicalFrame> stack(IStack& physical) override;

    /// @return Nothing.
    [[nodiscard]] std::optional<debug::OffsetRange> prologueAt(debug::CodeLocation const& where) override;

    /// @return A step of one instruction, or out.
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& frame,
                                    debug::CodeLocation const& where,
                                    debug::ResumeKind kind) override;

    [[nodiscard]] std::optional<StepPlan> finishStep(debug::CodeLocation const& where,
                                                     debug::ResumeKind kind) override;

    /// @return The three, without locals or globals where there are none. That a frame has no operands is
    /// seen
    ///         only when they are asked for.
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& frame) override;

    [[nodiscard]] Children variables(LogicalFrame const& frame,
                                     Scope const& scope,
                                     IGuest& guest,
                                     uint64_t first,
                                     uint32_t count) override;

    /// A value by its number, `local12`, however many there are before it.
    /// @return It; Uncertain only for an operand of a frame whose operands cannot be read.
    [[nodiscard]] Lookup lookup(LogicalFrame const& frame, std::string_view name, IGuest& guest) override;

    /// @return 64 for a module whose first memory has addresses of 64 bits.
    [[nodiscard]] uint32_t addressBits() const noexcept override { return _addressBits; }

  private:
    /// The name of a function as it is shown.
    [[nodiscard]] std::string nameOf(uint32_t function) const;

    /// How many locals a function has, its parameters included; 0 for one that the module does not define.
    [[nodiscard]] uint32_t localCount(uint32_t function) const;

    /// The type of a local or a global, as the text format writes it; empty for an operand and where there is
    /// none.
    [[nodiscard]] std::string typeOf(WasmSpace space, uint32_t function, uint32_t index) const;

    debug::CodeMap _map;
    std::vector<binary::GlobalType> _globals; ///< The types of the globals, the imported ones first.
    uint32_t _addressBits = 32;               ///< The bits of an address of the first memory.
};

} // namespace isoline::symbols
