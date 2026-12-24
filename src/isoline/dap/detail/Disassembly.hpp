// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/text/ModuleWriter.hpp>

namespace isoline::dap::detail
{

/// An instruction of a listing, or a place of it where there is none.
struct ListedInstruction
{
    /// Where it stands. Before a module's first instruction and behind its last the places go on, one byte
    /// each, so that a client can go on from any row. They end with the module's own addresses, the first or
    /// last of which then stands more than once: no row has an address of another module.
    uint64_t address = 0;
    std::string text {}; ///< It, as the text format writes it; empty where there is none.
    std::optional<debug::CodeLocation> location {}; ///< It in its module; nothing where there is none.
};

/// The instructions of one module as one list, from the first function's to the last one's. What lies between
/// the functions' instructions has no place in it.
class Disassembly
{
  public:
    /// @param number The module's number (CodeAddress::module).
    /// @param code Its code, which must outlive it.
    /// @param mostBytes The most text of one instruction: for a longer one the row says that it is too long.
    Disassembly(uint32_t number, debug::CodeMap const& code, std::size_t mostBytes);

    /// Lists instructions.
    /// @param offset The module offset to count from. One within an instruction is that instruction's, one
    /// between two
    ///               the next one's.
    /// @param skipped How many instructions to go on from there, or back, before the first listed.
    /// @param count How many to list.
    /// @return Exactly as many.
    [[nodiscard]] std::vector<ListedInstruction> list(uint32_t offset,
                                                      int64_t skipped,
                                                      std::size_t count) const;

  private:
    /// The place in the list of the instruction at an offset, or of the byte before or behind all of them.
    [[nodiscard]] int64_t placeAt(uint32_t offset) const;

    [[nodiscard]] ListedInstruction at(int64_t place) const;

    uint64_t _base; ///< The address of the module's offset 0.
    debug::CodeMap const* _code;
    uint32_t _imported; ///< How many functions the module imports.
    std::vector<int64_t>
        _firsts; ///< The place of each function's first instruction, and behind them the end.
    text::InstructionPrinter _printer;
};

} // namespace isoline::dap::detail
