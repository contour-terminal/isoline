// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/TypedValue.hpp>
#include <isoline/symbols/detail/VariantPart.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

/// The most children a page has.
inline constexpr auto PageSize = uint32_t { 100 };

/// The most characters of a text that are shown.
inline constexpr auto LongestText = uint32_t { 200 };

/// The most fields that the text of a variant shows, those of the variants in it included.
inline constexpr auto MostFieldsInText = uint32_t { 8 };

/// The child that stands for members that cannot be read.
inline constexpr auto RestName = std::string_view { "..." };

/// The text of a value whose type is only declared.
inline constexpr auto IncompleteText = std::string_view { "incomplete type" };

/// What values read, shared by those of one stop.
struct ValueContext
{
    Types types;                          ///< What looks through types.
    std::reference_wrapper<IGuest> guest; ///< The frame.
    /// Gives the name of the function with code at an address, for pointers to functions.
    std::function<std::optional<std::string>(uint64_t)> functionName {};
};

/// Where a value that the debug information holds itself is (DW_AT_const_value).
/// @param constant The attribute.
/// @param type The type of the value.
/// @return The place; nowhere if the attribute does not tell every bit of it.
[[nodiscard]] Place constantPlace(dwarf::Attribute const& constant, Type const& type);

/// A variable or a part of one, as DWARF describes it.
///
/// It holds where it is, and reads the guest each time it is asked.
class DwarfValue final: public ITypedValue
{
  public:
    /// @param context What it reads.
    /// @param name What to call it.
    /// @param type Its type.
    /// @param place Where it is.
    /// @param bits How many bits a bit field has; nothing for any other value.
    DwarfValue(std::shared_ptr<ValueContext const> context,
               std::string name,
               Type const& type,
               Place place,
               std::optional<uint32_t> bits = {});

