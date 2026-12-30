// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Place.hpp>

namespace isoline::symbols::detail
{

class ITypedValue;

/// A value to go on from; null where there is none.
using TypedValuePtr = std::shared_ptr<ITypedValue>;

/// A page of children to go on from: Children, before anything is hidden behind a Value.
struct TypedChildren
{
    std::vector<TypedValuePtr> values {}; ///< The children, in their order; none is null.
    WalkEnd end = WalkEnd::Complete;      ///< Why there are no more of them.
};

/// How the texts of a value's parts get into the text of the value, as `6` into `Some(6)`.
struct PartTexts
{
    std::function<std::string(ITypedValue&)> textOf {}; ///< Gives the text of a part.
    uint32_t left = 0; ///< How many parts may still be written, which become fewer: those within a part, too.
};

/// The number of the element that a name is for.
/// @param name The name, `[3]`, as elements are called.
/// @return The number; nothing for any other name.
[[nodiscard]] std::optional<uint64_t> elementIndexIn(std::string_view name);

/// A value of a language with structures, pointers and arrays, as a formatter goes through it: by its
/// members, targets and elements instead of their texts.
///
/// A reference counts as what it refers to in every function. What cannot be read is no value, or a value
/// that says `not available`.
class ITypedValue: public IValue
{
  public:
    /// text(), with the texts of its parts from somebody else, who may show them by rules.
    /// @param parts Who gives them, and how many more there may be.
    /// @return The text.
    [[nodiscard]] virtual std::string textWith(PartTexts& parts) = 0;

    /// The language its type was written in.
    /// @return It; Unknown for `void` and what has no type.
    [[nodiscard]] virtual SourceLanguage language() = 0;

    /// The name of its type for a formatter to recognise: without the typedefs, `const` and references
    /// around it, but with all template arguments.
    /// @return The name, `std::vector<int, std::allocator<int>>`.
    [[nodiscard]] virtual std::string plainTypeName() = 0;

    /// A member of a structure by its name. It is looked for in the structure, then in its bases and unnamed
    /// members in their order, and in those of these.
    /// @param name The name.
    /// @return It; null if there is none, or if this is no structure.
    [[nodiscard]] virtual TypedValuePtr member(std::string_view name) = 0;

    /// What Value::child() finds without a walk: a member(), an element of an array by `[index]`, or what a
    /// pointer leads to by `*`.
    /// @param name The name.
    /// @return It; null if there is none, which says nothing about the names of children().
    [[nodiscard]] TypedValuePtr childNamed(std::string_view name);

    /// Value::element().
    /// @param index How many elements behind the first, or before it.
    /// @return It, named `[index]`; null if there is none.
    [[nodiscard]] virtual TypedValuePtr signedElement(int64_t index) = 0;

    /// The bases of a structure.
    /// @return Them, in their order.
    [[nodiscard]] virtual std::vector<TypedValuePtr> bases() = 0;

    /// What a pointer leads to.
    /// @return It, named `*`; null for a null pointer, one to `void` or to a function, one that cannot be
    ///         read, and for what is no pointer.
    [[nodiscard]] virtual TypedValuePtr target() = 0;

    /// An element of an array, or one of those a pointer to the first of them leads to.
    /// @param index Which, from 0. The bound of an array is checked, if it has one.
    /// @return It, named `[index]`; null if there is none.
    [[nodiscard]] virtual TypedValuePtr element(uint64_t index) = 0;

    /// Another object, of a type that is found by its name: one of the template arguments of this value's
    /// type, else one where this value's type is.
    /// @param typeName The name, however it is spaced, with or without inline namespaces and default
    ///                 template arguments.
    /// @param address Where the object is.
    /// @return It, named `*`; null if there is no such type, and if there are several of that name and this
    ///         value's type does not tell which one it is used with. A template argument that nothing
    ///         describes has no byteSize().
    [[nodiscard]] virtual TypedValuePtr objectAt(std::string_view typeName, uint64_t address) = 0;

    /// The instances of a template that the program names where this value's type is.
    /// @param templateName The template's name, `std::vector`.
    /// @return The names of the types, as plainTypeName() gives one.
    [[nodiscard]] virtual std::vector<std::string> instancesOf(std::string_view templateName) = 0;

    /// What tells its type from every other one, also from one of the same name. plainTypeName() gives the
    /// name of the same type.
    /// @return It; nothing for `void` and what has no type.
    [[nodiscard]] virtual std::optional<uint64_t> typeKey() = 0;

    /// How large it is.
    /// @return The bytes; nothing if its type does not tell.
    [[nodiscard]] virtual std::optional<uint64_t> byteSize() = 0;

    /// The number a scalar is: an integer, a character, a `bool`, an enumerator or a pointer.
    /// @return It; nothing for a negative number, one beyond 64 bits, and what is no number.
    [[nodiscard]] virtual std::optional<uint64_t> asUnsigned() = 0;

    /// The number a scalar is, with its sign.
    /// @return It; nothing for one that int64_t does not hold, and what is no number.
    [[nodiscard]] virtual std::optional<int64_t> asSigned() = 0;

    /// Whether it is a pointer, also a null one and one that cannot be read.
    [[nodiscard]] virtual bool isPointer() = 0;

    /// Whether anything of it can be read.
    /// @return Nothing, or why there is nothing of it.
    [[nodiscard]] virtual std::expected<void, Missing> probe() = 0;

    /// Begins a page of values that are made of this one in another way than by typedChildren(), which does
    /// so itself: what may be read of types for one page counts anew.
    virtual void beginPage() = 0;

    /// Value::children(), to go on from.
    /// @param first The first one, counted from 0.
    /// @param count How many at most.
    /// @return The children and why they end.
    [[nodiscard]] virtual TypedChildren typedChildren(uint64_t first, uint32_t count) = 0;

    /// Another object of the same type. It costs no search for the type, as objectAt() does.
    /// @param address Where the object is.
    /// @return It, under the same name.
    [[nodiscard]] virtual TypedValuePtr at(uint64_t address) = 0;

    /// The same value under another name, such as an element's in a container.
    /// @param name The name.
    /// @return It.
    [[nodiscard]] virtual TypedValuePtr named(std::string name) = 0;
};

} // namespace isoline::symbols::detail
