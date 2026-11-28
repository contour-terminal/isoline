// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <utility>

#include <isoline/compiler/machine/HostBoundary.hpp>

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
