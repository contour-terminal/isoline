// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/component/binary/Component.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::canonical
{

/// The most core parameters a synchronous function passes flat (definitions.py's MAX_FLAT_PARAMS);
/// more spill to one pointer.
inline constexpr auto MaxFlatParams = 16U;

/// The most core results a synchronous function returns flat (definitions.py's MAX_FLAT_RESULTS);
/// more are returned through memory.
inline constexpr auto MaxFlatResults = 1U;

/// The most core parameters an async lowering passes flat (definitions.py's MAX_FLAT_ASYNC_PARAMS); more
/// spill to one pointer.
inline constexpr auto MaxFlatAsyncParams = 4U;

/// The most labels a `flags` type has at the pin (definitions.py's alignment_flags asserts
/// `0 < n <= 32`), all of them in one i32.
inline constexpr auto MaxFlagLabels = 32U;

/// The byte size every value type stays below, with 64-bit pointers (wasmparser 0.263.0's
/// MAX_WASM_VALUE_TYPE_BYTE_SIZE, src/limits.rs:82; CanonicalABI.md, "Element Size"): a spec
/// constant, not an embedder limit.
inline constexpr auto MaxValueByteSize = uint32_t { 1 } << 28U;

/// Whether a value type's flattening fits a synchronous function's flat parameters.
enum class FlatShape : uint8_t
{
    Fits,      ///< At most MaxFlatParams core values: Layout::flat holds all of them.
    Overflows, ///< More than MaxFlatParams: Layout::flat holds the first MaxFlatParams + 1 of them.
};

/// Whether a value type holds a pointer somewhere inside it (wasm-tools' contains_ptr): a string, a
/// list or a map, whose lifting and lowering need a memory.
enum class PointerContent : uint8_t
{
    None, ///< No pointer.
    Held, ///< A string, list or map somewhere inside it, itself included.
};

/// The type of a canonical memory's addresses (definitions.py's ptr_type): the pointers and lengths of
/// strings and lists, and `realloc`'s parameters and result, are of it (P12 D16).
enum class PointerType : uint8_t
{
    I32, ///< A 32-bit memory's.
    I64, ///< A 64-bit memory's (🐘).
};

/// One row of PointerTypeTable: a pointer type and what it makes of the canonical ABI.
struct PointerTypeRow
{
    PointerType type;           ///< The pointer type; equal to the row's index.
    uint8_t bytes;              ///< definitions.py's ptr_size: a pointer's and a length's bytes in memory.
    binary::CoreValueKind flat; ///< The core type a pointer or a length flattens to.
    uint64_t utf16Tag; ///< definitions.py's utf16_tag: the latin1+utf16 tag bit of a code unit count.
};

/// Every pointer type, one row per PointerType enumerator, in enumerator order.
inline constexpr auto PointerTypeTable = std::to_array<PointerTypeRow>({
    { .type = PointerType::I32,
      .bytes = 4,
      .flat = binary::CoreValueKind::I32,
      .utf16Tag = uint64_t { 1 } << 31U },
    { .type = PointerType::I64,
      .bytes = 8,
      .flat = binary::CoreValueKind::I64,
      .utf16Tag = uint64_t { 1 } << 63U },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: PointerTypeTable)
        {
            if (static_cast<std::size_t>(row.type) != index)
                return false;
            if (row.utf16Tag != uint64_t { 1 } << ((8U * row.bytes) - 1U))
                return false;
            ++index;
        }
        return true;
    }(),
    "PointerTypeTable must hold one row per PointerType, at the index of its enumerator");

/// The row of a pointer type.
/// @param type A pointer type.
/// @return Its row in PointerTypeTable.
[[nodiscard]] constexpr PointerTypeRow const& pointerTypeRow(PointerType type) noexcept
{
    return PointerTypeTable[static_cast<std::size_t>(type)];
}

