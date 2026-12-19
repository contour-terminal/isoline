// SPDX-License-Identifier: Apache-2.0
#pragma once

// Where the frame walker finds a return address's module (P5b D18): every module's code an executor prepared
// an instance of, by the address it is sealed at. Executor-owned and appended in prepareInstance(), so that
// it holds exactly the code that may be on its stack; P7's CodeRegistry, built for async-signal use in guard
// mode only, is not reused.

#include <cstdint>
#include <optional>
#include <vector>

#include <isoline/compiler/CompiledCode.hpp>

namespace isoline::execution
{

/// What part of a module's code an address lies in, as the frame walker tells frames apart.
enum class CodePart : uint8_t
{
    Function,     ///< A function's code, its out-of-line paths included: a Wasm frame's.
    EntryAdapter, ///< An entry adapter: where an invocation's walk ends.
    /// Anything else: the leading pad, the trampoline, the unwind table. No return address of a walk lies
    /// there.
    Other,
};

/// A module's code that an address lies in, and where.
struct CodeLookup
{
    compiler::CompiledCode const* code = nullptr; ///< The code's metadata.
    std::uintptr_t base = 0;                      ///< The address its offset 0 is sealed at.
    CodePart part = CodePart::Other;              ///< What the address lies in.

    /// The offset into the code of @p address, which lies in it.
    /// @param address The address.
    /// @return address - base.
    [[nodiscard]] uint32_t offsetOf(std::uintptr_t address) const noexcept
    {
        return static_cast<uint32_t>(address - base);
    }
};

/// What part of @p code the offset @p offset lies in: a function below the trampoline, an entry adapter from
/// the first adapter on to the code's end (or its unwind table's start), anything else Other.
/// @param code The code.
/// @param offset An offset into it, below its codeBytes.
/// @return The part.
[[nodiscard]] CodePart codePartOf(compiler::CompiledCode const& code, uint32_t offset) noexcept;

/// Every module's code an executor runs, as a sorted list of {begin, end, code}: what the frame walker looks
/// a return address up in.
class CompiledCodeIndex
{
  public:
    /// Adds @p code, sealed at @p base. Adding the same code at the same base again (a second instance of the
    /// module) changes nothing.
    /// Precondition (checked): its range overlaps no other code's.
    /// @param code The code's metadata; must outlive the index's use of it.
    /// @param base The address its offset 0 is sealed at.
    void add(compiler::CompiledCode const& code, std::uintptr_t base);

    /// The code @p returnAddress lies in, by a binary search.
    /// @param returnAddress An address, its pointer authentication code stripped.
    /// @return The code and the part of it; none for an address in no code of the index.
    [[nodiscard]] std::optional<CodeLookup> find(std::uintptr_t returnAddress) const noexcept;

  private:
    /// One module's code.
    struct Entry
    {
        std::uintptr_t begin = 0;                     ///< Its first byte's address.
        std::uintptr_t end = 0;                       ///< The address past its last byte.
        compiler::CompiledCode const* code = nullptr; ///< Its metadata.
    };

    std::vector<Entry> _entries; ///< Sorted by begin, disjoint.
};

} // namespace isoline::execution
