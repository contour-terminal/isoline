// SPDX-License-Identifier: Apache-2.0
//
// What component_value.h's objects are (plan P17b, Task 2): a canonical::ValueBuilder kept on the heap (it is
// neither copied nor moved, and its steps come one C call at a time), and the canonical::Values it makes. The
// value kinds are rows over types::ValueKind, so a new kind is a row here.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>

#include <isoline/c/component_value.h>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::c::detail
{

/// One value kind.
struct ComponentValueKindRow
{
    isoline_component_value_kind_t cKind; ///< The C constant; the enumerator's number plus one.
    component::types::ValueKind kind;     ///< The kind.
};

/// The value kinds, one row per types::ValueKind, in enumerator order.
inline constexpr auto ComponentValueKindRows = std::to_array<ComponentValueKindRow>({
    { ISOLINE_COMPONENT_KIND_BOOL, component::types::ValueKind::Bool },
    { ISOLINE_COMPONENT_KIND_S8, component::types::ValueKind::S8 },
    { ISOLINE_COMPONENT_KIND_U8, component::types::ValueKind::U8 },
    { ISOLINE_COMPONENT_KIND_S16, component::types::ValueKind::S16 },
    { ISOLINE_COMPONENT_KIND_U16, component::types::ValueKind::U16 },
    { ISOLINE_COMPONENT_KIND_S32, component::types::ValueKind::S32 },
    { ISOLINE_COMPONENT_KIND_U32, component::types::ValueKind::U32 },
    { ISOLINE_COMPONENT_KIND_S64, component::types::ValueKind::S64 },
    { ISOLINE_COMPONENT_KIND_U64, component::types::ValueKind::U64 },
    { ISOLINE_COMPONENT_KIND_F32, component::types::ValueKind::F32 },
    { ISOLINE_COMPONENT_KIND_F64, component::types::ValueKind::F64 },
    { ISOLINE_COMPONENT_KIND_CHAR, component::types::ValueKind::Char },
    { ISOLINE_COMPONENT_KIND_STRING, component::types::ValueKind::String },
    { ISOLINE_COMPONENT_KIND_ERROR_CONTEXT, component::types::ValueKind::ErrorContext },
    { ISOLINE_COMPONENT_KIND_LIST, component::types::ValueKind::List },
    { ISOLINE_COMPONENT_KIND_FIXED_LIST, component::types::ValueKind::FixedList },
    { ISOLINE_COMPONENT_KIND_RECORD, component::types::ValueKind::Record },
    { ISOLINE_COMPONENT_KIND_TUPLE, component::types::ValueKind::Tuple },
    { ISOLINE_COMPONENT_KIND_VARIANT, component::types::ValueKind::Variant },
    { ISOLINE_COMPONENT_KIND_ENUM, component::types::ValueKind::Enum },
    { ISOLINE_COMPONENT_KIND_OPTION, component::types::ValueKind::Option },
    { ISOLINE_COMPONENT_KIND_RESULT, component::types::ValueKind::Result },
    { ISOLINE_COMPONENT_KIND_FLAGS, component::types::ValueKind::Flags },
    { ISOLINE_COMPONENT_KIND_MAP, component::types::ValueKind::Map },
    { ISOLINE_COMPONENT_KIND_OWN, component::types::ValueKind::Own },
    { ISOLINE_COMPONENT_KIND_BORROW, component::types::ValueKind::Borrow },
    { ISOLINE_COMPONENT_KIND_STREAM, component::types::ValueKind::Stream },
    { ISOLINE_COMPONENT_KIND_FUTURE, component::types::ValueKind::Future },
});
static_assert(meta::rowsAtEnumeratorIndex<component::types::LastValueKind>(ComponentValueKindRows,
                                                                           &ComponentValueKindRow::kind),
              "ComponentValueKindRows: one row per ValueKind, at its enumerator's index");
static_assert(std::ranges::all_of(ComponentValueKindRows,
                                  [](ComponentValueKindRow const& row) {
                                      return row.cKind
                                             == static_cast<isoline_component_value_kind_t>(row.kind) + 1;
                                  }),
              "a value kind's constant is its enumerator's number plus one");

/// The C constant of @p kind: never a miss (the rows are complete).
[[nodiscard]] constexpr auto cKindOf(component::types::ValueKind kind) noexcept
    -> isoline_component_value_kind_t
{
    return ComponentValueKindRows[static_cast<std::size_t>(kind)].cKind;
}

/// Each value error's code: a value of the wrong type, out of its type or unbalanced is VALUE_TYPE_MISMATCH,
/// a value past the live-bytes budget or past what a Values holds VALUE_BUDGET_EXCEEDED.
template <>
struct EnumErrorRows<component::canonical::ValueErrorCode>
{
    static constexpr auto Last = component::canonical::ValueErrorCode::TooManyFlags;
    static constexpr auto Rows = std::to_array<EnumErrorRow<component::canonical::ValueErrorCode>>({
        { component::canonical::ValueErrorCode::TypeMismatch,
          ISOLINE_ERROR_VALUE_TYPE_MISMATCH,
          "the value is not of the type its position expects" },
        { component::canonical::ValueErrorCode::InvalidValue,
          ISOLINE_ERROR_VALUE_TYPE_MISMATCH,
          "the value is outside its type" },
        { component::canonical::ValueErrorCode::Unbalanced,
          ISOLINE_ERROR_VALUE_TYPE_MISMATCH,
          "the values are not balanced" },
        { component::canonical::ValueErrorCode::Budget,
          ISOLINE_ERROR_VALUE_BUDGET_EXCEEDED,
          "the value is past the live-bytes budget" },
        { component::canonical::ValueErrorCode::Unsupported,
          ISOLINE_ERROR_VALUE_TYPE_MISMATCH,
          "the value is of a kind not built yet" },
        { component::canonical::ValueErrorCode::TooLarge,
          ISOLINE_ERROR_VALUE_BUDGET_EXCEEDED,
          "the value is larger than values hold" },
        { component::canonical::ValueErrorCode::TooManyFlags,
          ISOLINE_ERROR_VALUE_TYPE_MISMATCH,
          "the flags type has more labels than a flags value holds" },
    });
};
static_assert(rowsAreComplete<component::canonical::ValueErrorCode>());

/// A refused step, by its code's row, in the builder's words: its path and what was wrong there.
template <>
struct ErrorRow<component::canonical::ValueError>
{
    static auto report(component::canonical::ValueError const& error) -> ErrorReport
    {
        return { .code = enumRow(error.code).code, .message = error.message() };
    }
};

class ComponentStoreContext;

/// The builder a value builder handle holds is made for: what a call checks its arguments against.
using ValuesOwner = uint64_t;

/// No owner: values built for no call.
inline constexpr auto NoValuesOwner = ValuesOwner { 0 };

/// Makes a builder of one value per root type of @p arena.
/// @param keepAlive What keeps @p arena alive while the builder lives (a component's state, a linker).
/// @param arena The arena of @p roots.
/// @param roots The types to build, in order.
/// @param budget What the values are charged to.
/// @param owner What the builder is made for, stamped on the values it makes.
/// @return The builder, owned by the caller. Throws std::bad_alloc.
[[nodiscard]] auto newValueBuilder(std::shared_ptr<void const> keepAlive,
                                   component::types::TypeArena const& arena,
                                   std::span<component::types::TypeId const> roots,
                                   std::shared_ptr<component::canonical::LiveBytesBudget> budget,
                                   ValuesOwner owner) -> std::unique_ptr<isoline_component_value_builder_t>;

/// Wraps @p values for C.
/// @return The values, owned by the caller. Throws std::bad_alloc.
[[nodiscard]] auto newValues(component::canonical::Values values, ValuesOwner owner)
    -> std::unique_ptr<isoline_component_values_t>;

/// Whether a value builder still takes steps.
enum class ValueBuilderState : uint8_t
{
    Building, ///< Steps are taken; finish() has not been called.
    Spent,    ///< finish() was called: every later step is refused.
    Lent,     ///< Steps are taken; its owner finishes it, so finish() is refused (a host function's results).
};

/// A builder of a host function's results, lent to its callback: the C++ call's own builder, which the call
/// finishes after the callback returned.
/// @param builder The call's builder; outlives the handle.
/// @return The handle. Throws std::bad_alloc.
[[nodiscard]] auto lendValueBuilder(component::canonical::ValueBuilder& builder)
    -> std::unique_ptr<isoline_component_value_builder_t>;

/// A host function's arguments, lent to its callback.
/// @param values The call's arguments; outlive the handle.
/// @return The handle. Throws std::bad_alloc.
[[nodiscard]] auto lendValues(component::canonical::Values const& values)
    -> std::unique_ptr<isoline_component_values_t>;

/// Takes one step of @p builder, @p body, as every step of component_value.h is taken: refused once a step
/// was refused or the builder is spent; else the step, and its refusal as an error.
[[nodiscard]] auto buildStep(isoline_component_value_builder_t* builder,
                             std::function<void(component::canonical::ValueBuilder&)> const& body) noexcept
    -> isoline_error_t*;

/// The view of @p value in @p values; none for NULL values or a position they do not hold.
[[nodiscard]] auto viewOf(isoline_component_values_t const* values, isoline_component_value_t value) noexcept
    -> std::optional<component::canonical::ValueView>;

} // namespace isoline::c::detail