    [[nodiscard]] std::string name() const override { return _name; }
    [[nodiscard]] std::string typeName() const override;
    [[nodiscard]] std::string text() override;
    [[nodiscard]] ChildCount childCount() override;
    [[nodiscard]] Children children(uint64_t first, uint32_t count) override;
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view text) override;
    [[nodiscard]] std::optional<Value> raw() override { return std::nullopt; }
    [[nodiscard]] std::optional<AnyNumber> number() override;
    [[nodiscard]] NumberRole numberRole() override;
    [[nodiscard]] std::optional<QuotedString> quoted(uint32_t longest) override;
    [[nodiscard]] Lookup child(std::string_view name, NameWalk& walk) override;
    using IValue::child;
    [[nodiscard]] std::optional<Value> elementAt(int64_t index) override;

    [[nodiscard]] std::string plainTypeName() override;
    [[nodiscard]] TypedValuePtr member(std::string_view name) override;
    [[nodiscard]] std::vector<TypedValuePtr> bases() override;
    [[nodiscard]] TypedValuePtr target() override;
    [[nodiscard]] TypedValuePtr element(uint64_t index) override;
    [[nodiscard]] TypedValuePtr signedElement(int64_t index) override;
    [[nodiscard]] TypedValuePtr objectAt(std::string_view typeName, uint64_t address) override;
    [[nodiscard]] std::vector<std::string> instancesOf(std::string_view templateName) override;
    [[nodiscard]] std::optional<uint64_t> typeKey() override;
    [[nodiscard]] std::optional<uint64_t> address() override;
    [[nodiscard]] std::optional<ValuePlace> place() override;
    [[nodiscard]] std::optional<uint64_t> byteSize() override;
    [[nodiscard]] std::optional<uint64_t> asUnsigned() override;
    [[nodiscard]] std::optional<int64_t> asSigned() override;
    [[nodiscard]] bool isPointer() override { return subjectType().kind == TypeKind::Pointer; }
    [[nodiscard]] std::expected<void, Missing> probe() override;
    void beginPage() override { _context->types.beginPage(); }
    [[nodiscard]] TypedChildren typedChildren(uint64_t first, uint32_t count) override;
    [[nodiscard]] TypedValuePtr at(uint64_t address) override;
    [[nodiscard]] TypedValuePtr named(std::string name) override;

  private:
    /// The value that is meant: a reference's target, else the value itself.
    struct Subject
    {
        Type type {};
        Place place {};
        uint32_t bits = 0; ///< Of a scalar.
    };

    /// A reference that leads nowhere.
    struct Nowhere
    {
        std::optional<Missing> why {}; ///< Why it cannot be read; nothing for one that is null.

        /// @return What is shown in its place.
        [[nodiscard]] std::string_view text() const noexcept;

        /// @return Why it cannot be changed: more than text() where there is more to say.
        [[nodiscard]] std::string_view explanation() const noexcept;
    };

    /// Follows references. It reads the guest.
    /// @return The value; why there is none for a reference that leads nowhere.
    [[nodiscard]] std::expected<Subject, Nowhere> subject() const;

    /// The type that is meant, without reading the guest.
    [[nodiscard]] Type subjectType() const;

    /// The whole number a scalar is, in all bits; nothing if it is none or cannot be read.
    [[nodiscard]] std::optional<Wide> wholeNumber() const;

    /// Why a pointer has no target(): it cannot be read or is null. Empty for any other reason.
    [[nodiscard]] std::string whyNoTarget() const;

    /// The text of a pointer that is not null.
    [[nodiscard]] std::string pointerText(Type const& type, uint64_t address) const;

    /// The first characters at an address; nothing if they cannot be read up to their end.
    /// @param longest How many at most.
    [[nodiscard]] std::optional<QuotedString> stringAt(uint64_t address,
                                                       uint32_t characterSize,
                                                       uint32_t longest) const;

    /// The text of a pointer to a member.
    [[nodiscard]] std::string memberPointerText(Subject const& subject) const;

    /// The members of the subject's type, which the first call looks up.
    [[nodiscard]] std::shared_ptr<MemberList const> const& members(Type const& type);

    /// What has the children of a structure. Of a type that is nothing but variants, such as a Rust enum
    /// whose variants have fields, it is the variant that the value has: `6` is a child of `Some(6)`.
    struct Holder
    {
        Subject structure {};
        /// Its members, never null.
        std::shared_ptr<MemberList const> list = std::make_shared<MemberList const>();
        std::string variant {}; ///< The name of the variant; empty for a plain structure.
    };

    /// Finds what has the children of a structure. It reads the guest.
    /// @return It, or the text for a value whose variant is not known.
    [[nodiscard]] std::expected<Holder, std::string> holderOf(Subject const& structure);

    /// The member of the variant that a structure has. Everything that shows or finds a variant asks this.
    /// @param structure The structure.
    /// @param variants What Types::variantsOf() says of an entry of the structure.
    /// @return The member, named as the variant; or the text for one that is not known.
    [[nodiscard]] std::expected<std::shared_ptr<DwarfValue>, std::string> variantIn(
        Subject const& structure,
        std::expected<std::shared_ptr<VariantPart const>, WhyNoVariant> const& variants) const;

    /// Why the names of a structure's members are not all known; empty if they are.
    [[nodiscard]] std::string whyUnknownMembers();

    /// Why a structure has a variant that is not known, wherever memberOf() looks for names; empty if it has
    /// none. The parameters are those of memberOf().
    [[nodiscard]] std::string whyUnknownVariant(Subject const& structure,
                                                std::unordered_set<uint64_t>& seen,
                                                uint32_t& share) const;

    /// text(), as a part of the text of another value.
    /// @param fields How many fields of variants may still be written, which become fewer: each one within
    ///               another takes one, so that no type makes this recurse for long.
    [[nodiscard]] std::string textWithin(uint32_t& fields);

    /// The text of a variant: `None`, `Some(6)`, or `Square {…}` for one whose fields have names.
    [[nodiscard]] std::string variantText(Holder const& holder, uint32_t& fields) const;

    /// The child that an entry of a structure describes.
    /// @param structure The structure.
    /// @param place Where the entry is.
    [[nodiscard]] std::shared_ptr<DwarfValue> childAt(Subject const& structure, uint32_t place) const;

    /// A static member of a structure that was reached as @p origin says. Only the unit that describes the
    /// structure is searched for what defines it; the look-up of its name searches the others, too.
    [[nodiscard]] std::shared_ptr<DwarfValue> staticMember(dwarf::Entry const& declaration,
                                                           Origin origin) const;

    /// Where a member or a base is in its structure.
    [[nodiscard]] Place memberPlace(Subject const& structure,
                                    dwarf::Entry const& member,
                                    Type const& type,
                                    std::optional<uint32_t> bits) const;

    /// Another value of the same guest.
    [[nodiscard]] std::shared_ptr<DwarfValue> make(std::string name,
                                                   Type const& type,
                                                   Place place,
                                                   std::optional<uint32_t> bits = {}) const;

    /// Looks a member up in one structure, and in what it holds unnamed.
    /// @param seen The structures looked at so far, by their places: none is looked at twice.
    /// @param share The entries that the look-up may still read, as for Types::membersOf().
    [[nodiscard]] std::shared_ptr<DwarfValue> memberOf(Subject const& structure,
                                                       std::string_view name,
                                                       std::unordered_set<uint64_t>& seen,
                                                       uint32_t& share) const;

    std::shared_ptr<ValueContext const> _context;
    std::string _name;
    Type _type;
    Place _place;
    std::optional<uint32_t> _bits;
    std::shared_ptr<MemberList const> _members; ///< So that a page does not walk what lies before it.
};

} // namespace isoline::symbols::detail