/// How the canonical ABI lays out one value type (CanonicalABI.md, "Alignment", "Element Size" and
/// "Flattening"), for both pointer types: each 64-bit member is the 32-bit one's counterpart, and the
/// accessors below pick one by PointerType.
///
/// A compound's flat list is built from its children's and stops after MaxFlatParams + 1 entries, so
/// a type of exponentially many leaves costs a constant; its size and alignment are still exact. A
/// type without a pointer inside lays out the same for both pointer types, so its 64-bit flattening
/// and field offsets are not kept: the accessors answer with the 32-bit ones.
struct Layout
{
    uint32_t size = 0;                          ///< definitions.py's elem_size(t, 'i32').
    uint32_t alignment = 1;                     ///< definitions.py's alignment(t, 'i32').
    std::vector<binary::CoreValueKind> flat {}; ///< flatten_type(t) of i32, up to MaxFlatParams + 1 entries.
    FlatShape flatShape = FlatShape::Fits;      ///< Whether flat holds all of flatten_type(t).
    uint8_t discriminantBytes = 0;              ///< A variant's discriminant width (1, 2 or 4); else 0.
    std::vector<uint32_t> fieldOffsets {};      ///< A record's or a tuple's field offsets, in order.
    uint32_t payloadOffset = 0;                 ///< A variant's payload offset; else 0.
    uint32_t size64 = 0;                        ///< elem_size(t, 'i64'), which the size limit holds too.
    uint32_t alignment64 = 1;                   ///< alignment(t, 'i64').
    PointerContent pointers = PointerContent::None; ///< Whether a pointer is inside it.
    /// flatten_type(t) of i64, as flat; filled only when pointers is Held.
    std::vector<binary::CoreValueKind> flat64 {};
    FlatShape flatShape64 = FlatShape::Fits; ///< Whether flat64 holds all of it.
    std::vector<uint32_t> fieldOffsets64 {}; ///< fieldOffsets of i64; filled only when pointers is Held.
    uint32_t payloadOffset64 = 0;            ///< payloadOffset of i64.
    /// The worst-case elem_size(t), which the size limit holds (Binary.md): 64-bit pointers, and every borrow
    /// an i64 representation, as a lowering into the instance that defines a `(rep i64)` resource has it.
    uint32_t sizeWorst = 0;
    uint32_t alignmentWorst = 1; ///< The worst-case alignment(t), as sizeWorst's.

    /// Two layouts are equal when every member is.
    bool operator==(Layout const&) const = default;
};

/// A value type's size in memory (definitions.py's elem_size(t, ptr_type)).
/// @param layout The type's layout.
/// @param pointer The memory's pointer type.
/// @return Its size in bytes.
[[nodiscard]] inline uint32_t elementSize(Layout const& layout, PointerType pointer) noexcept
{
    return pointer == PointerType::I64 ? layout.size64 : layout.size;
}

/// A value type's alignment in memory (definitions.py's alignment(t, ptr_type)).
/// @param layout The type's layout.
/// @param pointer The memory's pointer type.
/// @return Its alignment, a power of two.
[[nodiscard]] inline uint32_t elementAlignment(Layout const& layout, PointerType pointer) noexcept
{
    return pointer == PointerType::I64 ? layout.alignment64 : layout.alignment;
}

/// A value type's flattening (definitions.py's flatten_type with a memory of @p pointer).
/// @param layout The type's layout.
/// @param pointer The memory's pointer type.
/// @return Its flat core types, up to MaxFlatParams + 1 of them.
[[nodiscard]] inline std::span<binary::CoreValueKind const> flattening(Layout const& layout,
                                                                       PointerType pointer) noexcept
{
    return pointer == PointerType::I64 && layout.pointers == PointerContent::Held ? layout.flat64
                                                                                  : layout.flat;
}

/// Whether a value type's flattening fits.
/// @param layout The type's layout.
/// @param pointer The memory's pointer type.
/// @return Whether flattening() holds all of it.
[[nodiscard]] inline FlatShape flatShapeOf(Layout const& layout, PointerType pointer) noexcept
{
    return pointer == PointerType::I64 && layout.pointers == PointerContent::Held ? layout.flatShape64
                                                                                  : layout.flatShape;
}

/// The offset of a record's or a tuple's field.
/// @param layout The record's layout.
/// @param pointer The memory's pointer type.
/// @param index A field's index (checked by the vector's precondition).
/// @return Its offset from the record's start.
[[nodiscard]] inline uint32_t fieldOffset(Layout const& layout,
                                          PointerType pointer,
                                          std::size_t index) noexcept
{
    return pointer == PointerType::I64 && layout.pointers == PointerContent::Held
               ? layout.fieldOffsets64[index]
               : layout.fieldOffsets[index];
}

/// The offset of a variant's payload.
/// @param layout The variant's layout.
/// @param pointer The memory's pointer type.
/// @return Its offset from the variant's start.
[[nodiscard]] inline uint32_t payloadOffsetOf(Layout const& layout, PointerType pointer) noexcept
{
    return pointer == PointerType::I64 ? layout.payloadOffset64 : layout.payloadOffset;
}

/// Why a value type has no layout.
enum class LayoutErrorCode : uint8_t
{
    ExceedsMaximumByteSize, ///< Its worst-case size (Layout::sizeWorst) reaches MaxValueByteSize.
    FlagsLabelCount,        ///< A `flags` of no label or of more than MaxFlagLabels.
};

/// One row of LayoutErrorMessages: an error and its text.
struct LayoutErrorRow
{
    LayoutErrorCode code;  ///< The error; equal to the row's index.
    std::string_view text; ///< Its message.
};

