// SPDX-License-Identifier: Apache-2.0
#pragma once

// The host-call boundary's type rule (P5 Decision "Calling conventions are rows", amendment I8), shared by
// every target: what a runtime stub or the entry trampoline may take and return, so that each target's host
// convention row describes where every argument and result goes. Only 32- and 64-bit integers and pointers
// cross, and results that are such a word or an aggregate of 64-bit words: no float, no narrow integer whose
// extension a convention leaves to one side or the other (Apple arm64's caller-extends rule), and no member
// function, whose `this` shifts Microsoft x64's hidden result pointer.

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include <isoline/compiler/intermediate/Operation.hpp>

namespace isoline::compiler::machine
{

/// Whether @p T may cross the host-call boundary as a parameter (P5 Decision "Calling conventions are rows",
/// amendment I8): a 32- or 64-bit integer, or a pointer.
template <typename T>
concept HostBoundaryArgument = std::is_pointer_v<T> || std::same_as<T, uint32_t> || std::same_as<T, int32_t>
                               || std::same_as<T, uint64_t> || std::same_as<T, int64_t>;

namespace detail
{
    /// Whether @p T is an aggregate initialized from exactly sizeof...(Words) uint64_t words without a
    /// narrowing conversion: a struct whose members are all uint64_t (a double, a narrower integer or a
    /// pointer member makes the braced initialization ill-formed).
    template <typename T, std::size_t... Words>
    constexpr bool isMadeOfWords(std::index_sequence<Words...> /*words*/) noexcept
    {
        return requires(uint64_t word) { T { (static_cast<void>(Words), word)... }; };
    }
} // namespace detail

/// Whether @p T may be what a runtime stub or the trampoline returns: a 32- or 64-bit integer, a pointer, or
/// a trivially copyable aggregate of uint64_t words (so AggregateResults::HiddenPointerBeyond describes where
/// it goes). A floating-point value or a struct holding one is no such word: Microsoft x64 returns a struct
/// of one double in rax, a scalar double in xmm0.
template <typename T>
concept HostBoundaryResult =
    HostBoundaryArgument<T>
    || (std::is_class_v<T> && std::is_aggregate_v<T> && std::is_trivially_copyable_v<T> && sizeof(T) % 8 == 0
        && detail::isMadeOfWords<T>(std::make_index_sequence<sizeof(T) / 8> {}));

namespace detail
{
    template <typename Function>
    struct HostBoundaryFunctionTraits
    {
        static constexpr bool Allowed = false;
    };

    template <typename Result, typename... Parameters>
    struct HostBoundaryFunctionTraits<Result (*)(Parameters...) noexcept>
    {
        static constexpr bool Allowed =
            HostBoundaryResult<Result> && (HostBoundaryArgument<Parameters> && ...);
    };

    template <typename Result, typename... Parameters>
    struct HostBoundaryFunctionTraits<Result (*)(Parameters...)>
    {
        static constexpr bool Allowed =
            HostBoundaryResult<Result> && (HostBoundaryArgument<Parameters> && ...);
    };
} // namespace detail

/// How a value fills the RawValue cell it crosses the host boundary in (runtime::encodeWords()): the host
/// scratch a CallHost marshals through, the entry trampoline's argument and result cells. Every target writes
/// and reads a cell by its type's row (HostCellTable), as the runtime decodes it (runtime::decodeValue()).
enum class HostCellForm : uint8_t
{
    LowWord,        ///< Its bits in the first word, zero-extended, and 0 in the second: a number.
    ReferenceWords, ///< Its RefWord split: {kind | heap.kind << 8, address} (refWordToCell()).
    /// Its 128 bits, the low 64 in the first word and the high 64 in the second (runtime::V128::lanes): a
    /// v128, one 16-byte move on a little-endian host (P5b Decision D4). Stubs stay word-only: a stub that
    /// takes a v128 takes its two words, and one that returns it a struct of two.
    TwoWords,
};

/// One IR type's cell form.
struct HostCellRow
{
    intermediate::Type type; ///< The type; equal to the row's index.
    HostCellForm form;       ///< How a value of it fills a cell.
};

/// Every IR type's cell form, in Type order. A Pointer never crosses as a WebAssembly value; its row is a
/// word's, as the trampoline passes the execution state and the context.
inline constexpr auto HostCellTable = std::to_array<HostCellRow>({
    { .type = intermediate::Type::I32, .form = HostCellForm::LowWord },
    { .type = intermediate::Type::I64, .form = HostCellForm::LowWord },
    { .type = intermediate::Type::F32, .form = HostCellForm::LowWord },
    { .type = intermediate::Type::F64, .form = HostCellForm::LowWord },
    { .type = intermediate::Type::Ref, .form = HostCellForm::ReferenceWords },
    { .type = intermediate::Type::Pointer, .form = HostCellForm::LowWord },
    { .type = intermediate::Type::V128, .form = HostCellForm::TwoWords },
});

static_assert(HostCellTable.size() == std::to_underlying(intermediate::LastType) + 1
                  && intermediate::detail::isInEnumeratorOrder(HostCellTable,
                                                               [](HostCellRow const& row) {
                                                                   return row.type;
                                                               }),
              "HostCellTable must hold one row per Type, at the index of its enumerator");

/// How a value of @p type fills a RawValue cell at the host boundary.
/// @param type The value's type.
/// @return Its HostCellTable row's form.
[[nodiscard]] constexpr HostCellForm hostCellFormOf(intermediate::Type type) noexcept
{
    return HostCellTable[std::to_underlying(type)].form;
}

/// Whether @p Function, the type of a pointer to a runtime stub or the trampoline's host-facing entry, keeps
/// the host-call boundary's rule (ledger carry to T11): a non-member function, so that no `this` shifts its
/// hidden result pointer (Microsoft x64 member functions take it in rdx), taking only HostBoundaryArgument
/// parameters and returning a HostBoundaryResult. RuntimeStubs_test checks it of every stub (P5 Task 14).
template <typename Function>
concept HostBoundaryFunction = detail::HostBoundaryFunctionTraits<Function>::Allowed;

} // namespace isoline::compiler::machine
