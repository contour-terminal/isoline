/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Component values: built step by step and read by position, never as a recursive tree.
 *
 * A component value is one of the component model's kinds (an ISOLINE_COMPONENT_KIND_ constant). Values are
 * held in one flat arena per isoline_component_values_t, charged to the live-bytes budget of the store they
 * were made for (ISOLINE_COMPONENT_LIMIT_LIVE_VALUE_BYTES):
 *
 *   - A builder takes one step per value, in pre-order, each checked against the type its position expects:
 *     a scalar, an enum's case or a flags value is _scalar(); a string is _string(); a handle is _resource();
 *     a record, tuple, list, fixed list, variant, option, result or map is _begin(), its children, then
 *     _end(). A step of the wrong kind is VALUE_TYPE_MISMATCH at once, its message naming the path
 * ("[0][2]"); a count is charged to the budget before anything grows, so a count that lies is
 * VALUE_BUDGET_EXCEEDED before the host allocates. After a refused step, every later step is refused with the
 * same code.
 *   - A reader is an isoline_component_value_t: 8 bytes naming a position in its values, cheap to copy, read
 *     with the values it came from. Every reader checks the position against those values, so a position of
 *     other values reads what lies there or is refused, never out of bounds. Walking a value's children is
 *     _first_child(), then _next_sibling() with the parent, each O(1), so reading a value of any depth needs
 *     no recursion.
 *
 * A builder and the values it makes belong to one store and its thread; values may be read on any thread
 * while nobody deletes them.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <isoline/c/error.h>
#include <isoline/c/export.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

/** The kind of a component value: one of the ISOLINE_COMPONENT_KIND_ constants; 0 is no value. */
typedef uint8_t isoline_component_value_kind_t;

/** The kinds of component values, in stable numbers. */
enum isoline_component_value_kind_enum
{
    ISOLINE_COMPONENT_KIND_BOOL = 1,           /**< A bool: scalar bits 0 or 1. */
    ISOLINE_COMPONENT_KIND_S8 = 2,             /**< An s8: its two's complement in 8 bits. */
    ISOLINE_COMPONENT_KIND_U8 = 3,             /**< A u8. */
    ISOLINE_COMPONENT_KIND_S16 = 4,            /**< An s16: its two's complement in 16 bits. */
    ISOLINE_COMPONENT_KIND_U16 = 5,            /**< A u16. */
    ISOLINE_COMPONENT_KIND_S32 = 6,            /**< An s32: its two's complement in 32 bits. */
    ISOLINE_COMPONENT_KIND_U32 = 7,            /**< A u32. */
    ISOLINE_COMPONENT_KIND_S64 = 8,            /**< An s64: its two's complement. */
    ISOLINE_COMPONENT_KIND_U64 = 9,            /**< A u64. */
    ISOLINE_COMPONENT_KIND_F32 = 10,           /**< An f32: its IEEE 754 bit pattern. */
    ISOLINE_COMPONENT_KIND_F64 = 11,           /**< An f64: its IEEE 754 bit pattern. */
    ISOLINE_COMPONENT_KIND_CHAR = 12,          /**< A char: a Unicode scalar value. */
    ISOLINE_COMPONENT_KIND_STRING = 13,        /**< A string. */
    ISOLINE_COMPONENT_KIND_ERROR_CONTEXT = 14, /**< An error context, which is neither built nor read yet. */
    ISOLINE_COMPONENT_KIND_LIST = 15,          /**< A list: its elements are its children. */
    ISOLINE_COMPONENT_KIND_FIXED_LIST = 16,    /**< A list of its type's length. */
    ISOLINE_COMPONENT_KIND_RECORD = 17,        /**< A record: its fields are its children. */
    ISOLINE_COMPONENT_KIND_TUPLE = 18,         /**< A tuple: its elements are its children. */
    ISOLINE_COMPONENT_KIND_VARIANT = 19,       /**< A variant: a case and its payload child, if any. */
    ISOLINE_COMPONENT_KIND_ENUM = 20,          /**< An enum: a case, built as a scalar. */
    ISOLINE_COMPONENT_KIND_OPTION = 21,        /**< An option: case 0 none, case 1 some with its child. */
    ISOLINE_COMPONENT_KIND_RESULT = 22, /**< A result: case 0 ok, case 1 error, each with its payload. */
    ISOLINE_COMPONENT_KIND_FLAGS = 23,  /**< Flags: bit i for label i, built as a scalar. */
    ISOLINE_COMPONENT_KIND_MAP = 24,    /**< A map: a key child, then a value child, per entry. */
    ISOLINE_COMPONENT_KIND_OWN = 25,    /**< An own handle of a resource. */
    ISOLINE_COMPONENT_KIND_BORROW = 26, /**< A borrow handle of a resource. */
    ISOLINE_COMPONENT_KIND_STREAM = 27, /**< A stream's readable end. */
    ISOLINE_COMPONENT_KIND_FUTURE = 28, /**< A future's readable end. */
};

