// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/ValueWords.hpp>

#include <cstdint>
#include <span>
#include <variant>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

void encodeWords(Value const& value, std::span<uint64_t, 2> words) noexcept
{
    if (auto const number = numberWord(value))
    {
        words[0] = *number;
        words[1] = 0;
        return;
    }
    // Not a number: a vector, or otherwise a reference.
    if (auto const* vector = std::get_if<V128>(&value))
    {
        words[0] = vector->lanes[0];
        words[1] = vector->lanes[1];
        return;
    }
    // A null as its hierarchy's bottom, the one form every engine stores (normalizedNull()). A null naming a
    // concrete type needs its composite kind to find that bottom, so it is normalized where a value enters,
    // never here (checked).
    auto const& given = std::get<Ref>(value);
    auto const reference = given.kind == RefKind::Null ? nullReference(given.heap) : given;
    words[0] = referenceTagWord(reference);
    words[1] = reference.address;
}

Value decodeWords(binary::ValueType const& type, std::span<uint64_t const, 2> words) noexcept
{
    if (auto number = numberOf(type.kind, words[0]))
        return *std::move(number);
    if (type.kind == binary::ValueKind::V128)
        return V128 { .lanes = { words[0], words[1] } };
    // Every engine stores a null as its hierarchy's bottom (encodeWords() writes it so): a null that names
    // anything else was stored past the one normalizing point, a bug this refuses to repair.
    auto const reference = referenceOfWords(words[0], words[1]);
    ISOLINE_PRECONDITION(isStoredForm(reference));
    return reference;
}

} // namespace isoline::runtime
