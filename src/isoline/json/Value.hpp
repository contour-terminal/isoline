// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/json/Position.hpp>

namespace isoline::json
{

namespace detail
{
    class Reader;
} // namespace detail

class Value;
struct Member;

/// A JSON array. To copy one, write `auto copy = array;`: `Array { array }` is an array that holds an array.
///
/// It is a std::vector, which must not be assigned from an array within itself; the Value around it may be.
using Array = std::vector<Value>;

/// A JSON object: its members in the order they were read or added, no two of one name.
///
/// A name is looked up by comparing it with one after the other, which suits the small objects of messages
/// and configuration files.
class Object
{
  public:
    /// Builds an object without members.
    Object() noexcept;

    /// Builds an object of @p members, as set() adds them one by one. The members are copied: an object that
    /// holds much is built with set(), which moves.
    /// @param members The members, in order.
    Object(std::initializer_list<Member> members);

    Object(Object const& other);
    Object(Object&& other) noexcept;
    Object& operator=(Object const& other);
    Object& operator=(Object&& other) noexcept;
    ~Object();

    /// Whether there is no member.
    [[nodiscard]] bool empty() const noexcept;

    /// The number of members.
    [[nodiscard]] std::size_t size() const noexcept;

    /// The first member, in the object's order. A Member tells where its name was read.
    [[nodiscard]] std::vector<Member>::const_iterator begin() const& noexcept;
    [[nodiscard]] std::vector<Member>::const_iterator begin() const&& = delete;

    /// Past the last member.
    [[nodiscard]] std::vector<Member>::const_iterator end() const& noexcept;
    [[nodiscard]] std::vector<Member>::const_iterator end() const&& = delete;

    /// Looks a member up.
    /// @param name Its name.
    /// @return Its value, which lives until the object changes; null where no member has that name.
    [[nodiscard]] Value const* find(std::string_view name) const& noexcept;
    [[nodiscard]] Value const* find(std::string_view name) const&& = delete;

    /// Looks a member up, to change its value.
    /// @param name Its name.
    /// @return Its value, which lives until the object changes; null where no member has that name.
    [[nodiscard]] Value* find(std::string_view name) & noexcept;

    /// Gives the member @p name the value @p value: the member of that name in its place, else a new last
    /// one.
    /// @param name The member's name.
    /// @param value Its value.
    /// @return The value in the object, which lives until the object changes.
    Value& set(std::string name, Value value);

    /// Whether both hold the same members in the same order.
    friend bool operator==(Object const& left, Object const& right);

  private:
    friend class Value;
    friend class detail::Reader;

    std::vector<Member> _members; ///< The members, in order.
};

/// What a Value holds. The enumerators are the alternatives of Value's content, in order.
enum class Kind : uint8_t
{
    Null,
    Boolean,
    Integer,         ///< An integer that fits int64_t.
    UnsignedInteger, ///< An integer that fits uint64_t alone: 2^63 or more.
    HugeInteger,     ///< An integer that fits neither, held as the double nearest to it: it may be rounded.
    Real,            ///< A number written with a fraction or an exponent, or made from a floating-point one.
    String,
    Array,
    Object,
};

/// What Value::asBoolean() gives. An `if` does not take it, as it would take a std::optional<bool> and ask
/// whether there is a boolean, not whether it is true.
enum class Truth : uint8_t
{
    NoBoolean, ///< The value is no boolean.
    False,
    True,
};

/// The integers a Value is made from: not `bool`, which is a JSON value of its own, nor a character.
template <typename T>
concept IntegerNumber =
    std::integral<T> && !std::same_as<T, bool> && !std::same_as<T, char> && !std::same_as<T, wchar_t>
    && !std::same_as<T, char8_t> && !std::same_as<T, char16_t> && !std::same_as<T, char32_t>;

/// A JSON value (RFC 8259): null, a boolean, a number, a string, an array or an object.
///
/// One that was read knows where in the text it began (position()), so that what is wrong with it can be
/// reported after reading, too.
///
/// It is a value as `std::string` is one: a copy is a deep copy, and a moved-from Value may be destroyed or
/// assigned. No operation recurses, destruction, copying and comparison included, so nesting of any depth is
/// safe.
///
/// It is made from what it holds without a cast, so that a message reads as its JSON does:
///
///     auto reply = json::Object { { "seq", 7 }, { "type", "response" }, { "success", true } };
///     reply.set("body", std::move(body));
///
/// and is read by member name, an absent member being null, and by kind, another kind being nothing:
///
///     auto const line = message["arguments"]["line"].asInteger();
///     if (message["success"].isTrue()) …
///
/// Braces alone are no array: write `Array { 1 }`, since `{ "k", { 1 } }` is a member of value 1, and
/// `{ "k", {} }` one of value null.
class Value
{
  public:
    /// Builds null.
    Value() noexcept = default;

