// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/dwarf/Ranges.hpp>

namespace isoline::symbols::detail
{

/// Whether a local still has what the debug information says is in it.
enum class LocalState : uint8_t
{
    Unchanged,
    Overwritten, ///< It may have another value by now.
    Unjudged,    ///< Nobody looked: the function has more writes than the memory budget lets keep.
};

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
    /// @param mostBytes How much memory they may take. Of a function that needs more nothing is kept but
    /// that.
    /// @return Them.
    [[nodiscard]] static LocalWrites of(binary::Function const& function,
                                        uint32_t codeSectionOffset,
                                        uint64_t mostBytes);

    /// How much memory it takes.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept;

  private:
    /// It asks about one place.
    friend class LocalStates;

    /// An instruction that writes a local.
    struct Write
    {
        uint32_t local = 0;   ///< Which one.
        uint32_t address = 0; ///< Where the instruction is.

        [[nodiscard]] auto operator<=>(Write const&) const noexcept = default;
    };

    /// What a branch back can run again: from behind a `loop` up to its end.
    struct Loop
    {
        uint32_t begin = 0; ///< Behind the first byte of the `loop`.
        uint32_t end = 0;   ///< Where its `end` is.
    };

    LocalWrites() = default;

    std::vector<Write> _writes; ///< By their locals, then by their places.
    std::vector<Loop> _loops;   ///< Those that write a local, by their beginnings: one in another behind it.
    bool _isWhole = true;       ///< Whether all are here; else none is.
};

/// What has become of a function's locals where it stands.
class LocalStates
{
  public:
    /// Looks up the loops around the place.
    /// @param writes The function's writes, not null.
    /// @param pc Where the function stands: the instruction there has not run.
    LocalStates(std::shared_ptr<LocalWrites const> writes, uint64_t pc);

    /// Whether a local may have another value than it had where some code begins.
    ///
    /// It may where a write lies between that place and the one the function stands at, whichever way the
    /// program took; and where one lies in the code and in a loop that began within it, around that place: it
    /// ran in the turn before. A write of a local's own value to it is none.
    ///
    /// This takes every write for one of another value. A compiler that assigns a new value to a variable in
    /// the local that it keeps it in, with one place for both, would have it hidden from there on.
    /// @param local The local.
    /// @param code The code for which the debug information says that the value is there; it holds the place.
    /// @return What is known of it.
    [[nodiscard]] LocalState of(uint32_t local, dwarf::AddressRange const& code) const;

  private:
    /// Whether a write of a local lies in the code from one address up to another.
    [[nodiscard]] bool isWrittenIn(uint32_t local, uint64_t begin, uint64_t end) const;

    std::shared_ptr<LocalWrites const> _writes;
    uint64_t _pc;
    std::vector<LocalWrites::Loop> _around; ///< The loops around the place, the outermost first.
};

} // namespace isoline::symbols::detail
