// SPDX-License-Identifier: Apache-2.0
//
// component_value.h: component values built one checked step at a time and read by position, never
// recursively.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/isoline.h>

namespace canonical = isoline::component::canonical;
namespace detail = isoline::c::detail;

namespace isoline::c::detail
{

auto newValueBuilder(std::shared_ptr<void const> keepAlive,
                     component::types::TypeArena const& arena,
                     std::span<component::types::TypeId const> roots,
                     std::shared_ptr<component::canonical::LiveBytesBudget> budget,
                     ValuesOwner owner) -> std::unique_ptr<isoline_component_value_builder_t>
{
    auto owned = std::make_unique<component::canonical::ValueBuilder>(arena, roots, std::move(budget));
    auto* const builder = owned.get();
    return std::make_unique<isoline_component_value_builder_t>(
        isoline_component_value_builder_t { .keepAlive = std::move(keepAlive),
                                            .owned = std::move(owned),
                                            .builder = builder,
                                            .owner = owner,
                                            .state = ValueBuilderState::Building });
}

auto lendValueBuilder(component::canonical::ValueBuilder& builder)
    -> std::unique_ptr<isoline_component_value_builder_t>
{
    return std::make_unique<isoline_component_value_builder_t>(isoline_component_value_builder_t {
        .keepAlive = nullptr, .owned = nullptr, .builder = &builder, .state = ValueBuilderState::Lent });
}

auto newValues(component::canonical::Values values, ValuesOwner owner)
    -> std::unique_ptr<isoline_component_values_t>
{
    return std::make_unique<isoline_component_values_t>(
        isoline_component_values_t { .owned = std::move(values), .lent = nullptr, .owner = owner });
}

auto lendValues(component::canonical::Values const& values) -> std::unique_ptr<isoline_component_values_t>
{
    return std::make_unique<isoline_component_values_t>(
        isoline_component_values_t { .owned = std::nullopt, .lent = &values, .owner = NoValuesOwner });
}

auto viewOf(isoline_component_values_t const* values, isoline_component_value_t value) noexcept
    -> std::optional<component::canonical::ValueView>
{
    if (values == nullptr)
        return std::nullopt;
    return values->values().at(
        component::canonical::ValuePosition { .node = value.node, .element = value.element });
}

} // namespace isoline::c::detail

namespace
{

using detail::viewOf;

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

/// The C position of @p view.
auto positionOf(canonical::ValueView view) noexcept -> isoline_component_value_t
{
    auto const position = view.position();
    return isoline_component_value_t { .node = position.node, .element = position.element };
}

/// The shape of @p view's kind.
auto shapeOf(canonical::ValueView view) noexcept -> canonical::ValueShape
{
    return canonical::valueShapeRow(view.kind()).shape;
}

/// Takes one step of @p builder: refused, with the earlier refusal's code, once a step was refused; refused
/// once the builder is spent; else the step, and its refusal as an error.
template <typename Step>
auto step(isoline_component_value_builder_t* builder, Step const& body) noexcept -> isoline_error_t*
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (builder == nullptr)
                return invalid("the value builder is NULL");
            if (builder->state == detail::ValueBuilderState::Spent)
                return invalid("the value builder is spent: finish() was called");
            if (auto const& earlier = builder->builder->error())
                return detail::makeError(*earlier);
            body(*builder->builder);
            if (auto const& refused = builder->builder->error())
                return detail::makeError(*refused);
            return nullptr;
        },
        outOfMemory);
}

} // namespace

auto detail::buildStep(isoline_component_value_builder_t* builder,
                       std::function<void(component::canonical::ValueBuilder&)> const& body) noexcept
    -> isoline_error_t*
{
    return step(builder, body);
}

void ISOLINE_CALL isoline_component_values_delete(isoline_component_values_t* values) noexcept
{
    delete values;
}

size_t ISOLINE_CALL isoline_component_values_count(isoline_component_values_t const* values) noexcept
{
    return values == nullptr ? 0 : values->values().rootCount();
}

