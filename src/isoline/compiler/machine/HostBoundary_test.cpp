// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <utility>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::machine::HostBoundaryFunction;

namespace
{

/// Shapes of functions the host-call boundary allows or refuses.
struct TwoWords
{
    uint64_t first;
    uint64_t second;
};

struct OneDouble
{
    double value;
};

/// A member function's pointer: Microsoft x64 passes its hidden result pointer after `this`.
using MemberStub = TwoWords (TwoWords::*)(uint64_t) noexcept;

using TwoWordsStub = TwoWords (*)(void*, uint32_t) noexcept;
using StatusStub = uint32_t (*)(void*, uint64_t, int64_t) noexcept;
using OneDoubleStub = OneDouble (*)(void*) noexcept;
using ScalarDoubleStub = double (*)(void*) noexcept;
using TakesDoubleStub = uint32_t (*)(void*, double) noexcept;
using TakesByteStub = uint32_t (*)(void*, uint8_t) noexcept;

} // namespace

TEST_CASE("HostBoundary.functions")
{
    // Non-member functions of 32- and 64-bit integers and pointers, returning such a word or a struct of
    // 64-bit words: what AggregateResults::HiddenPointerBeyond describes (ledger carry to T11).
    STATIC_CHECK(HostBoundaryFunction<TwoWordsStub>);
    STATIC_CHECK(HostBoundaryFunction<StatusStub>);
    // A member function (Microsoft x64 passes its hidden pointer after `this`), a float result or argument, a
    // struct of a double (returned in rax by Microsoft x64), a narrow argument: refused.
    STATIC_CHECK_FALSE(HostBoundaryFunction<MemberStub>);
    STATIC_CHECK_FALSE(HostBoundaryFunction<OneDoubleStub>);
    STATIC_CHECK_FALSE(HostBoundaryFunction<ScalarDoubleStub>);
    STATIC_CHECK_FALSE(HostBoundaryFunction<TakesDoubleStub>);
    STATIC_CHECK_FALSE(HostBoundaryFunction<TakesByteStub>);
}

TEST_CASE("HostBoundary.wordAggregatesAtRunTime")
{
    // HostBoundaryResult's aggregate probe, at run time: two uint64_t words, and not one double.
    using isoline::compiler::machine::detail::isMadeOfWords;
    CHECK(isMadeOfWords<TwoWords>(std::make_index_sequence<2> {}));
    CHECK_FALSE(isMadeOfWords<OneDouble>(std::make_index_sequence<1> {}));
}

TEST_CASE("HostBoundary.vectorCrossesAsTwoWords")
{
    // A v128 crosses the host boundary as a RawValue cell's two words, its low 64 bits in the first (P5b
    // Decision D4), where every other number is its bits in the first word and 0 in the second, and a Ref its
    // word split in two: what generated code writes into the host scratch and the entry trampoline's cells,
    // and what the runtime reads from them (runtime::decodeValue()).
    using isoline::compiler::intermediate::Type;
    using isoline::compiler::machine::HostCellForm;
    using isoline::compiler::machine::hostCellFormOf;
    CHECK(hostCellFormOf(Type::V128) == HostCellForm::TwoWords);
    for (auto const type: { Type::I32, Type::I64, Type::F32, Type::F64 })
        CHECK(hostCellFormOf(type) == HostCellForm::LowWord);
    CHECK(hostCellFormOf(Type::Ref) == HostCellForm::ReferenceWords);
    auto const vector = isoline::runtime::V128 { .lanes = { 0x0706'0504'0302'0100, 0x0F0E'0D0C'0B0A'0908 } };
    auto const cell = isoline::runtime::encodeValue(isoline::runtime::Value { vector });
    CHECK(cell.words == std::array<uint64_t, 2> { 0x0706'0504'0302'0100, 0x0F0E'0D0C'0B0A'0908 });
    CHECK(isoline::runtime::decodeValue(cell, isoline::binary::V128) == isoline::runtime::Value { vector });
    auto const number =
        isoline::runtime::encodeValue(isoline::runtime::Value { isoline::runtime::F64 { .bits = ~0ULL } });
    CHECK(number.words[1] == 0);
    // A stub keeps word-only signatures: a v128 is passed as two uint64_t words and returned as a struct of
    // two, never as a 16-byte value of its own, which no convention row describes.
    using VectorStub = TwoWords (*)(void*, uint64_t, uint64_t) noexcept;
    using ByValueStub = uint32_t (*)(void*, isoline::runtime::V128) noexcept;
    STATIC_CHECK(HostBoundaryFunction<VectorStub>);
    STATIC_CHECK_FALSE(HostBoundaryFunction<ByValueStub>);
}
