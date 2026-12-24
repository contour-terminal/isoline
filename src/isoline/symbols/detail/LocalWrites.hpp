// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/dwarf/Ranges.hpp>

namespace isoline::symbols::detail
{

/// Where a function writes its locals, to tell whether one still holds the value that the debug information
/// says it does.
///
/// An optimiser gives one local to several values, one after the other. LLVM does so when the places of the
/// variables are settled already, and leaves them as they are: a variable is said to be in a local that has
/// the next value by then. A debugger that believes it shows a wrong value.
///
/// Addresses are those of DWARF, which count from the start of the code section's contents.
class LocalWrites
{
  public:
    /// Finds them.
    /// @param function The function, with its instructions' places.
    /// @param codeSectionOffset Where the code section's contents begin in the module.
    /// @return Them.
    [[nodiscard]] static LocalWrites of(binary::Function const& function, uint32_t codeSectionOffset);

    /// Whether a local may have another value than it had where a range of code begins.
    ///
    /// It may where a write lies between that place and the one asked for, whichever way the program took;
    /// and where one lies in the range and in a loop that began within it, around the place asked for: it ran
    /// in the turn before. A write of a local's own value to it is none.
    /// @param local The local.
    /// @param range The code for which the debug information says that the value is there.
    /// @param pc Where the function stands, in the range: the instruction there has not run.
    /// @return true if it may.
    [[nodiscard]] bool isOverwritten(uint32_t local, dwarf::AddressRange const& range, uint64_t pc) const;

    /// How much memory it takes.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept;

  private:
    /// An instruction that writes a local.
    struct Write
    {
        uint32_t local = 0;
        uint64_t address = 0;

        [[nodiscard]] auto operator<=>(Write const&) const noexcept = default;
    };

    LocalWrites() = default;

    std::vector<Write> _writes; ///< By their locals, then by their places.
    std::vector<dwarf::AddressRange>
        _loops; ///< What a branch back can run again: from behind each `loop` on.
};

} // namespace isoline::symbols::detail
