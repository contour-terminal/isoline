// SPDX-License-Identifier: Apache-2.0
#pragma once

// How C++ types stand for WebAssembly values: shared by typed calls into the guest (api::TypedCall,
// docs/design/typed-host-calls.md) and typed host functions (TypedHostFunction.hpp,
// docs/design/typed-host-functions.md).

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <type_traits>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>

// Whether a typed host function's thunk takes and returns V128s as native vectors, in vector registers
// (docs/design/typed-host-functions.md): arm64's, whose compiler passes them so on every ABI it runs, and
// x86-64's under System V; Microsoft x64 passes a vector by reference, so its thunks take two words.
#if defined(__aarch64__) || defined(_M_ARM64)
    #include <arm_neon.h>
    #define ISOLINE_TYPED_HOST_NATIVE_VECTORS 1
#elif defined(__x86_64__) && !defined(_WIN32)
    #include <emmintrin.h>
    #define ISOLINE_TYPED_HOST_NATIVE_VECTORS 1
#else
    #define ISOLINE_TYPED_HOST_NATIVE_VECTORS 0
#endif

namespace isoline::runtime::typed
{

/// How the C++ type @p T stands for a WebAssembly type: whether it matches one, how a value of it crosses
/// the checked path (a Value) and the fast one (the C type a typed entry takes,
/// compiler::typedEntryArgumentOf()). Undefined for a type that stands for none.
template <typename T>
struct TypedValue;

/// The numbers: @p Number is the Value alternative, whose bits are @p T's.
template <typename T, typename Number, binary::ValueKind Kind>
struct TypedNumber
{
    using Bits = decltype(Number::bits);
    static_assert(sizeof(T) == sizeof(Bits));

    /// What a typed entry takes it as: a word of its register class.
    using Host = std::conditional_t<std::is_floating_point_v<T>, double, uint64_t>;

    [[nodiscard]] static bool matches(binary::ValueType const& type) noexcept { return type.kind == Kind; }
    [[nodiscard]] static Value toValue(T value) noexcept
    {
        return Number { .bits = std::bit_cast<Bits>(value) };
    }
    [[nodiscard]] static T fromValue(Value const& value) noexcept
    {
        return std::bit_cast<T>(std::get<Number>(value).bits);
    }
    [[nodiscard]] static Host toHost(T const& value) noexcept
    {
        return std::bit_cast<Host>(uint64_t { std::bit_cast<Bits>(value) });
    }
    [[nodiscard]] static T fromHost(Host value) noexcept
    {
        return std::bit_cast<T>(static_cast<Bits>(std::bit_cast<uint64_t>(value)));
    }
    [[nodiscard]] static T fromCell(runtime::RawValue const& cell) noexcept
    {
        return std::bit_cast<T>(static_cast<Bits>(std::bit_cast<std::array<uint64_t, 2>>(cell)[0]));
    }

    /// The 64-bit words a typed host function's thunk takes it as: its bits, zero-extended.
    static constexpr auto Words = std::size_t { 1 };
    [[nodiscard]] static T fromWords(uint64_t const* words) noexcept
    {
        return std::bit_cast<T>(static_cast<Bits>(words[0]));
    }
    [[nodiscard]] static uint64_t toWord(T value) noexcept { return uint64_t { std::bit_cast<Bits>(value) }; }
    [[nodiscard]] static runtime::RawValue toCell(T value) noexcept
    {
        return std::bit_cast<runtime::RawValue>(std::array<uint64_t, 2> { toWord(value), 0 });
    }
};

template <>
struct TypedValue<int32_t>: TypedNumber<int32_t, I32, binary::ValueKind::I32>
{
};
template <>
struct TypedValue<uint32_t>: TypedNumber<uint32_t, I32, binary::ValueKind::I32>
{
};
template <>
struct TypedValue<int64_t>: TypedNumber<int64_t, I64, binary::ValueKind::I64>
{
};
template <>
struct TypedValue<uint64_t>: TypedNumber<uint64_t, I64, binary::ValueKind::I64>
{
};
template <>
struct TypedValue<float>: TypedNumber<float, F32, binary::ValueKind::F32>
{
};
template <>
struct TypedValue<double>: TypedNumber<double, F64, binary::ValueKind::F64>
{
};

template <>
struct TypedValue<V128>
{
    using Host = void const*;

