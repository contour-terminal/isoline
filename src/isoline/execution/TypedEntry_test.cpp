// SPDX-License-Identifier: Apache-2.0
// The typed entries (compiler::TypedEntryRecord) as a host calls them: generated code reached through a
// pointer of the entry's own C type. compiler::TypedEntry's layout is TypedEntryLayout_test.cpp's.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SentinelThunk.hpp>
#include <isoline/execution/testing/TypedEntryCalls.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::PendingKind;
using isoline::compiler::TypedEntryRecord;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::typedEntryConfig;
using isoline::execution::testing::typedEntryOf;
using isoline::execution::testing::withTypedEntryRecord;
using isoline::runtime::RawValue;
using isoline::runtime::V128;

namespace
{

/// A C++ type a typed entry takes or returns, and the WebAssembly type it stands for.
template <typename T>
struct Crossing;

template <>
struct Crossing<uint32_t>
{
    using Host = uint64_t;
    static constexpr auto Name = std::string_view { "i32" };
    /// Garbage above the value's bits: the entry, or the function, must not read it.
    static Host toHost(uint32_t const& value) { return 0xdead'beef'0000'0000ULL | value; }
    static uint32_t fromHost(Host value) { return static_cast<uint32_t>(value); }
    static uint32_t sample(std::size_t index)
    {
        return 0x8000'0001U + (static_cast<uint32_t>(index) * 0x0101'0101U);
    }
};

template <>
struct Crossing<uint64_t>
{
    using Host = uint64_t;
    static constexpr auto Name = std::string_view { "i64" };
    static Host toHost(uint64_t const& value) { return value; }
    static uint64_t fromHost(Host value) { return value; }
    static uint64_t sample(std::size_t index)
    {
        return 0x8123'4567'89ab'cdefULL + (index * 0x0101'0101'0101ULL);
    }
};

template <>
struct Crossing<float>
{
    using Host = double;
    static constexpr auto Name = std::string_view { "f32" };
    static Host toHost(float const& value)
    {
        return std::bit_cast<double>(0xdead'beef'0000'0000ULL | std::bit_cast<uint32_t>(value));
    }
    static float fromHost(Host value)
    {
        return std::bit_cast<float>(static_cast<uint32_t>(std::bit_cast<uint64_t>(value)));
    }
    static float sample(std::size_t index) { return -1.5F - static_cast<float>(index); }
};

template <>
struct Crossing<double>
{
    using Host = double;
    static constexpr auto Name = std::string_view { "f64" };
    static Host toHost(double const& value) { return value; }
    static double fromHost(Host value) { return value; }
    static double sample(std::size_t index) { return 2.25 + static_cast<double>(index); }
};

template <>
struct Crossing<V128>
{
    using Host = void const*;
    static constexpr auto Name = std::string_view { "v128" };
    static Host toHost(V128 const& value) { return &value; }
    static V128 sample(std::size_t index)
    {
        return V128 { .lanes = { 0x1111'2222'3333'4444ULL + index, 0x9999'aaaa'bbbb'ccccULL - index } };
    }
};

/// What a result cell holds for @p value.
template <typename T>
[[nodiscard]] RawValue cellOf(T const& value)
{
    if constexpr (std::is_same_v<T, V128>)
        return std::bit_cast<RawValue>(value.lanes);
    else if constexpr (sizeof(T) == 4)
        return std::bit_cast<RawValue>(std::array<uint64_t, 2> { std::bit_cast<uint32_t>(value), 0 });
    else
        return std::bit_cast<RawValue>(std::array<uint64_t, 2> { std::bit_cast<uint64_t>(value), 0 });
}

/// The types of a signature.
template <typename... Ts>
struct Types
{
};

/// Calls a function of @p Parameters that returns the parameters at @p Picks, in that order, and checks each
/// result against the sample passed at its place. The function calls another of its own type first, so that
/// its parameters cross a call.
template <std::size_t... Picks, typename... Parameters>
void checkSignature(Types<Parameters...> /*parameters*/, std::index_sequence<Picks...> /*picks*/)
{
    using All = std::tuple<Parameters...>;
    auto parameters = std::string {};
    ((parameters += std::format(" {}", Crossing<Parameters>::Name)), ...);
    auto results = std::string {};
    ((results += std::format(" {}", Crossing<std::tuple_element_t<Picks, All>>::Name)), ...);
    auto gets = std::string {};
    for (auto const index: std::views::iota(std::size_t { 0 }, sizeof...(Parameters)))
        gets += std::format(" local.get {}", index);
    auto picked = std::string {};
    ((picked += std::format(" local.get {}", Picks)), ...);
    auto drops = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, sizeof...(Picks)))
        drops += " drop";
    auto const text = std::format("(module (type $t (func (param{0}) (result{1})))\n"
                                  " (func $inner (type $t){2})\n"
                                  " (func (type $t){3} call $inner{4}{2}))",
                                  parameters,
                                  results,
                                  picked,
                                  gets,
                                  drops);
    CAPTURE(text);
    auto const instance = CompiledInstance::create(moduleOf(text), typedEntryConfig());
    REQUIRE(instance.has_value());
    auto const* const address = typedEntryOf(**instance, 1);
    REQUIRE(address != nullptr);
    CHECK(address == typedEntryOf(**instance, 0)); // one per type
    auto const samples = [&]<std::size_t... Indices>(std::index_sequence<Indices...>) {
        return All { Crossing<Parameters>::sample(Indices)... };
    }(std::index_sequence_for<Parameters...> {});
    auto cells = std::array<RawValue, std::max(sizeof...(Picks), std::size_t { 1 })> {};
    withTypedEntryRecord(**instance, 1, cells, [&](TypedEntryRecord const& record, auto const& state) {
        auto const callAs = [&]<typename Result>(std::type_identity<Result>) {
            using Entry =
                Result (*)(TypedEntryRecord const*, typename Crossing<Parameters>::Host...) noexcept;
            auto const entry = reinterpret_cast<Entry>(reinterpret_cast<std::uintptr_t>(address));
            return [&]<std::size_t... Indices>(std::index_sequence<Indices...>) {
                return entry(&record, Crossing<Parameters>::toHost(std::get<Indices>(samples))...);
            }(std::index_sequence_for<Parameters...> {});
        };
        if constexpr (sizeof...(Picks) == 0)
        {
            callAs(std::type_identity<void> {});
            CHECK(state.pending.kind == PendingKind::None);
        }
        else
        {
            constexpr auto First = std::array { Picks... }.front();
            using Result = std::tuple_element_t<First, All>;
            if constexpr (sizeof...(Picks) == 1 && !std::is_same_v<Result, V128>)
            {
                auto const result = callAs(std::type_identity<typename Crossing<Result>::Host> {});
                CHECK(state.pending.kind == PendingKind::None);
                CHECK(cellOf(Crossing<Result>::fromHost(result)) == cellOf(std::get<First>(samples)));
            }
            else
            {
                callAs(std::type_identity<void> {});
                CHECK(state.pending.kind == PendingKind::None);
                CHECK(cells == std::array { cellOf(std::get<Picks>(samples))... });
            }
        }
    });
}

} // namespace