isoline_error_t* ISOLINE_CALL isoline_component_values_root(isoline_component_values_t const* values,
                                                            size_t index,
                                                            isoline_component_value_t* outValue) noexcept
{
    if (values == nullptr || outValue == nullptr)
        return invalid("isoline_component_values_root: an argument is NULL");
    if (index >= values->values().rootCount())
        return detail::newError(ISOLINE_ERROR_OUT_OF_BOUNDS, 0, "the index is past the values' roots");
    *outValue = positionOf(values->values().root(index));
    return nullptr;
}

isoline_component_value_kind_t ISOLINE_CALL isoline_component_value_kind(
    isoline_component_values_t const* values, isoline_component_value_t value) noexcept
{
    auto const view = viewOf(values, value);
    return view ? detail::cKindOf(view->kind()) : isoline_component_value_kind_t { 0 };
}

uint64_t ISOLINE_CALL isoline_component_value_scalar_bits(isoline_component_values_t const* values,
                                                          isoline_component_value_t value) noexcept
{
    auto const view = viewOf(values, value);
    return view && shapeOf(*view) == canonical::ValueShape::Scalar ? view->scalarBits() : 0;
}

isoline_error_t* ISOLINE_CALL isoline_component_value_string_utf8(isoline_component_values_t const* values,
                                                                  isoline_component_value_t value,
                                                                  wasm_byte_vec_t* outUtf8) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outUtf8 == nullptr)
                return invalid("isoline_component_value_string_utf8: the out vector is NULL");
            auto const view = viewOf(values, value);
            if (!view || shapeOf(*view) != canonical::ValueShape::String)
                return invalid("the value is no string of the values");
            auto const text = view->string().utf8();
            if (!text)
                return detail::newError(
                    ISOLINE_ERROR_VALUE_TYPE_MISMATCH, 0, "the string's bytes are not text");
            wasm_byte_vec_new_uninitialized(outUtf8, text->size());
            if (!text->empty() && outUtf8->data == nullptr)
                return outOfMemory();
            if (!text->empty())
                std::memcpy(outUtf8->data, text->data(), text->size());
            return nullptr;
        },
        outOfMemory);
}

uint32_t ISOLINE_CALL isoline_component_value_child_count(isoline_component_values_t const* values,
                                                          isoline_component_value_t value) noexcept
{
    auto const view = viewOf(values, value);
    return view ? static_cast<uint32_t>(view->childCount()) : 0;
}

bool ISOLINE_CALL isoline_component_value_first_child(isoline_component_values_t const* values,
                                                      isoline_component_value_t value,
                                                      isoline_component_value_t* outChild) noexcept
{
    auto const view = viewOf(values, value);
    if (!view || outChild == nullptr || view->childCount() == 0)
        return false;
    *outChild = positionOf(*view->children().begin());
    return true;
}

bool ISOLINE_CALL isoline_component_value_next_sibling(isoline_component_values_t const* values,
                                                       isoline_component_value_t parent,
                                                       isoline_component_value_t value,
                                                       isoline_component_value_t* outSibling) noexcept
{
    auto const parentView = viewOf(values, parent);
    auto const childView = viewOf(values, value);
    if (!parentView || !childView || outSibling == nullptr)
        return false;
    auto const next = values->values().nextChild(*parentView, *childView);
    if (!next)
        return false;
    *outSibling = positionOf(*next);
    return true;
}

uint32_t ISOLINE_CALL isoline_component_value_case_index(isoline_component_values_t const* values,
                                                         isoline_component_value_t value) noexcept
{
    auto const view = viewOf(values, value);
    if (!view)
        return 0;
    auto const shape = shapeOf(*view);
    return shape == canonical::ValueShape::Cases || shape == canonical::ValueShape::Enum ? view->caseIndex()
                                                                                         : 0;
}