/// Every layout error, one row per LayoutErrorCode enumerator, in enumerator order. The size refusal
/// is wasm-tools 1.263.0's text, which the suites' `assert_invalid` expects.
inline constexpr auto LayoutErrorMessages = std::to_array<LayoutErrorRow>({
    { .code = LayoutErrorCode::ExceedsMaximumByteSize,
      .text = "value type's maximum in-memory size exceeds maximum byte size" },
    { .code = LayoutErrorCode::FlagsLabelCount, .text = "flags must have between 1 and 32 labels" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: LayoutErrorMessages)
        {
            if (static_cast<std::size_t>(row.code) != index)
                return false;
            ++index;
        }
        return true;
    }(),
    "LayoutErrorMessages must hold one row per LayoutErrorCode, at the index of its enumerator");

/// A value type the canonical ABI cannot lay out.
struct LayoutError
{
    LayoutErrorCode code = LayoutErrorCode::ExceedsMaximumByteSize; ///< Why.
    types::TypeId type {};                                          ///< The type refused.
    uint64_t value = 0; ///< For ExceedsMaximumByteSize the size reached; else the label count.

    /// Two errors are equal when every member is.
    bool operator==(LayoutError const&) const = default;
};

/// The message of a layout error.
/// @param code An error.
/// @return Its LayoutErrorMessages text.
[[nodiscard]] constexpr std::string_view layoutMessage(LayoutErrorCode code) noexcept
{
    return LayoutErrorMessages[static_cast<std::size_t>(code)].text;
}

/// The layouts of one arena's value types, by TypeId, each computed once from its children's.
///
/// An arena interns a type only after its children, so a type's id is above every child's, and
/// computing the layouts in id order is a post-order walk with no stack at all: no recursion, and
/// each type costs its own children and at most MaxFlatParams + 1 flat entries per child, whatever
/// the children share. steps() counts that work.
///
/// Wide borrow views. Lowered into the instance that defines a `(rep i64)` resource, a borrow of it is
/// that representation, not a handle (definitions.py's pass_rep_not_handle, component-model fed10b0): 8
/// bytes, 8-aligned, flattened to i64, and so are the types that hold one. A lift whose component defines
/// such resources lowers its parameters through a view of the table (addWideBorrows(), view()): a table
/// of its own whose layouts are this one's, but those of the types that hold a borrow of one of its
/// resources. Every other lowering reads this table itself, so a view costs nothing where none is made.
class LayoutTable
{
  public:
    /// An empty table for the arena @p arena.
    /// @param arena The identity of the arena whose types it lays out.
    explicit LayoutTable(types::TypeArenaId arena) noexcept: _arena { arena } {}

    /// Lays out every type @p arena added since the last call, in id order, in its views too.
    /// @param arena The arena the table was made for (checked).
    /// @return Nothing, or the first type that has no layout; the table then ends before that type,
    ///         and a later call refuses it again.
    [[nodiscard]] std::expected<void, LayoutError> extend(types::TypeArena const& arena);

    /// The view whose borrows of @p resources are their i64 representations, made and laid out up to this
    /// table's types if it is new (the same resources are the same view).
    /// @param arena The arena the table was made for (checked).
    /// @param resources The `(rep i64)` resources the lowering's instance defines; at least one.
    /// @return The view's index for view(), never 0; or the first type whose wide layout reaches
    ///         MaxValueByteSize.
    [[nodiscard]] std::expected<uint32_t, LayoutError> addWideBorrows(
        types::TypeArena const& arena, std::vector<types::ResourceTypeId> resources);

    /// A wide borrow view, or this table.
    /// @param index An index addWideBorrows() returned, or 0 for this table itself (checked).
    /// @return The view's table.
    [[nodiscard]] LayoutTable const& view(uint32_t index) const noexcept;

    /// The layout of a value type.
    /// @param id A type the table has laid out (checked).
    /// @return Its layout.
    [[nodiscard]] Layout const& operator[](types::TypeId id) const noexcept;

    /// Every layout, by TypeId.
    /// @return The layouts made so far.
    [[nodiscard]] std::span<Layout const> all() const noexcept { return _layouts; }

    /// The arena the table lays out.
    /// @return Its identity.
    [[nodiscard]] types::TypeArenaId arena() const noexcept { return _arena; }

    /// The work the layouts took: one step per type, per child read and per flat entry written.
    /// @return The steps so far.
    [[nodiscard]] uint64_t steps() const noexcept { return _steps; }