TEST_CASE("TypedEntry.passesEachTypeAloneAndBack")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    checkSignature(Types<uint32_t> {}, std::index_sequence<0> {});
    checkSignature(Types<uint64_t> {}, std::index_sequence<0> {});
    checkSignature(Types<float> {}, std::index_sequence<0> {});
    checkSignature(Types<double> {}, std::index_sequence<0> {});
    checkSignature(Types<V128> {}, std::index_sequence<0> {});
    checkSignature(Types<> {}, std::index_sequence<> {});
    checkSignature(Types<uint32_t, double> {}, std::index_sequence<> {});
}

TEST_CASE("TypedEntry.passesMoreArgumentsThanRegisters")
{
    // Past each convention's registers, of either class and of both: System V's six and eight, AAPCS64's
    // eight and eight, Microsoft x64's four shared. The last argument is the one returned, then the first.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    using I = uint64_t;
    using J = uint32_t;
    using D = double;
    using F = float;
    checkSignature(Types<I, I, I, I, I> {}, std::index_sequence<4> {});
    checkSignature(Types<I, I, I, I, I, I> {}, std::index_sequence<5> {});
    checkSignature(Types<J, I, J, I, J, I, J, I, J> {}, std::index_sequence<8> {});
    checkSignature(Types<I, J, I, J, I, J, I, J, I, J, I, J> {}, std::index_sequence<0> {});
    checkSignature(Types<D, F, D, F, D, F, D, F, D, F> {}, std::index_sequence<9> {});
    checkSignature(Types<J, F, I, D, J, F, I, D, J, F, I, D, J, F, I, D, J, F, I, D> {},
                   std::index_sequence<19> {});
    checkSignature(Types<J, F, I, D, J, F, I, D, J, F, I, D, J, F, I, D, J, F, I, D> {},
                   std::index_sequence<16> {});
    checkSignature(Types<J, V128, I, V128, D, V128, V128, F, V128, V128, V128, V128, V128, I> {},
                   std::index_sequence<12> {});
}