uint32_t ISOLINE_CALL isoline_component_value_flag_bits(isoline_component_values_t const* values,
                                                        isoline_component_value_t value) noexcept
{
    auto const view = viewOf(values, value);
    return view && shapeOf(*view) == canonical::ValueShape::Flags ? view->flagBits() : 0;
}

isoline_error_t* ISOLINE_CALL isoline_component_value_resource(isoline_component_values_t const* values,
                                                               isoline_component_value_t value,
                                                               uint32_t* outResourceType,
                                                               uint64_t* outRepresentation) noexcept
{
    if (outResourceType == nullptr || outRepresentation == nullptr)
        return invalid("isoline_component_value_resource: an out pointer is NULL");
    auto const view = viewOf(values, value);
    if (!view || shapeOf(*view) != canonical::ValueShape::Handle)
        return invalid("the value is no own or borrow of the values");
    auto const resource = view->resource();
    *outResourceType = resource.type.value;
    *outRepresentation = resource.rep;
    return nullptr;
}

void ISOLINE_CALL isoline_component_value_builder_delete(isoline_component_value_builder_t* builder) noexcept
{
    delete builder;
}

isoline_error_t* ISOLINE_CALL
isoline_component_value_builder_scalar(isoline_component_value_builder_t* builder, uint64_t bits) noexcept
{
    return step(builder, [&](canonical::ValueBuilder& values) { values.scalar(bits); });
}

isoline_error_t* ISOLINE_CALL isoline_component_value_builder_string(
    isoline_component_value_builder_t* builder, char const* utf8, size_t length) noexcept
{
    if (utf8 == nullptr && length != 0)
        return invalid("isoline_component_value_builder_string: the text is NULL");
    // The length is the caller's: the builder charges a string's bytes to the budget before it copies them.
    auto const text = length == 0 ? std::string_view {} : std::string_view { utf8, length };
    return step(builder, [&](canonical::ValueBuilder& values) { values.string(text); });
}

isoline_error_t* ISOLINE_CALL isoline_component_value_builder_begin(
    isoline_component_value_builder_t* builder, uint32_t caseIndexOrCount) noexcept
{
    return step(builder, [&](canonical::ValueBuilder& values) { values.begin(caseIndexOrCount); });
}

isoline_error_t* ISOLINE_CALL
isoline_component_value_builder_end(isoline_component_value_builder_t* builder) noexcept
{
    return step(builder, [](canonical::ValueBuilder& values) { values.end(); });
}

isoline_error_t* ISOLINE_CALL isoline_component_value_builder_resource(
    isoline_component_value_builder_t* builder, uint32_t resourceType, uint64_t representation) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (builder == nullptr)
                return invalid("the value builder is NULL");
            // The handle's ownership is its position's: an own where an own is expected, a borrow where a
            // borrow is, so a C caller names the resource alone; a position of another kind refuses the step.
            auto const ownership =
                builder->builder->nextHandleOwnership().value_or(canonical::Ownership::Own);
            return step(builder, [&](canonical::ValueBuilder& values) {
                values.resource(
                    canonical::ResourceValue { .type = canonical::ResourceTypeIndex { resourceType },
                                               .rep = representation,
                                               .ownership = ownership });
            });
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_component_value_builder_finish(
    isoline_component_value_builder_t* builder, isoline_component_values_t** outValues) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (builder == nullptr || outValues == nullptr)
                return invalid("isoline_component_value_builder_finish: an argument is NULL");
            if (builder->state == detail::ValueBuilderState::Spent)
                return invalid("the value builder is spent: finish() was called");
            if (builder->state == detail::ValueBuilderState::Lent)
                return invalid("the value builder is a host function's results: its call finishes it");
            builder->state = detail::ValueBuilderState::Spent;
            auto values = builder->builder->finish();
            if (!values)
                return detail::makeError(values.error());
            auto finished = detail::newValues(*std::move(values), builder->owner);
            finished->store = builder->store;
            *outValues = finished.release();
            return nullptr;
        },
        outOfMemory);
}