    [[nodiscard]] static bool matches(binary::ValueType const& type) noexcept
    {
        return type.kind == binary::ValueKind::V128;
    }
    [[nodiscard]] static Value toValue(V128 const& value) noexcept { return value; }
    [[nodiscard]] static V128 fromValue(Value const& value) noexcept { return std::get<V128>(value); }
    [[nodiscard]] static Host toHost(V128 const& value) noexcept { return &value; }
    [[nodiscard]] static V128 fromCell(runtime::RawValue const& cell) noexcept
    {
        return V128 { .lanes = std::bit_cast<std::array<uint64_t, 2>>(cell) };
    }

    /// Two words, the low 64 bits first.
    static constexpr auto Words = std::size_t { 2 };
    [[nodiscard]] static V128 fromWords(uint64_t const* words) noexcept
    {
        return V128 { .lanes = { words[0], words[1] } };
    }
    [[nodiscard]] static runtime::RawValue toCell(V128 const& value) noexcept
    {
        return std::bit_cast<runtime::RawValue>(value.lanes);
    }
};

/// A reference of any type: each value passed is checked against its parameter's type and its store, so a
/// signature with one takes the checked path alone.
template <>
struct TypedValue<Ref>
{
    [[nodiscard]] static bool matches(binary::ValueType const& type) noexcept
    {
        return type.kind == binary::ValueKind::Ref;
    }
    [[nodiscard]] static Value toValue(Ref const& value) noexcept { return value; }
    [[nodiscard]] static Ref fromValue(Value const& value) noexcept { return std::get<Ref>(value); }
};

/// The results of @p R as a list: none for void, a tuple's elements, else the one.
template <typename R>
struct TypedResults
{
    using List = std::tuple<R>;
};
template <>
struct TypedResults<void>
{
    using List = std::tuple<>;
};
template <typename... Rs>
struct TypedResults<std::tuple<Rs...>>
{
    using List = std::tuple<Rs...>;
};

#if ISOLINE_TYPED_HOST_NATIVE_VECTORS
/// A V128 as the host's compiler passes a vector in a vector register.
    #if defined(__aarch64__) || defined(_M_ARM64)
using NativeVector = uint64x2_t;
    #else
using NativeVector = __m128i;
    #endif

/// What a typed host function's native thunk takes @p T as: a 64-bit word, and a native vector for a V128
/// (the specialization below). A member typedef, not std::conditional_t, so that GCC does not drop __m128i's
/// attributes binding it as a template argument (-Wignored-attributes).
template <typename T>
struct NativeParameterOf
{
    using Type = uint64_t; ///< A number's 64-bit word.
};

/// A V128's native vector.
template <>
struct NativeParameterOf<V128>
{
    using Type = NativeVector; ///< The vector, in a vector register of the host's convention.
};

/// What a typed host function's native thunk takes @p T as (NativeParameterOf).
template <typename T>
using NativeParameter = NativeParameterOf<T>::Type;

/// What a native thunk returns: its status, or for a V128 result the native vector (the specialization
/// below); a member typedef for the reason NativeParameterOf is one.
template <bool IsVector, typename Status>
struct NativeResultOf
{
    using Type = Status; ///< The status, in a General register.
};

/// A V128 result's native vector, its status in the frame.
template <typename Status>
struct NativeResultOf<true, Status>
{
    using Type = NativeVector; ///< The vector, in a vector register of the host's convention.
};

/// @p parameter as the @p T it stands for.
template <typename T>
[[nodiscard]] T fromNative(NativeParameter<T> parameter) noexcept
{
    if constexpr (std::is_same_v<T, V128>)
        return V128 { .lanes = std::bit_cast<std::array<uint64_t, 2>>(parameter) };
    else
        return TypedValue<T>::fromWords(&parameter);
}

/// The native vector of @p low and @p high.
[[nodiscard]] inline NativeVector nativeVectorOf(uint64_t low, uint64_t high) noexcept
{
    return std::bit_cast<NativeVector>(std::array<uint64_t, 2> { low, high });
}
#endif

} // namespace isoline::runtime::typed