TEST_CASE("TypedEntry.returnsSeveralResultsInCells")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    using I = uint64_t;
    using J = uint32_t;
    using D = double;
    using F = float;
    checkSignature(Types<J, I> {}, std::index_sequence<1, 0> {});
    checkSignature(Types<F, D> {}, std::index_sequence<1, 0> {});
    checkSignature(Types<J, F, I, D> {}, std::index_sequence<3, 2, 1, 0> {});
    checkSignature(Types<I, V128, F> {}, std::index_sequence<2, 1, 0, 1> {});
    checkSignature(Types<J, F, I, D, V128, J, F, I, D, V128, J, F, I, D> {},
                   std::index_sequence<13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0> {});
}

TEST_CASE("TypedEntry.keepsTheHostsRegistersOnAReturnAndOnATrap")
{
    // All 128 bits of an XMM one. The thunk is x86-64's; Arm64Executed.typedEntriesKeepTheHostsRegisters is
    // arm64's.
    if (!hostRunsCompiledCode()
        || !isoline::execution::testing::hostRuns(isoline::compiler::machine::Architecture::X64))
        SKIP("the sentinel thunk is x86-64 code");
    isoline::execution::testing::checkTypedEntryKeepsRegisters<isoline::execution::testing::SentinelThunk>();
}

TEST_CASE("TypedEntry.aReferenceOrAWideSignatureHasNone")
{
    // A reference is checked against its store, which no entry does; and a signature whose area passes
    // TypedEntryAreaLimit is refused before anything is laid out. Both leave the adapter as the way in.
    auto wide =
        std::string { "(module (func (param externref)) (func (result funcref) ref.null func) (func (param" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 400))
        wide += " i64";
    wide += ")) (func (param i32)))";
    auto const code = isoline::execution::testing::compileModule(*moduleOf(wide), typedEntryConfig());
    REQUIRE(code.has_value());
    auto const& offsets = (*code)->compiled().typedEntryOffsets;
    REQUIRE(offsets.size() == 4);
    CHECK(offsets[0] == 0);
    CHECK(offsets[1] == 0);
    CHECK(offsets[2] == 0);
    CHECK(offsets[3] != 0);
    CHECK((*code)->compiled().callTargets
          == std::vector { (*code)->compiled().trampolineOffset, offsets[3] });
}

