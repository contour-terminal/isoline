// SPDX-License-Identifier: Apache-2.0
#include <isoline/c/detail/Values.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <variant>

#include <isoline/c/detail/Convert.hpp>
#include <isoline/c/detail/EnumRows.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/Refs.hpp>
#include <isoline/runtime/HostRoots.hpp>

namespace isoline::c::detail
{

namespace
{
    /// A VALUE_MISMATCH saying @p message.
    [[nodiscard]] auto mismatch(std::string_view message) noexcept -> isoline_error_t*
    {
        return newError(ISOLINE_ERROR_VALUE_MISMATCH, 0, message);
    }

    /// The index of the alternative @p T of api::Value.
    template <typename T, std::size_t Index = 0>
    [[nodiscard]] consteval auto alternativeOf() -> std::size_t
    {
        if constexpr (std::is_same_v<std::variant_alternative_t<Index, api::Value>, T>)
            return Index;
        else
            return alternativeOf<T, Index + 1>();
    }

    /// How one kind of value crosses, for a C value type @p CValue: what its member holds read as a C++
    /// value, and a C++ value of that kind written to it.
    template <typename CValue>
    struct ValueConversionRow
    {
        wasm_valkind_t kind;                                          ///< The C kind.
        std::size_t alternative;                                      ///< The api::Value alternative of it.
        auto (*read)(CValue const& value) noexcept -> api::Value;     ///< Its member, as a C++ value.
        void (*write)(api::Value const& value, CValue& out) noexcept; ///< A C++ value of the kind, written.
    };

    /// What CValue::of is, the same union shape in both value types.
    template <typename CValue>
    using UnionOf = decltype(CValue::of);

    /// Reads the number @p Number from the member @p Member of a C value's union.
    template <typename CValue, typename Number, auto Member>
    [[nodiscard]] auto readNumber(CValue const& value) noexcept -> api::Value
    {
        using Bits = decltype(Number::bits);
        return api::Value { Number { std::bit_cast<Bits>(value.of.*Member) } };
    }

    /// Writes the number @p Number, which @p value holds, to the member @p Member of a C value's union.
    template <typename CValue, typename Number, auto Member>
    void writeNumber(api::Value const& value, CValue& out) noexcept
    {
        using Field = std::remove_reference_t<decltype(out.of.*Member)>;
        out.of.*Member = std::bit_cast<Field>(std::get<Number>(value).bits);
    }

    /// The row of the number @p Number, held in the member @p Member.
    template <typename CValue, typename Number, auto Member>
    [[nodiscard]] consteval auto numberRow(wasm_valkind_t kind) -> ValueConversionRow<CValue>
    {
        return { kind,
                 alternativeOf<Number>(),
                 &readNumber<CValue, Number, Member>,
                 &writeNumber<CValue, Number, Member> };
    }

    /// The v128 of an isoline_val_t, lowest lane byte first, as memory holds it.
    [[nodiscard]] auto readVector(isoline_val_t const& value) noexcept -> api::Value
    {
        return api::Value { runtime::v128FromBytes(std::as_bytes(std::span { value.of.v128 })) };
    }

    /// Writes the v128 @p value holds to an isoline_val_t.
    void writeVector(api::Value const& value, isoline_val_t& out) noexcept
    {
        auto const bytes = runtime::v128ToBytes(std::get<api::V128>(value));
        std::ranges::transform(
            bytes, std::begin(out.of.v128), [](std::byte byte) { return std::to_integer<uint8_t>(byte); });
    }

    /// The rows of wasm_val_t: one per number kind. References go through toRef() and toCRef().
    template <typename CValue>
    inline constexpr auto ValueConversionRows = std::to_array<ValueConversionRow<CValue>>({
        numberRow<CValue, api::I32, &UnionOf<CValue>::i32>(WASM_I32),
        numberRow<CValue, api::I64, &UnionOf<CValue>::i64>(WASM_I64),
        numberRow<CValue, api::F32, &UnionOf<CValue>::f32>(WASM_F32),
        numberRow<CValue, api::F64, &UnionOf<CValue>::f64>(WASM_F64),
    });

    /// The rows of isoline_val_t: wasm_val_t's, and v128, which only it holds.
    template <>
    inline constexpr auto ValueConversionRows<isoline_val_t> =
        std::to_array<ValueConversionRow<isoline_val_t>>({
            numberRow<isoline_val_t, api::I32, &UnionOf<isoline_val_t>::i32>(WASM_I32),
            numberRow<isoline_val_t, api::I64, &UnionOf<isoline_val_t>::i64>(WASM_I64),
            numberRow<isoline_val_t, api::F32, &UnionOf<isoline_val_t>::f32>(WASM_F32),
            numberRow<isoline_val_t, api::F64, &UnionOf<isoline_val_t>::f64>(WASM_F64),
            { ISOLINE_VALKIND_V128, alternativeOf<api::V128>(), &readVector, &writeVector },
        });

    /// The top of the hierarchy of the reference type @p type; nullopt for a type of no heap row.
    [[nodiscard]] auto hierarchyTop(binary::ValueType const& type) noexcept
        -> std::optional<binary::AbstractHeapType>
    {
        auto const* const row = findRow(HeapRows, &HeapRow::heap, type.heap.kind);
        return row == nullptr ? std::nullopt : std::optional { row->top };
    }

