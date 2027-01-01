// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/detail/CompleteTypes.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>
#include <isoline/symbols/detail/VariantPart.hpp>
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
    Structure,     ///< A structure, class or union; a Rust enum whose variants have fields, too.
    Unit,          ///< `()` of Rust, whose only value takes no bytes.
};

/// Whether characters are those of a text.
enum class TextCharacter : uint8_t
{
    No,  ///< Such as `signed char` and `unsigned char`, which are numbers as often.
    Yes, ///< `char`, `wchar_t`, `char8_t`, `char16_t` and `char32_t`.
};

/// How a question came to a type.
enum class Origin : uint8_t
{
    OfTheUnit, ///< From what the unit of the variable, or of the function, says itself.
    /// Through a type that this unit only declares, and another one describes. The other one may have another
    /// type of the name than the rest of the program, so whatever lies behind is asked for in its turn.
    Completed,
};

/// The entry of a type, with the way to it.
struct ReachedType
{
    /// @param type The entry.
    /// @param way How the question came to it.
    ReachedType(dwarf::Entry const& type, Origin way) noexcept: entry { type }, origin { way } {}

    dwarf::Entry entry; ///< It.
    Origin origin;      ///< How the question came to it.
};

/// Tells apart what is known of an entry by the way to it: what lies behind may be another answer.
/// @param place The place of the entry, which has 32 bits.
/// @param origin How the question came to it.
/// @return A number for both; the place itself for one that was reached without completion.
[[nodiscard]] constexpr uint64_t reachedKey(uint64_t place, Origin origin) noexcept
{
    return place | (origin == Origin::Completed ? uint64_t { 1 } << 32U : 0);
}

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
    Origin origin = Origin::OfTheUnit; ///< How to go on from here: Completed for one with a `declaration`.
    uint32_t dimension = 0;            ///< How many dimensions of the entry were left behind.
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

    /// What a page may read of other units to find what describes its types, in bytes. Some 100'000 entries
    /// and more, which one page of a program needs only if a thousand units describe its types.
    static constexpr auto BytesToComplete = uint64_t { 16 } << 20U;

    /// What a search reads on, which its types count for, too.
    struct Reading
    {
        ReadMeter* meter = nullptr;      ///< Never null in a search.
        IndexedUnits* indexed = nullptr; ///< The same.
    };

    /// @param names What gives the names, which must outlive this object.
    /// @param complete Finds what describes a type that its unit only declares, and must outlive this object,
    ///                 too. Null leaves such types Incomplete.
    /// @param toComplete How many bytes each page may read for that.
    explicit Types(Names& names, CompleteTypes* complete = nullptr, uint64_t toComplete = BytesToComplete):
        _names { &names },
        _complete { complete },
        _toComplete { toComplete },
        _walks { std::make_shared<Walks>() }
    {
        _walks->toComplete = toComplete;
    }

    /// For a search, which has no pages: what is read of other units counts as the search's own.
    /// @param names As above.
    /// @param complete As above.
    /// @param reading What the search reads on. It must outlive this object.
    Types(Names& names, CompleteTypes* complete, Reading const& reading):
        _names { &names }, _complete { complete }, _reading { reading }, _walks { std::make_shared<Walks>() }
    {
    }

    /// Looks through a type.
    /// @param entry Its entry; nothing for `void`.
    /// @param origin How the caller came to it: Type::origin of what it is a part of or is reached from.
    /// @return The type.
    [[nodiscard]] Type of(std::optional<dwarf::Entry> const& entry, Origin origin = Origin::OfTheUnit) const;

    /// The type of a variable, member or parameter.
    /// @param holder Its entry; what it completes counts.
    /// @param origin For a member, Type::origin of its structure.
    /// @return The type; an Unknown one if it cannot be read.
    [[nodiscard]] Type typeOf(dwarf::Entry const& holder, Origin origin = Origin::OfTheUnit) const;

    /// Looks at a type alone, which takes as long for each one: of an array, an enumeration and a pointer to
    /// a member it tells no kind, but Incomplete.
    /// @param entry Its entry.
    /// @param origin As for of().
    /// @return What of() returns, but for those.
    [[nodiscard]] Type outlineOf(dwarf::Entry const& entry, Origin origin) const;

    /// Whether what a member holds may have members itself, which is known without a look through its type.
    /// @param holder The entry of the member, or of a base.
    /// @return Whether it is a structure, a class or a union, described or only declared.
    [[nodiscard]] static bool mayHaveMembers(dwarf::Entry const& holder);

    /// What a pointer or a reference leads to, or the elements of an array.
    /// @param type The type.
    /// @return The other type; an Unknown one if it leads nowhere.
    [[nodiscard]] Type targetOf(Type const& type) const;

    /// targetOf() by what the unit of the type says alone: it reads no other unit, so that what is shown of a
    /// pointer costs nothing of the page's share before somebody follows it.
    /// @param type The type.
    /// @return The other type; an Incomplete one if its unit only declares it.
    [[nodiscard]] Type ownTargetOf(Type const& type) const;

    /// Its name, as C++ writes it.
    /// @param type The type.
    /// @return The name.
    [[nodiscard]] std::string nameOf(Type const& type) const;

    /// Begins a page of values, whose types share what may be looked at.
    /// @param entries How many entries they may take together.
    void beginPage(uint32_t entries = MostEntries) const noexcept
    {
        _walks->left = entries;
        _walks->toComplete = _toComplete;
        _walks->indexed.clear();
    }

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

    /// The variants that an entry of a structure describes. Those asked for last are kept.
    /// @param part The entry, a DW_TAG_variant_part among membersOf() the structure.
    /// @param origin Type::origin of the structure.
    /// @return Them, never null; or why it is not known what they are.
    [[nodiscard]] std::expected<std::shared_ptr<VariantPart const>, WhyNoVariant> variantsOf(
        dwarf::Entry const& part, Origin origin) const
    {
        return variantsOf(part, origin, _walks->left);
    }

    /// variantsOf() for a caller that is not a page.
    /// @param part The entry.
    /// @param origin As above.
    /// @param share As for membersOf().
    /// @return As above; TooMany where the share is spent.
    [[nodiscard]] std::expected<std::shared_ptr<VariantPart const>, WhyNoVariant> variantsOf(
        dwarf::Entry const& part, Origin origin, uint32_t& share) const;

    /// The enumerators of an Enumeration, in their order. Those of the types asked for last are kept.
    /// @param type The enumeration.
    /// @return Them, never null; none if there are more than MostMembers, if one cannot be read, or if the
    ///         page has taken too many entries.
    [[nodiscard]] std::shared_ptr<std::vector<Enumerator> const> enumeratorsOf(Type const& type) const;

    /// What names the types.
    /// @return The object given to the constructor.
    [[nodiscard]] Names& names() const noexcept { return *_names; }

  private:
    /// How much of a type is looked at.
    enum class Detail : uint8_t
    {
        Outline, ///< As outlineOf() has it.
        Whole,
    };

    /// Looks through a type that @p depth others are made of.
    [[nodiscard]] Type look(std::optional<dwarf::Entry> const& entry,
                            Origin origin,
                            uint32_t depth,
                            Detail detail = Detail::Whole) const;

    /// Asks for what describes a type, within what the page or the search may read.
    [[nodiscard]] CompleteTypes::Answer completed(dwarf::Entry const& type) const;

    /// Fills in what is particular to a tag.
    static void lookAtBase(Type& type);
    void lookAtEnumeration(Type& type, uint32_t depth) const;
    void lookAtArray(Type& type, uint32_t depth) const;
    void lookAtMemberPointer(Type& type, uint32_t depth) const;

    /// What walks over the entries of types found, shared by the copies of this object.
    struct Walks
    {
        uint32_t left = MostEntries;                          ///< What the page may still take.
        uint64_t toComplete = 0;                              ///< What it may still read to complete types.
        IndexedUnits indexed {};                              ///< The units whose indexes that did not count.
        RecentlyUsed<MemberList, 2 * MostStructures> members; ///< By the place of the type.
        RecentlyUsed<std::vector<Enumerator>> enumerators;    ///< By the place of the type.
        /// By the reachedKey() of the variant part; or why one is refused, which reading it again would not
        /// change.
        RecentlyUsed<std::expected<VariantPart, WhyNoVariant>, MostStructures> variants;
    };

    /// What the lists of either kind may take that are kept, in bytes.
    static constexpr auto KeptLists = uint64_t { 4 } << 20U;

    Names* _names;
    CompleteTypes* _complete;      ///< May be null.
    uint64_t _toComplete = 0;      ///< What each page may read to complete types.
    Reading _reading {};           ///< Of a search; null for pages.
    std::shared_ptr<Walks> _walks; ///< Never null.
};

} // namespace isoline::symbols::detail