TEST_CASE("TypedEntry.trapsAndReturnsUnderEitherShadowStackSave")
{
    // x86-64's entries read the shadow-stack pointer only where the state says Read: a trap 300 frames deep
    // leaves through the trap exit, whose unwind pops what the slot says (nothing for the 0 a Skipped entry
    // stores), and the next call returns. Skipped only where the process runs on no shadow stack, as an
    // executor sets it (execution::shadowStackSaveOf()): on one, its trap exit would leave the shadow stack
    // unbalanced, which ends the process at the next ret.
    if (!hostRunsCompiledCode()
        || !isoline::execution::testing::hostRuns(isoline::compiler::machine::Architecture::X64))
        SKIP("the shadow-stack save is x86-64's");
    auto const instance = CompiledInstance::create(moduleOf(R"((module
  (func $deep (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $deep (i32.sub (local.get 0) (i32.const 1))))
      (else unreachable)))
  (func (export "run") (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $deep (local.get 0)))
      (else (i32.const 7))))))"),
                                                   typedEntryConfig());
    REQUIRE(instance.has_value());
    auto saves = std::vector { isoline::compiler::ShadowStackSave::Read };
    if (isoline::platform::makeSystemShadowStackStatus()->enforcement()
        == isoline::platform::ShadowStackEnforcement::Off)
        saves.push_back(isoline::compiler::ShadowStackSave::Skipped);
    using Entry = uint64_t (*)(TypedEntryRecord const*, uint64_t);
    auto const entry = reinterpret_cast<Entry>(reinterpret_cast<std::uintptr_t>(typedEntryOf(**instance, 1)));
    REQUIRE(entry != nullptr);
    for (auto const save: saves)
    {
        CAPTURE(std::to_underlying(save));
        withTypedEntryRecord(**instance, 1, {}, [&](TypedEntryRecord const& record, auto& state) {
            state.shadowStackSave = save;
            static_cast<void>(entry(&record, 300));
            CHECK(state.pending.kind == PendingKind::Trap);
        });
        withTypedEntryRecord(**instance, 1, {}, [&](TypedEntryRecord const& record, auto& state) {
            state.shadowStackSave = save;
            CHECK(entry(&record, 0) == 7);
            CHECK(state.pending.kind == PendingKind::None);
        });
    }
}

TEST_CASE("TypedEntry.aTrapNamesItsIndexAlone")
{
    // An i32 argument's register may hold garbage above its bits (Crossing<uint32_t>::toHost()): a
    // call_indirect through a null element, or past the table's end, names the i32, not the register (#576).
    // An i64 table's index is named whole.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto const instance = CompiledInstance::create(moduleOf(R"((module
  (type $n (func (result i32)))
  (table $t 4 funcref) (table $u i64 4 funcref)
  (func (export "call") (param i32) (result i32) (call_indirect $t (type $n) (local.get 0)))
  (func (export "tail") (param i32) (result i32) (return_call_indirect $t (type $n) (local.get 0)))
  (func (export "call64") (param i64) (result i32) (call_indirect $u (type $n) (local.get 0)))
  (func (export "tail64") (param i64) (result i32) (return_call_indirect $u (type $n) (local.get 0)))))"),
                                                   typedEntryConfig());
    REQUIRE(instance.has_value());
    using isoline::runtime::TrapCode;
    using Entry = uint64_t (*)(TypedEntryRecord const*, uint64_t);
    struct Row
    {
        uint32_t codeIndex;
        uint64_t argument; ///< The register the entry is given.
        TrapCode code;
        uint64_t subject;
    };
    for (auto const& row: std::to_array<Row>({
             { 0, 0xDEAD'BEEF'0000'0002, TrapCode::UninitializedElement, 2 },
             { 1, 0xDEAD'BEEF'0000'0002, TrapCode::UninitializedElement, 2 },
             { 0, 0xDEAD'BEEF'0000'0007, TrapCode::UndefinedElement, 7 },
             { 1, 0xDEAD'BEEF'0000'0007, TrapCode::UndefinedElement, 7 },
             { 2, 2, TrapCode::UninitializedElement, 2 },
             { 3, 2, TrapCode::UninitializedElement, 2 },
             { 2, 0xDEAD'BEEF'0000'0002, TrapCode::UndefinedElement, 0xDEAD'BEEF'0000'0002 },
             { 3, 0xDEAD'BEEF'0000'0002, TrapCode::UndefinedElement, 0xDEAD'BEEF'0000'0002 },
         }))
    {
        CAPTURE(row.codeIndex, row.argument);
        auto const entry = reinterpret_cast<Entry>(
            reinterpret_cast<std::uintptr_t>(typedEntryOf(**instance, row.codeIndex)));
        REQUIRE(entry != nullptr);
        withTypedEntryRecord(**instance, row.codeIndex, {}, [&](TypedEntryRecord const& record, auto& state) {
            static_cast<void>(entry(&record, row.argument));
            CHECK(state.pending.kind == PendingKind::Trap);
            CHECK(state.pending.code == row.code);
            CHECK(state.pending.subjectBits == row.subject);
        });
    }
}