/**
 * A position in an isoline_component_values_t: a value, or an element of a list of scalars, which the values
 * keep packed. Read with the values it came from. 8 bytes, every field 0 by default.
 */
typedef struct isoline_component_value_t
{
    uint32_t node;    /**< The value's node, or the list holding the element. */
    uint32_t element; /**< 0 for the node itself; i + 1 for element i of a list of scalars. */
} isoline_component_value_t;

#if defined(__cplusplus)
extern "C"
{
#endif

    /** Component values, owned by their receiver: one or more roots, each a value of a type. */
    typedef struct isoline_component_values_t isoline_component_values_t;

    /** Builds component values of given types, one step at a time. */
    typedef struct isoline_component_value_builder_t isoline_component_value_builder_t;

    /** Deletes @p values, releasing their charge; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_component_values_delete(isoline_component_values_t* values)
        ISOLINE_NOEXCEPT;

    /** The number of roots of @p values; 0 for NULL. */
    ISOLINE_API size_t ISOLINE_CALL isoline_component_values_count(isoline_component_values_t const* values)
        ISOLINE_NOEXCEPT;

    /**
     * Root @p index of @p values.
     * @param outValue Receives its position.
     * @return NULL; OUT_OF_BOUNDS for an index past the roots; INVALID_ARGUMENT for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_values_root(isoline_component_values_t const* values,
                                  size_t index,
                                  isoline_component_value_t* outValue) ISOLINE_NOEXCEPT;

    /** The kind of @p value; 0 for a position @p values does not hold, or NULL values. */
    ISOLINE_API isoline_component_value_kind_t ISOLINE_CALL isoline_component_value_kind(
        isoline_component_values_t const* values, isoline_component_value_t value) ISOLINE_NOEXCEPT;

    /**
     * The bits of a scalar: at its width and zero-extended, a signed integer's two's complement, a float's
     * bit pattern, a bool's 0 or 1, a char's scalar value.
     * @return Them; 0 for a value that is no scalar, or a position @p values does not hold.
     */
    ISOLINE_API uint64_t ISOLINE_CALL isoline_component_value_scalar_bits(
        isoline_component_values_t const* values, isoline_component_value_t value) ISOLINE_NOEXCEPT;

    /**
     * A string's text in UTF-8, transcoded from the encoding it is held in.
     * @param outUtf8 Receives the bytes, not NUL-terminated, owned by the caller (wasm_byte_vec_delete()).
     * @return NULL; INVALID_ARGUMENT for a value that is no string, a position @p values does not hold, or a
     *         NULL argument; VALUE_TYPE_MISMATCH for bytes that are not text in their encoding.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_value_string_utf8(isoline_component_values_t const* values,
                                        isoline_component_value_t value,
                                        wasm_byte_vec_t* outUtf8) ISOLINE_NOEXCEPT;

    /**
     * The children of @p value: a record's or tuple's fields, a list's elements, a map's keys and values (two
     * per entry, key first), one for a variant, option or result with a payload.
     * @return Their count; 0 for every other value, or a position @p values does not hold.
     */
    ISOLINE_API uint32_t ISOLINE_CALL isoline_component_value_child_count(
        isoline_component_values_t const* values, isoline_component_value_t value) ISOLINE_NOEXCEPT;

    /**
     * Whether @p value has a child: then its first is written to @p outChild. O(1).
     * @return true when it has one; false for none, a position @p values does not hold, or a NULL argument.
     */
    ISOLINE_API bool ISOLINE_CALL
    isoline_component_value_first_child(isoline_component_values_t const* values,
                                        isoline_component_value_t value,
                                        isoline_component_value_t* outChild) ISOLINE_NOEXCEPT;

    /**
     * Whether @p value, a child of @p parent, has a next sibling: then it is written to @p outSibling. O(1).
     * @return true when it has one; false for the last child, positions that are not a child and its parent
     *         in @p values, or a NULL argument.
     */
    ISOLINE_API bool ISOLINE_CALL
    isoline_component_value_next_sibling(isoline_component_values_t const* values,
                                         isoline_component_value_t parent,
                                         isoline_component_value_t value,
                                         isoline_component_value_t* outSibling) ISOLINE_NOEXCEPT;

    /** The case of a variant, option, result or enum; 0 for every other value. */
    ISOLINE_API uint32_t ISOLINE_CALL isoline_component_value_case_index(
        isoline_component_values_t const* values, isoline_component_value_t value) ISOLINE_NOEXCEPT;

    /** The bits of a flags value, bit i for label i; 0 for every other value. */
    ISOLINE_API uint32_t ISOLINE_CALL isoline_component_value_flag_bits(
        isoline_component_values_t const* values, isoline_component_value_t value) ISOLINE_NOEXCEPT;

    /**
     * A handle: the resource type it is of in its store, and the resource's representation; what
     * isoline_component_value_builder_resource() takes to pass it on.
     * @return NULL; INVALID_ARGUMENT for a value that is no own or borrow, a position @p values does not
     * hold, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_value_resource(isoline_component_values_t const* values,
                                     isoline_component_value_t value,
                                     uint32_t* outResourceType,
                                     uint64_t* outRepresentation) ISOLINE_NOEXCEPT;

    /** Deletes a builder the caller owns, releasing what it charged; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL
    isoline_component_value_builder_delete(isoline_component_value_builder_t* builder) ISOLINE_NOEXCEPT;

    /**
     * A scalar, an enum's case or a flags value: @p bits as isoline_component_value_scalar_bits() reads them.
     * @return NULL; VALUE_TYPE_MISMATCH for a position that expects another kind, or bits outside the type (a
     *         bool of 2, a surrogate char, a case past the last); VALUE_BUDGET_EXCEEDED.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_scalar(
        isoline_component_value_builder_t* builder, uint64_t bits) ISOLINE_NOEXCEPT;

    /**
     * A string, from @p length bytes of UTF-8 at @p utf8 (copied).
     * @return NULL; VALUE_TYPE_MISMATCH; VALUE_BUDGET_EXCEEDED; INVALID_ARGUMENT for NULL text of a nonzero
     *         length.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_string(
        isoline_component_value_builder_t* builder, char const* utf8, size_t length) ISOLINE_NOEXCEPT;

    /**
     * Opens a compound: its children follow, then isoline_component_value_builder_end().
     * @param caseIndexOrCount A variant's, option's or result's case; a list's or fixed list's element count;
     * a map's entry count; a record's or tuple's field count.
     * @return NULL; VALUE_TYPE_MISMATCH; VALUE_BUDGET_EXCEEDED for a count the budget has no room for,
     * refused before anything is allocated.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_begin(
        isoline_component_value_builder_t* builder, uint32_t caseIndexOrCount) ISOLINE_NOEXCEPT;

    /**
     * Closes the compound opened last, once all its children are given.
     * @return NULL; VALUE_TYPE_MISMATCH when it has too few children, or none is open.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_value_builder_end(isoline_component_value_builder_t* builder) ISOLINE_NOEXCEPT;

    /**
     * A handle: an own or a borrow, as its position's type says, of the resource type @p resourceType of the
     * store and the representation @p representation (isoline_component_value_resource() reads both). Whether
     * the store holds such a resource is checked where it is passed.
     * @return NULL; VALUE_TYPE_MISMATCH; VALUE_BUDGET_EXCEEDED.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_value_builder_resource(isoline_component_value_builder_t* builder,
                                             uint32_t resourceType,
                                             uint64_t representation) ISOLINE_NOEXCEPT;

    /**
     * The values, once every root is built; the builder is spent afterwards, every later step refused.
     * @param outValues Receives them, owned by the caller.
     * @return NULL; VALUE_TYPE_MISMATCH when a compound is open, a root is missing, or a step was refused
     * (its error again); VALUE_BUDGET_EXCEEDED; INVALID_ARGUMENT for a NULL argument, a spent builder, or a
     * host function's results (its call finishes them).
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_finish(
        isoline_component_value_builder_t* builder, isoline_component_values_t** outValues) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