    /// Builds null.
    explicit(false) Value(std::nullptr_t /*null*/) noexcept {}

    /// Builds a boolean; from `bool` alone, since a pointer or a number converts to it silently.
    /// @param boolean The value.
    template <std::same_as<bool> Boolean>
    explicit(false) Value(Boolean boolean) noexcept: _content { std::in_place_type<bool>, boolean }
    {
    }

    /// Builds an integer: a Kind::Integer where @p number fits int64_t, else a Kind::UnsignedInteger.
    /// @param number The value.
    template <IntegerNumber Integer>
    explicit(false) Value(Integer number) noexcept
    {
        if (std::in_range<int64_t>(number))
            _content.emplace<int64_t>(static_cast<int64_t>(number));
        else
            _content.emplace<uint64_t>(static_cast<uint64_t>(number));
    }

    /// Builds a real number. JSON has no infinity and no NaN: write() writes them as null.
    /// @param number The value.
    template <std::floating_point Real>
    explicit(false) Value(Real number) noexcept:
        _content { std::in_place_type<double>, static_cast<double>(number) }
    {
    }

    /// Builds a string.
    /// @param text Its text, UTF-8: write() replaces what is not.
    explicit(false) Value(std::string text) noexcept:
        _content { std::in_place_type<std::string>, std::move(text) }
    {
    }

    /// Builds a string.
    /// @param text Its text, UTF-8: write() replaces what is not.
    explicit(false) Value(std::string_view text): _content { std::in_place_type<std::string>, text } {}

    /// Builds a string.
    /// @param text Its text, UTF-8 and NUL-terminated; not a null pointer.
    explicit(false) Value(char const* text): _content { std::in_place_type<std::string>, text } {}

    /// Builds an array.
    /// @param elements Its elements.
    explicit(false) Value(Array elements) noexcept:
        _content { std::in_place_type<Array>, std::move(elements) }
    {
    }

    /// Builds an object.
    /// @param object Its members.
    explicit(false) Value(Object object) noexcept: _content { std::in_place_type<Object>, std::move(object) }
    {
    }

    Value(Value const& other);
    Value(Value&& other) noexcept;
    Value& operator=(Value const& other);
    Value& operator=(Value&& other) noexcept;

    ~Value()
    {
        if (nests(*this))
            releaseNested();
    }

    /// What the value is.
    [[nodiscard]] Kind kind() const noexcept { return static_cast<Kind>(_content.index()); }

    /// Whether the value is null.
    [[nodiscard]] bool isNull() const noexcept { return kind() == Kind::Null; }

    /// Whether the value is the boolean true.
    [[nodiscard]] bool isTrue() const noexcept { return asBoolean() == Truth::True; }

    /// The boolean.
    /// @return It; Truth::NoBoolean where the value is none.
    [[nodiscard]] Truth asBoolean() const noexcept;

    /// The number as an int64_t: an integer, or a real number that is one, since some programs write 3 as
    /// `3.0`. A real number of 2^53 or more, of either sign, gives nothing: it may stand for an integer it
    /// was rounded from. What counts is the double, not the text: `0.99999999999999999999` is 1. Ask kind()
    /// where the difference matters.
    /// @return It; nothing where the value is no such number, or a Kind::HugeInteger.
    [[nodiscard]] std::optional<int64_t> asInteger() const noexcept;

    /// The number as a uint64_t: an integer, or a real number that is one, as for asInteger().
    /// @return It; nothing where the value is no such number, or a Kind::HugeInteger.
    [[nodiscard]] std::optional<uint64_t> asUnsigned() const noexcept;

    /// The number as the nearest double, which an integer beyond 2^53 may differ from.
    /// @return It; nothing where the value is no number.
    [[nodiscard]] std::optional<double> asReal() const noexcept;

    /// Whether the value is what its text said: false for a Kind::HugeInteger alone, which a double stands
    /// for. A real number is the double nearest to its text, as everywhere, and counts as exact.
    [[nodiscard]] bool isExact() const noexcept { return kind() != Kind::HugeInteger; }

    /// Where the value began in the text it was read from. A copy keeps it.
    /// @return The place of its first character; line 0 for a value built in code.
    [[nodiscard]] Position position() const noexcept { return _position; }

