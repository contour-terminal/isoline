// SPDX-License-Identifier: Apache-2.0
#include <isoline/json/Value.hpp>

#include <algorithm>
#include <cmath>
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

namespace isoline::json
{

namespace
{
    /// @p number as an integer, where it is one whose neighbours are doubles, too: below 2^53. From there on
    /// a number that is no double may have been rounded to it.
    std::optional<int64_t> exactIntegerOf(double number) noexcept
    {
        if (std::abs(number) < 0x1p53 && std::trunc(number) == number)
            return static_cast<int64_t>(number);
        return std::nullopt;
    }
} // namespace

Object::Object(std::initializer_list<Member> members)
{
    _members.reserve(members.size());
    for (auto const& member: members)
        set(member.name, member.value);
}

Object& Object::operator=(Object const& other)
{
    // Copied first: @p other may be an object within this one.
    if (this != &other)
        *this = Object(other);
    return *this;
}

Object& Object::operator=(Object&& other) noexcept
{
    // Taken out first: @p other may be an object within this one, which the assignment destroys.
    auto members = std::move(other._members);
    _members = std::move(members);
    return *this;
}

Value const* Object::find(std::string_view name) const& noexcept
{
    auto const found = std::ranges::find(_members, name, &Member::name);
    return found != _members.end() ? &found->value : nullptr;
}

Value* Object::find(std::string_view name) & noexcept
{
    auto const found = std::ranges::find(_members, name, &Member::name);
    return found != _members.end() ? &found->value : nullptr;
}

Value& Object::set(std::string name, Value value)
{
    if (auto* const existing = find(name))
        return *existing = std::move(value);
    return _members.emplace_back(std::move(name), std::move(value), Position {}).value;
}

bool operator==(Object const& left, Object const& right)
{
    return std::ranges::equal(left._members, right._members, [](Member const& one, Member const& other) {
        return one.name == other.name && one.value == other.value;
    });
}

Value::Value(Value const& other): _position { other._position }
{
    if (nests(other))
        copyNested(other);
    else
        copyFlat(other);
}

// Not inline: GCC 14 takes the moved alternatives a constant value does not have for uninitialized memory
// where it sees into the move.
Value::Value(Value&& other) noexcept = default;

Value& Value::operator=(Value const& other)
{
    // Copied first: @p other may be a value within this one.
    if (this != &other)
        *this = Value(other);
    return *this;
}

Value& Value::operator=(Value&& other) noexcept
{
    // Taken out first: @p other may be a value within this one, which the assignment destroys.
    auto content = std::move(other._content);
    _position = other._position;
    _content = std::move(content);
    return *this;
}

Truth Value::asBoolean() const noexcept
{
    auto const* const boolean = std::get_if<bool>(&_content);
    if (boolean == nullptr)
        return Truth::NoBoolean;
    return *boolean ? Truth::True : Truth::False;
}

std::optional<int64_t> Value::asInteger() const noexcept
{
    if (auto const* const integer = std::get_if<int64_t>(&_content))
        return *integer;
    if (auto const* const real = std::get_if<double>(&_content))
        return exactIntegerOf(*real);
    return std::nullopt;
}

std::optional<uint64_t> Value::asUnsigned() const noexcept
{
    if (auto const* const integer = std::get_if<uint64_t>(&_content))
        return *integer;
    if (auto const integer = asInteger(); integer && *integer >= 0)
        return static_cast<uint64_t>(*integer);
    return std::nullopt;
}

std::optional<double> Value::asReal() const noexcept
{
    if (auto const* const real = std::get_if<double>(&_content))
        return *real;
    if (auto const* const integer = std::get_if<int64_t>(&_content))
        return static_cast<double>(*integer);
    if (auto const* const integer = std::get_if<uint64_t>(&_content))
        return static_cast<double>(*integer);
    if (auto const* const huge = std::get_if<Huge>(&_content))
        return huge->nearest;
    return std::nullopt;
}

std::optional<std::string_view> Value::asString() const& noexcept
{
    if (auto const* const text = std::get_if<std::string>(&_content))
        return *text;
    return std::nullopt;
}

Array const* Value::asArray() const& noexcept
{
    return std::get_if<Array>(&_content);
}

Array* Value::asArray() & noexcept
{
    return std::get_if<Array>(&_content);
}

Object const* Value::asObject() const& noexcept
{
    return std::get_if<Object>(&_content);
}

Object* Value::asObject() & noexcept
{
    return std::get_if<Object>(&_content);
}

Value const& Value::operator[](std::string_view name) const& noexcept
{
    static auto const absent = Value {};
    auto const* const object = asObject();
    auto const* const member = object != nullptr ? object->find(name) : nullptr;
    return member != nullptr ? *member : absent;
}

Value& Value::childAt(Value& container, std::size_t index) noexcept
{
    if (auto* const array = std::get_if<Array>(&container._content))
        return (*array)[index];
    return std::get<Object>(container._content)._members[index].value;
}

void Value::dropLastChild(Value& container) noexcept
{
    if (auto* const array = std::get_if<Array>(&container._content))
        array->pop_back();
    else
        std::get<Object>(container._content)._members.pop_back();
}

Value Value::nextNested(Value& current) noexcept
{
    while (nests(current))
    {
        auto const last = childCount(current) - 1;
        if (last == 0)
        {
            // Only the link is left. The assignment destroys the emptied array or object.
            current = std::move(childAt(current, 0));
            continue;
        }
        if (nests(childAt(current, last)))
        {
            auto nested = std::move(childAt(current, last));
            dropLastChild(current);
            return nested;
        }
        dropLastChild(current);
    }
    return {};
}

void Value::releaseNested() noexcept
{
    // The array or object being emptied keeps the one around it in the place of its first child, so the way
    // back out needs no memory: a destructor must not allocate.
    auto current = Value {};
    auto next = std::move(*this);
    while (nests(next))
    {
        auto first = std::exchange(childAt(next, 0), std::move(current));
        current = std::move(next);
        next = nests(first) ? std::move(first) : nextNested(current);
    }
}

void Value::copyFlat(Value const& other)
{
    std::visit(
        [this]<typename Content>(Content const& content) {
            // An array or object is empty here. Its copy is never spelled, since that would recurse.
            if constexpr (std::same_as<Content, Array> || std::same_as<Content, Object>)
                _content.emplace<Content>();
            else
                _content.emplace<Content>(content);
        },
        other._content);
}

void Value::copyNested(Value const& other)
{
    struct Pending
    {
        Value const* from; ///< An array or object with something in it.
        Value* into;       ///< The null value to become its copy.
    };
    auto pending = std::vector<Pending> { { .from = &other, .into = this } };
    // The copies' places never move: each array and object reserves room for all it will hold.
    auto const copyChild = [&pending](Value const& from, Value& into) {
        into._position = from._position;
        if (nests(from))
            pending.push_back({ .from = &from, .into = &into });
        else
            into.copyFlat(from);
    };
    while (!pending.empty())
    {
        auto const [from, into] = pending.back();
        pending.pop_back();
        if (auto const* const array = std::get_if<Array>(&from->_content))
        {
            auto& copy = into->_content.emplace<Array>();
            copy.reserve(array->size());
            for (auto const& element: *array)
                copyChild(element, copy.emplace_back());
            continue;
        }
        auto const& members = std::get<Object>(from->_content)._members;
        auto& copy = into->_content.emplace<Object>()._members;
        copy.reserve(members.size());
        for (auto const& [name, value, namePosition]: members)
            copyChild(value, copy.emplace_back(name, Value {}, namePosition).value);
    }
}

bool Value::equals(Value const& left, Value const& right)
{
    if (!nests(left) || !nests(right))
        return left._content == right._content;

    struct Pending
    {
        Value const* left;  ///< An array or object with something in it.
        Value const* right; ///< The one to compare it with, which has something in it, too.
    };
    auto pending = std::vector<Pending> { { .left = &left, .right = &right } };
    // Whether two values may be equal still: arrays and objects are left for later.
    auto const mayEqual = [&pending](Value const& one, Value const& other) {
        if (!nests(one) || !nests(other))
            return one._content == other._content;
        pending.push_back({ .left = &one, .right = &other });
        return true;
    };
    while (!pending.empty())
    {
        auto const [one, other] = pending.back();
        pending.pop_back();
        if (one->kind() != other->kind())
            return false;
        if (auto const* const array = std::get_if<Array>(&one->_content))
        {
            if (!std::ranges::equal(*array, std::get<Array>(other->_content), mayEqual))
                return false;
            continue;
        }
        auto const sameMember = [&mayEqual](Member const& member, Member const& otherMember) {
            return member.name == otherMember.name && mayEqual(member.value, otherMember.value);
        };
        if (!std::ranges::equal(std::get<Object>(one->_content)._members,
                                std::get<Object>(other->_content)._members,
                                sameMember))
            return false;
    }
    return true;
}

} // namespace isoline::json
