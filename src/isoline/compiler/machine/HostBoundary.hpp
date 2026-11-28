// SPDX-License-Identifier: Apache-2.0
#pragma once

// The host-call boundary's type rule (P5 Decision "Calling conventions are rows", amendment I8), shared by
// every target: what a runtime stub or the entry trampoline may take and return, so that each target's host
// convention row describes where every argument and result goes. Only 32- and 64-bit integers and pointers
// cross, and results that are such a word or an aggregate of 64-bit words: no float, no narrow integer whose
// extension a convention leaves to one side or the other (Apple arm64's caller-extends rule), and no member
// function, whose `this` shifts Microsoft x64's hidden result pointer.

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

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

/// Whether @p Function, the type of a pointer to a runtime stub or the trampoline's host-facing entry, keeps
/// the host-call boundary's rule (ledger carry to T11): a non-member function, so that no `this` shifts its
/// hidden result pointer (Microsoft x64 member functions take it in rdx), taking only HostBoundaryArgument
/// parameters and returning a HostBoundaryResult. RuntimeStubs_test checks it of every stub (P5 Task 14).
template <typename Function>
concept HostBoundaryFunction = detail::HostBoundaryFunctionTraits<Function>::Allowed;

} // namespace isoline::compiler::machine