    /// The string's text, which lives until the value changes.
    /// @return It; nothing where the value is no string.
    [[nodiscard]] std::optional<std::string_view> asString() const& noexcept;
    [[nodiscard]] std::optional<std::string_view> asString() const&& = delete;

    /// The array, which lives until the value changes.
    /// @return It; null where the value is no array.
    [[nodiscard]] Array const* asArray() const& noexcept;
    [[nodiscard]] Array* asArray() & noexcept;
    [[nodiscard]] Array const* asArray() const&& = delete;

    /// The object, which lives until the value changes.
    /// @return It; null where the value is no object.
    [[nodiscard]] Object const* asObject() const& noexcept;
    [[nodiscard]] Object* asObject() & noexcept;
    [[nodiscard]] Object const* asObject() const&& = delete;

    /// The member @p name of an object, so that a path of names is read without a test at each. Where null
    /// and absent differ, asObject() and Object::find() tell them apart.
    /// @param name The member's name.
    /// @return Its value, which lives until the value changes; null where the value is no object or has no
    /// such
    ///         member.
    [[nodiscard]] Value const& operator[](std::string_view name) const& noexcept;
    [[nodiscard]] Value const& operator[](std::string_view name) const&& = delete;

    /// Whether both are of one kind and hold the same. The integer 1 and the real number 1.0 differ, as do
    /// objects whose members are ordered differently. A NaN equals nothing. Positions do not count.
    [[nodiscard]] friend bool operator==(Value const& left, Value const& right)
    {
        return equals(left, right);
    }

  private:
    friend class detail::Reader;

    /// The double nearest to an integer that fits neither int64_t nor uint64_t.
    struct Huge
    {
        double nearest; ///< The double.

        /// Compares two such doubles.
        [[nodiscard]] bool operator==(Huge const&) const noexcept = default;
    };

    /// Whether @p value is an array or object with something in it: what an operation must go into.
    [[nodiscard]] static bool nests(Value const& value) noexcept;

    /// The number of values in the array or object @p container; 0 for any other value.
    [[nodiscard]] static std::size_t childCount(Value const& container) noexcept;

    /// The value at @p index in the array or object @p container.
    [[nodiscard]] static Value& childAt(Value& container, std::size_t index) noexcept;

    /// Removes the last value of the array or object @p container.
    static void dropLastChild(Value& container) noexcept;

    /// The next array or object with something in it that releaseNested() goes into, taken out of @p current,
    /// whose first child is the array or object around it, null for the outermost.
    /// @param current The array or object being emptied; the one around it once this one is empty.
    /// @return The next one; null when the outermost is empty too.
    [[nodiscard]] static Value nextNested(Value& current) noexcept;

    /// Destroys what the value nests without recursion, and without memory of its own.
    void releaseNested() noexcept;

    /// Makes this null value hold what @p other does, which is no array or object with something in it.
    void copyFlat(Value const& other);

    /// Makes this null value a copy of @p other without recursion.
    void copyNested(Value const& other);

    /// Compares two values without recursion.
    [[nodiscard]] static bool equals(Value const& left, Value const& right);

    /// The content; its alternatives are Kind's enumerators, in order.
    std::variant<std::monostate, bool, int64_t, uint64_t, Huge, double, std::string, Array, Object> _content;
    Position _position; ///< Where it began in its text.
};

/// One member of an object.
struct Member
{
    std::string name;         ///< Its name.
    Value value;              ///< Its value.
    Position namePosition {}; ///< Where the name began in the text it was read from, at its opening quote.
};

// Object's members of vector<Member>, once Member is complete.

inline Object::Object() noexcept = default;
inline Object::Object(Object const& other) = default;
inline Object::Object(Object&& other) noexcept = default;
inline Object::~Object() = default;

inline bool Object::empty() const noexcept
{
    return _members.empty();
}

inline std::size_t Object::size() const noexcept
{
    return _members.size();
}

inline std::vector<Member>::const_iterator Object::begin() const& noexcept
{
    return _members.begin();
}

inline std::vector<Member>::const_iterator Object::end() const& noexcept
{
    return _members.end();
}

inline bool Value::nests(Value const& value) noexcept
{
    return childCount(value) != 0;
}

inline std::size_t Value::childCount(Value const& container) noexcept
{
    if (auto const* const array = std::get_if<Array>(&container._content))
        return array->size();
    if (auto const* const object = std::get_if<Object>(&container._content))
        return object->size();
    return 0;
}

} // namespace isoline::json
