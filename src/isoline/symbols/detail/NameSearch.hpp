// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/detail/CompleteTypes.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/Variables.hpp>

namespace isoline::symbols::detail
{

/// What an index over all units has of a name.
struct NamesInUnits
{
    std::vector<uint32_t> values {}; ///< Where the entries of variables and enumerators are that may have it.
    std::vector<uint32_t> functions {}; ///< Where those of functions are.
    std::string missed {};              ///< Why there may be more; empty if these are all.
};

/// Asks an index over all units for a name, with what it is in.
using AskAllUnits = std::function<NamesInUnits(QualifiedName const&)>;

/// Something that a name means, or may mean.
struct Meaning
{
    /// What it is, which tells how to read it.
    enum class Kind : uint8_t
    {
        NoValue,        ///< A function, a type or a namespace.
        OfTheFrame,     ///< A variable of the frame's function.
        OfAnotherFrame, ///< One of the function that the frame's function is written in, as a lambda is.
        Outside,        ///< One that needs no frame: outside of functions, a static, or a constant.
        Enumerator,
        Member, ///< Of an object that `this` leads to.
    };

    /// Whether the program can mean something else that is further out.
    enum class Standing : uint8_t
    {
        Maybe, ///< It can: `reason` says why.
        Sure,
    };

    Kind kind = Kind::NoValue;
    dwarf::Entry entry;                         ///< It.
    std::optional<dwarf::Entry> enumeration {}; ///< What an enumerator is in.
    Origin origin = Origin::OfTheUnit; ///< How the search came to the type that it, or its type, is said in.
    Standing standing = Standing::Maybe;
    std::string reason {}; ///< Why it is no more than Maybe.

    /// For a Member the names of the pointers that lead from `this` to its object: none if that is `*this`,
    /// and `this` in a lambda that captured it. Nothing if there is no object.
    std::optional<std::vector<std::string>> object {};
};

/// What findName() found.
struct NameAnswer
{
    std::optional<Meaning> meaning {}; ///< The likeliest; nothing if there is none.
    std::string doubt {};              ///< Why another one may be meant; empty where none can be.
};

/// What a search for names reads, beside the frame.
struct NameSources
{
    std::reference_wrapper<Names> names;
    std::reference_wrapper<dwarf::DebugInfo const> info;
    std::reference_wrapper<CompleteTypes> completeTypes; ///< For types that a unit only declares.
    uint64_t budget; ///< How many bytes the search may decode: SymbolOptions::lookupBudget.
    AskAllUnits const* allUnits = nullptr; ///< Null if there is no such index.
    /// Where a variable outside of functions is, to know two entries for one variable; may be empty.
    std::function<std::optional<uint64_t>(dwarf::Entry const&)> addressOf {};
};

/// Finds what a name means where a frame stands, as C++ does: from the innermost block outwards, through the
/// types that the function is in with their bases, the function around a lambda or a local type, and the
/// namespaces, with what `using` brings into each.
///
/// Each of these places says itself that it was looked through to its end. What does not say so leaves a
/// doubt behind, whatever is found further out: the answer has none only if everything nearer was looked
/// through and has nothing. A search that spent its budget ends there, and leaves a doubt too.
/// @param sources What to read.
/// @param frame The frame.
/// @param name The name.
/// @return What it means.
[[nodiscard]] NameAnswer findName(NameSources const& sources,
                                  FrameView const& frame,
                                  QualifiedName const& name);

} // namespace isoline::symbols::detail
