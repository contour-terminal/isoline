// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include <isoline/binary/Encodings.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/text/SExpression.hpp>
#include <isoline/text/TextError.hpp>

namespace isoline::text
{

/// Every keyword of the text format that names no instruction, sorted: the pinned reference lexer's keyword
/// cases (`interpreter/text/lexer.mll`) that are no opcode's text, GC's type syntax, reference types, heap
/// types and script results among them, with custom-page-sizes' `pagesize`, and the threads proposal's
/// `shared` and the `thread` and `wait` of its scripts. With opcodeNamed() it is the vocabulary that tells a
/// misplaced keyword from an unknown one; isKnownKeyword() adds the component model's.
inline constexpr auto Keywords = std::to_array<std::string_view>({
    "any",
    "anyref",
    "array",
    "arrayref",
    "assert_exception",
    "assert_exhaustion",
    "assert_invalid",
    "assert_invalid_custom",
    "assert_malformed",
    "assert_malformed_custom",
    "assert_return",
    "assert_trap",
    "assert_unlinkable",
    "binary",
    "catch",
    "catch_all",
    "catch_all_ref",
    "catch_ref",
    "data",
    "declare",
    "definition",
    "either",
    "elem",
    "else",
    "end",
    "eq",
    "eqref",
    "exn",
    "exnref",
    "export",
    "extern",
    "externref",
    "f32",
    "f32x4",
    "f64",
    "f64x2",
    "field",
    "final",
    "func",
    "funcref",
    "get",
    "global",
    "i16",
    "i16x8",
    "i31",
    "i31ref",
    "i32",
    "i32x4",
    "i64",
    "i64x2",
    "i8",
    "i8x16",
    "import",
    "input",
    "instance",
    "invoke",
    "item",
    "local",
    "memory",
    "module",
    "mut",
    "nan:arithmetic",
    "nan:canonical",
    "noexn",
    "noextern",
    "nofunc",
    "none",
    "null",
    "nullexnref",
    "nullexternref",
    "nullfuncref",
    "nullref",
    "offset",
    "output",
    "pagesize",
    "param",
    "quote",
    "rec",
    "ref",
    "ref.array",
    "ref.exn",
    "ref.extern",
    "ref.host",
    "ref.struct",
    "register",
    "result",
    "script",
    "shared",
    "start",
    "struct",
    "structref",
    "sub",
    "table",
    "tag",
    "then",
    "thread",
    "type",
    "v128",
    "wait",
});

static_assert(std::ranges::is_sorted(Keywords) && std::ranges::adjacent_find(Keywords) == Keywords.end(),
              "Keywords must be sorted and hold each keyword once, as isKnownKeyword searches it");

/// One keyword that spells a value type by itself.
struct ValueTypeKeyword
{
    std::string_view keyword; ///< The keyword.
    binary::ValueType type;   ///< The type it spells.
};

/// Every value type a keyword spells: the number and vector types, and the abbreviated reference
/// types (spec §6.4.2). The writer spells a type by its row, if it has one.
inline constexpr auto ValueTypeKeywords = std::to_array<ValueTypeKeyword>({
    { .keyword = "i32", .type = binary::I32 },
    { .keyword = "i64", .type = binary::I64 },
    { .keyword = "f32", .type = binary::F32 },
    { .keyword = "f64", .type = binary::F64 },
    { .keyword = "v128", .type = binary::V128 },
    { .keyword = "funcref", .type = binary::FuncRef },
    { .keyword = "externref", .type = binary::ExternRef },
    { .keyword = "exnref", .type = binary::ExnRef },
    { .keyword = "nullexnref", .type = binary::NullExnRef },
    { .keyword = "anyref", .type = binary::nullableReferenceTo(binary::AbstractHeapType::Any) },
    { .keyword = "eqref", .type = binary::nullableReferenceTo(binary::AbstractHeapType::Eq) },
    { .keyword = "i31ref", .type = binary::nullableReferenceTo(binary::AbstractHeapType::I31) },
    { .keyword = "structref", .type = binary::nullableReferenceTo(binary::AbstractHeapType::Struct) },
    { .keyword = "arrayref", .type = binary::nullableReferenceTo(binary::AbstractHeapType::Array) },
    { .keyword = "nullref", .type = binary::nullableReferenceTo(binary::AbstractHeapType::None) },
    { .keyword = "nullfuncref", .type = binary::nullableReferenceTo(binary::AbstractHeapType::NoFunc) },
    { .keyword = "nullexternref", .type = binary::nullableReferenceTo(binary::AbstractHeapType::NoExtern) },
});

static_assert(meta::firstRepeatedKey(ValueTypeKeywords, &ValueTypeKeyword::keyword) == meta::NoRepeatedKey,
              "ValueTypeKeywords must hold each keyword once, as the reader takes the first row it names");
static_assert(
    meta::firstRepeatedKey(ValueTypeKeywords, &ValueTypeKeyword::type) == meta::NoRepeatedKey,
    "ValueTypeKeywords must hold each type once, as the writer spells a type by the first row that holds it");

/// One keyword that spells a packed storage type of a struct field or an array element.
struct PackedTypeKeyword
{
    std::string_view keyword;  ///< The keyword.
    binary::PackedType packed; ///< The packed type it spells.
};

/// Every packed type, by its keyword.
inline constexpr auto PackedTypeKeywords = std::to_array<PackedTypeKeyword>({
    { .keyword = "i8", .packed = binary::PackedType::I8 },
    { .keyword = "i16", .packed = binary::PackedType::I16 },
});

static_assert(PackedTypeKeywords.size() == static_cast<std::size_t>(binary::PackedType::I16),
              "PackedTypeKeywords must hold one row per packed type, every PackedType but None");

/// One keyword that spells an abstract heap type.
struct HeapTypeKeyword
{
    std::string_view keyword;      ///< The keyword.
    binary::AbstractHeapType heap; ///< The heap type it spells.
};

/// Every abstract heap type a keyword spells: the writer spells every heap the decoder reads with its
/// row, GC's among them.
inline constexpr auto HeapTypeKeywords = std::to_array<HeapTypeKeyword>({
    { .keyword = "func", .heap = binary::AbstractHeapType::Func },
    { .keyword = "extern", .heap = binary::AbstractHeapType::Extern },
    { .keyword = "exn", .heap = binary::AbstractHeapType::Exn },
    { .keyword = "noexn", .heap = binary::AbstractHeapType::NoExn },
    { .keyword = "any", .heap = binary::AbstractHeapType::Any },
    { .keyword = "eq", .heap = binary::AbstractHeapType::Eq },
    { .keyword = "i31", .heap = binary::AbstractHeapType::I31 },
    { .keyword = "struct", .heap = binary::AbstractHeapType::Struct },
    { .keyword = "array", .heap = binary::AbstractHeapType::Array },
    { .keyword = "none", .heap = binary::AbstractHeapType::None },
    { .keyword = "noextern", .heap = binary::AbstractHeapType::NoExtern },
    { .keyword = "nofunc", .heap = binary::AbstractHeapType::NoFunc },
});

static_assert(meta::firstRepeatedKey(HeapTypeKeywords, &HeapTypeKeyword::keyword) == meta::NoRepeatedKey,
              "HeapTypeKeywords must hold each keyword once, as the reader takes the first row it names");
static_assert(meta::firstRepeatedKey(HeapTypeKeywords, &HeapTypeKeyword::heap) == meta::NoRepeatedKey,
              "HeapTypeKeywords must hold each heap type once, as the writer spells a heap type by the first "
              "row that holds it");

/// One keyword that spells an address type.
struct AddressTypeKeyword
{
    std::string_view keyword; ///< The keyword.
    binary::AddressType type; ///< The address type it spells.
};

/// Every address type a memory or table type may start with (memory64, table64).
inline constexpr auto AddressTypeKeywords = std::to_array<AddressTypeKeyword>({
    { .keyword = "i32", .type = binary::AddressType::I32 },
    { .keyword = "i64", .type = binary::AddressType::I64 },
});

static_assert(meta::firstRepeatedKey(AddressTypeKeywords, &AddressTypeKeyword::keyword)
                  == meta::NoRepeatedKey,
              "AddressTypeKeywords must hold each keyword once, as the reader takes the first row it names");

/// Whether a keyword is part of the text format's vocabulary.
/// @param text The keyword.
/// @return Whether it is a row of Keywords, a keyword of component text, or an instruction's name
///         (opcodeNamed()).
[[nodiscard]] bool isKnownKeyword(std::string_view text) noexcept;

/// The error a node is refused with where the grammar does not admit it, as the reference reports it.
///
/// The reference lexer refuses a keyword outside its vocabulary, and every reserved token, as an
/// unknown operator wherever it appears; its parser refuses every other token where its grammar does
/// not admit it as an unexpected token. Every place the reader refuses an atom reports through this.
/// @param tree The tree @p node belongs to.
/// @param node The refused node.
/// @return UnknownOperator with the token's text when @p node is a Reserved atom, or a Keyword atom
///         that is no number, no `offset=`/`align=` and no known keyword (isKnownKeyword()); else
///         UnexpectedToken. Either at the node's position.
[[nodiscard]] TextError unexpectedKeyword(SExpressionTree const& tree, NodeId node);

} // namespace isoline::text