    /// Whether @p owner is @p context's store.
    [[nodiscard]] auto isOf(std::weak_ptr<StoreContext> const* owner, StoreContext const& context) noexcept
        -> bool
    {
        return owner != nullptr && owner->lock().get() == &context;
    }

    /// The api::Value of @p value, a wasm_val_t or an isoline_val_t, of @p type.
    template <typename CValue>
    [[nodiscard]] auto toValueOf(StoreContext& context, CValue const& value, binary::ValueType const& type)
        -> std::expected<api::Value, isoline_error_t*>
    {
        auto const kind = toCKind(type);
        if (kind == ISOLINE_VALKIND_INVALID)
            return std::unexpected { mismatch("the type has no C value") };
        if (value.kind != kind)
            return std::unexpected { mismatch("the value's kind is not its type's") };
        if (type.kind == binary::ValueKind::Ref)
            return toRef(context, value.of.ref, type).transform([](runtime::Ref const& ref) {
                return api::Value { ref };
            });
        auto const* const row = findRow(ValueConversionRows<CValue>, &ValueConversionRow<CValue>::kind, kind);
        if (row == nullptr)
            return std::unexpected { newError(
                ISOLINE_ERROR_UNSUPPORTED_VALUE, 0, "v128 values need isoline_val_t (isoline_func_call)") };
        return row->read(value);
    }
} // namespace

auto toRef(StoreContext const& context, wasm_ref_t const* reference, binary::ValueType const& type)
    -> std::expected<runtime::Ref, isoline_error_t*>
{
    auto const top = hierarchyTop(type);
    if (type.kind != binary::ValueKind::Ref || !top)
        return std::unexpected { mismatch("the type is no reference type") };
    if (reference == nullptr)
        return runtime::nullReference(binary::HeapType { .kind = *top });
    auto const held = reference->reference();
    if (!held)
        return std::unexpected { mismatch("the reference is no value: a trap, a module, an instance, or an "
                                          "extern that is no function") };
    // An i31 is its value, of no store; every other reference is its store's alone.
    if (held->kind != runtime::RefKind::I31 && !isOf(reference->owningStore(), context))
        return std::unexpected { mismatch("the reference is another store's") };
    return *held;
}

auto toCRef(StoreContext& context, runtime::Ref const& reference)
    -> std::expected<wasm_ref_t*, isoline_error_t*>
{
    switch (reference.kind)
    {
        case runtime::RefKind::Null: return nullptr;
        case runtime::RefKind::Func: {
            auto function = context.store().function(reference);
            if (!function)
                return std::unexpected { makeError(function.error()) };
            return std::make_unique<wasm_func_t>(context.weak_from_this(), *std::move(function)).release();
        }
        case runtime::RefKind::Extern:
            if (reference.address >= context.foreignCount())
                return std::unexpected { mismatch("the externref names no foreign object of the store") };
            // A foreign object viewed by the any hierarchy (any.convert_extern) is held as it is.
            if (reference.heap.kind == binary::AbstractHeapType::Extern)
                return std::make_unique<wasm_foreign_t>(context.weak_from_this(), reference.address)
                    .release();
            [[fallthrough]];
        case runtime::RefKind::Exn:
        case runtime::RefKind::Struct:
        case runtime::RefKind::Array:
        case runtime::RefKind::I31:
            return HeldReference::make(context, reference).transform([](auto held) -> wasm_ref_t* {
                return held.release();
            });
    }
    return std::unexpected { mismatch("the reference is of no kind the C API knows") };
}

auto toValue(StoreContext& context, wasm_val_t const& value, binary::ValueType const& type)
    -> std::expected<api::Value, isoline_error_t*>
{
    return toValueOf(context, value, type);
}

auto toValue(StoreContext& context, isoline_val_t const& value, binary::ValueType const& type)
    -> std::expected<api::Value, isoline_error_t*>
{
    if (std::ranges::any_of(value.reserved, [](uint8_t byte) { return byte != 0; }))
        return std::unexpected { newError(
            ISOLINE_ERROR_INVALID_ARGUMENT, 0, "an isoline_val_t's reserved bytes must be zero") };
    return toValueOf(context, value, type);
}

template <typename CValue>
auto toCValue(StoreContext& context, api::Value const& value, binary::ValueType const& type)
    -> std::expected<CValue, isoline_error_t*>
{
    auto result = CValue {};
    result.kind = toCKind(type);
    if (auto const* const ref = std::get_if<runtime::Ref>(&value))
        return toCRef(context, *ref).transform([&](wasm_ref_t* held) {
            result.of.ref = held;
            return result;
        });
    auto const* const row = findRow(
        ValueConversionRows<CValue>, &ValueConversionRow<CValue>::kind, wasm_valkind_t { result.kind });
    if (row == nullptr)
        return std::unexpected { newError(
            ISOLINE_ERROR_UNSUPPORTED_VALUE, 0, "v128 values need isoline_val_t (isoline_func_call)") };
    if (value.index() != row->alternative)
        return std::unexpected { mismatch("the value is not of its type") };
    row->write(value, result);
    return result;
}

template auto toCValue<wasm_val_t>(StoreContext&, api::Value const&, binary::ValueType const&)
    -> std::expected<wasm_val_t, isoline_error_t*>;
template auto toCValue<isoline_val_t>(StoreContext&, api::Value const&, binary::ValueType const&)
    -> std::expected<isoline_val_t, isoline_error_t*>;

} // namespace isoline::c::detail