/// A value builder (component_value.h): the canonical builder, kept on the heap, and what keeps its arena
/// alive.
struct isoline_component_value_builder_t
{
    std::shared_ptr<void const> keepAlive; ///< Keeps the arena alive; destroyed last.
    std::unique_ptr<isoline::component::canonical::ValueBuilder>
        owned;                                                      ///< The builder it owns; null when lent.
    isoline::component::canonical::ValueBuilder* builder = nullptr; ///< The builder; never null.
    isoline::c::detail::ValuesOwner owner = isoline::c::detail::NoValuesOwner; ///< What it is made for.
    isoline::c::detail::ValueBuilderState state =
        isoline::c::detail::ValueBuilderState::Building; ///< Whether it takes steps.
    /// The store whose values it builds, where a stream end it builds lives; expired for none.
    std::weak_ptr<isoline::c::detail::ComponentStoreContext> store {};
};

/// Component values (component_value.h): the flat arena, charged to its budget until deleted; or a host
/// function's arguments, lent for its callback.
struct isoline_component_values_t
{
    std::optional<isoline::component::canonical::Values> owned;  ///< The values it owns; or none.
    isoline::component::canonical::Values const* lent = nullptr; ///< The values lent; or null.
    isoline::c::detail::ValuesOwner owner = isoline::c::detail::NoValuesOwner; ///< What they were built for.
    /// The store they are of, which holds the stream ends among them; expired for none.
    std::weak_ptr<isoline::c::detail::ComponentStoreContext> store {};

    /// The values: its own, or those lent.
    [[nodiscard]] auto values() const noexcept -> isoline::component::canonical::Values const&
    {
        return lent != nullptr ? *lent : *owned;
    }
};
