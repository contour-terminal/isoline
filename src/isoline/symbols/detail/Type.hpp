// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/detail/CompleteTypes.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

/// What a value of a type is, for reading, showing and changing it.
enum class TypeKind : uint8_t
{
    Unknown,       ///< One whose values nobody here can read.
    Void,          ///< `void`: what a pointer to anything leads to.
    Incomplete,    ///< One that is only declared, or an array without a bound.
    Boolean,       ///< `bool`.
    Character,     ///< A character of 1, 2 or 4 bytes; so is a number of 1 byte.
    Integer,       ///< A whole number of up to 16 bytes.
    Float,         ///< A floating-point number.
    Enumeration,   ///< An enumeration.
    NullPointer,   ///< `std::nullptr_t`.
    Pointer,       ///< A pointer to an object, to a function or to `void`.
    Reference,     ///< A reference of either kind.
    MemberPointer, ///< A pointer to a data member: its offset.
    MethodPointer, ///< A pointer to a member function: two words.
    Function,      ///< A function, which no variable is.
    Array,         ///< An array, or one dimension of it.
    Structure,     ///< A structure, class or union.
};

/// Whether characters are those of a text.
enum class TextCharacter : uint8_t
{
    No,  ///< Such as `signed char` and `unsigned char`, which are numbers as often.
    Yes, ///< `char`, `wchar_t`, `char8_t`, `char16_t` and `char32_t`.
};

/// A type, looked through once: a small value that lives as long as the debug information.
struct Type
{
    std::optional<dwarf::Entry> written {};          ///< As the variable names it; nothing for `void`.
    std::optional<dwarf::Entry> actual {};           ///< Without the typedefs and qualifiers around it.
    TypeKind kind = TypeKind::Unknown;               ///< What its values are.
    Signedness signedness = Signedness::Unsigned;    ///< Whether its numbers have a sign.
    TextCharacter textCharacter = TextCharacter::No; ///< For a Character: whether a pointer to it is a text.
    uint32_t bits = 0;                ///< The bits of its numbers, 1 to 128; 0 for what is no number.
    std::optional<uint64_t> bytes {}; ///< The bytes a value takes; nothing if they are not told.
    std::optional<uint64_t> count {}; ///< The elements of an Array.
    /// What the variable's unit has of it where `actual` is what another unit describes it by.
    std::optional<dwarf::Entry> declaration {};
    WhyIncomplete whyIncomplete = WhyIncomplete::NotDescribed; ///< For an Incomplete one.
    uint32_t dimension = 0; ///< How many dimensions of the entry were left behind.
};

/// A named value of an enumeration.
struct Enumerator
{
    std::string_view name {}; ///< Its name, a view into its section.
    Wide value {};            ///< Its value, as the bits a value of the type has.
    bool isNegative = false;  ///< Whether the number written is negative.
};

/// The entries a structure's children are made of.
struct MemberList
{
    /// Whether these are all.
    enum class Extent : uint8_t
    {
        Whole,
        Cut, ///< The rest cannot be read, or is too much.
    };

    std::vector<uint32_t> places {}; ///< Where the entries of members, bases and static members are.
    Extent extent = Extent::Whole;   ///< Whether these are all.
};

/// Looks through types. Every answer is bounded: a type that leads to or contains itself is Unknown.
class Types
{
  public:
    /// The most entries that are looked at for the members and enumerators of a page of values, beside the
    /// first FreeEntries of each type.
    static constexpr auto MostEntries = uint32_t { 1'000'000 };

    /// How many entries of each type are looked at in any case.
    static constexpr auto FreeEntries = uint32_t { 1024 };

    /// How many structures one look-up of a member goes through: all of their lists can be kept, so that the
    /// same look-up reads them once.
    static constexpr auto MostStructures = std::size_t { 128 };

    /// The most members, and the most enumerators, of one type.
    static constexpr auto MostMembers = uint32_t { 65'536 };

    /// @param names What gives the names, which must outlive this object.
    /// @param complete Finds what describes a type that its unit only declares, and must outlive this object,
    ///                 too. Null leaves such types Incomplete.
    explicit Types(Names& names, CompleteTypes* complete = nullptr):
        _names { &names }, _complete { complete }, _walks { std::make_shared<Walks>() }
    {
    }

    /// Looks through a type.
    /// @param entry Its entry; nothing for `void`.
    /// @return The type.
    [[nodiscard]] Type of(std::optional<dwarf::Entry> const& entry) const;

    /// The type of a variable, member or parameter.
    /// @param holder Its entry; what it completes counts.
    /// @return The type; an Unknown one if it cannot be read.
    [[nodiscard]] Type typeOf(dwarf::Entry const& holder) const;

    /// What a pointer or a reference leads to, or the elements of an array.
    /// @param type The type.
    /// @return The other type; an Unknown one if it leads nowhere.
    [[nodiscard]] Type targetOf(Type const& type) const;

    /// Its name, as C++ writes it.
    /// @param type The type.
    /// @return The name.
    [[nodiscard]] std::string nameOf(Type const& type) const;

    /// Begins a page of values, whose types share what may be looked at.
    /// @param entries How many entries they may take together.
    void beginPage(uint32_t entries = MostEntries) const noexcept { _walks->left = entries; }

    /// The entries of a Structure's children, in their order. Those of the types asked for last are kept.
    /// @param type The structure.
    /// @return Them; cut short where the page has taken too many entries.
    [[nodiscard]] std::shared_ptr<MemberList const> membersOf(Type const& type) const
    {
        return membersOf(type, _walks->left);
    }

    /// membersOf() for a caller that is not a page, such as the look-up of a member by its name.
    /// @param type The structure.
    /// @param share How many entries the caller may look at, beside the first FreeEntries of each type, which
    ///              become fewer; MostEntries to begin with.
    /// @return Them; cut short where the share is spent.
    [[nodiscard]] std::shared_ptr<MemberList const> membersOf(Type const& type, uint32_t& share) const;

    /// The enumerators of an Enumeration, in their order. Those of the types asked for last are kept.
    /// @param type The enumeration.
    /// @return Them, never null; none if there are more than MostMembers, if one cannot be read, or if the
    ///         page has taken too many entries.
    [[nodiscard]] std::shared_ptr<std::vector<Enumerator> const> enumeratorsOf(Type const& type) const;

    /// What names the types.
    /// @return The object given to the constructor.
    [[nodiscard]] Names& names() const noexcept { return *_names; }

  private:
    /// Looks through a type that @p depth others are made of.
    [[nodiscard]] Type look(std::optional<dwarf::Entry> const& entry, uint32_t depth) const;

    /// Fills in what is particular to a tag.
    static void lookAtBase(Type& type);
    void lookAtEnumeration(Type& type, uint32_t depth) const;
    void lookAtArray(Type& type, uint32_t depth) const;
    void lookAtMemberPointer(Type& type, uint32_t depth) const;

    /// What walks over the entries of types found, shared by the copies of this object.
    struct Walks
    {
        uint32_t left = MostEntries;                          ///< What the page may still take.
        RecentlyUsed<MemberList, 2 * MostStructures> members; ///< By the place of the type.
        RecentlyUsed<std::vector<Enumerator>> enumerators;    ///< By the place of the type.
    };

    /// What the lists of either kind may take that are kept, in bytes.
    static constexpr auto KeptLists = uint64_t { 4 } << 20U;

    Names* _names;
    CompleteTypes* _complete;      ///< May be null.
    std::shared_ptr<Walks> _walks; ///< Never null.
};

} // namespace isoline::symbols::detail