  private:
    /// A view for the borrows of @p resources (sorted), laid out by extendView().
    LayoutTable(types::TypeArenaId arena, std::vector<types::ResourceTypeId> resources) noexcept:
        _arena { arena }, _wideBorrows { std::move(resources) }
    {
    }

    /// Lays out the types of @p base this view does not have yet: a borrow of one of its resources as
    /// that representation, a type holding one from its children's view layouts, any other as @p base has
    /// it.
    [[nodiscard]] std::expected<void, LayoutError> extendView(types::TypeArena const& arena,
                                                              std::span<Layout const> base);

    types::TypeArenaId _arena;
    std::vector<Layout> _layouts {};
    uint64_t _steps = 0;
    /// A view's resources, whose borrows are their i64 representations; empty for a table.
    std::vector<types::ResourceTypeId> _wideBorrows {};
    /// A view's types laid out apart from the base table's, by TypeId: those that hold a wide borrow.
    std::vector<uint8_t> _widened {};
    /// A table's views; empty for a view.
    std::vector<std::unique_ptr<LayoutTable>> _views {};
};

/// The layouts of every value type of @p arena.
/// @param arena An arena.
/// @return Its layouts, or the first type that has none.
[[nodiscard]] std::expected<LayoutTable, LayoutError> computeLayouts(types::TypeArena const& arena);

/// Which way a function crosses the canonical ABI (definitions.py's flatten_functype `context`).
enum class FlattenContext : uint8_t
{
    Lift,  ///< `canon lift`: a core function made a component function.
    Lower, ///< `canon lower`: a component function made a core function.
};

/// A core function signature: its parameter and result types.
struct CoreSignature
{
    std::vector<binary::CoreValueKind> params {};  ///< The parameters, in order.
    std::vector<binary::CoreValueKind> results {}; ///< The results, in order.

    /// Two signatures are equal when their parameters and results are.
    bool operator==(CoreSignature const&) const = default;
};

/// Whether a function crosses the canonical ABI with the `async` option (definitions.py's `opts.async_`).
enum class AsyncOption : uint8_t
{
    Sync,  ///< No `async` option: the call blocks until it returns.
    Async, ///< The `async` option: a lift may suspend, a lower returns the subtask's status.
};

/// Whether an async lift names a `callback` (definitions.py's `opts.callback`): the stackless form,
/// whose core function returns a callback code, rather than the stackful one, which returns nothing.
enum class CallbackOption : uint8_t
{
    None,    ///< No `callback` option.
    Present, ///< A `callback` option.
};

/// The canonical options a function's core signature depends on (definitions.py's flatten_functype
/// `opts`).
struct AbiOptions
{
    AsyncOption async = AsyncOption::Sync;          ///< Whether it crosses with `async`.
    CallbackOption callback = CallbackOption::None; ///< Whether an async lift names a `callback`.
    PointerType pointer = PointerType::I32;         ///< The `memory` option's pointer type; I32 without one.
};

/// The options flattenFunction() keys a core signature on: the canonical options it depends on.
using FlattenOptions = AbiOptions;

/// Whether a function's parameters fit @p maxFlat flat core values, or spill to one pointer.
/// @param layouts The layouts of the arena that holds @p function's types.
/// @param function A function type.
/// @param pointer The memory's pointer type.
/// @param maxFlat The most flat parameters: MaxFlatParams, or MaxFlatAsyncParams for an async lower
///                (checked: at most MaxFlatParams, all a layout's flat list is known to hold).
/// @return Fits when the parameters' flattenings, concatenated, are at most @p maxFlat long.
[[nodiscard]] FlatShape flatParamsShape(LayoutTable const& layouts,
                                        types::FunctionTypeInfo const& function,
                                        PointerType pointer,
                                        uint32_t maxFlat);

/// The core signature of a function crossing with @p options (definitions.py's flatten_functype).
/// Without `async`: the parameters flat up to MaxFlatParams, else one pointer; the result flat up to
/// MaxFlatResults, else a pointer, returned by a lift and passed last by a lower. With `async`, a lift
/// takes its parameters so too and returns the callback code with a `callback`, else nothing; a lower
/// takes its parameters flat up to MaxFlatAsyncParams, else one pointer, then an out pointer for a
/// result, and returns the subtask's i32 status. Pointers, lengths and the spill and out pointers are of
/// @p options' pointer type. The function type's own `async` does not matter.
/// @param layouts The layouts of the arena that holds @p function's types.
/// @param function A function type.
/// @param options The canonical options it crosses with.
/// @param context Which way it crosses.
/// @return Its core signature.
[[nodiscard]] CoreSignature flattenFunction(LayoutTable const& layouts,
                                            types::FunctionTypeInfo const& function,
                                            FlattenOptions const& options,
                                            FlattenContext context);

} // namespace isoline::component::canonical
