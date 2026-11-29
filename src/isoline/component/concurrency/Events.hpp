// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>
#include <utility>

#include <isoline/component/canonical/Trap.hpp>

namespace isoline::component::concurrency
{

// The codes the canonical ABI's concurrency built-ins exchange with core code (definitions.py at the pinned
// f78ac03c, whose lines the citations below give), and how two of them share one i32: a four-bit code below a
// payload.

/// What an event delivered to a waiting task is about (definitions.py:715 EventCode).
enum class EventCode : uint8_t
{
    None = 0,          ///< No event: what waitable-set.poll returns when none is pending.
    Subtask = 1,       ///< A subtask's state changed; the payload is its state.
    StreamRead = 2,    ///< A stream read finished; the payload is its packed CopyResult.
    StreamWrite = 3,   ///< A stream write finished; the payload is its packed CopyResult.
    FutureRead = 4,    ///< A future read finished; the payload is its CopyResult.
    FutureWrite = 5,   ///< A future write finished; the payload is its CopyResult.
    TaskCancelled = 6, ///< The task's caller requested its cancellation.
};

/// What a callback-ABI task's core function asks for when it returns (definitions.py:2127 CallbackCode).
enum class CallbackCode : uint8_t
{
    Exit = 0,  ///< The task is done.
    Yield = 1, ///< Call back once other tasks had a turn.
    Wait = 2,  ///< Call back with the next event of the waitable set its payload names.
};

/// The last CallbackCode enumerator: a code past it traps (definitions.py:2135).
inline constexpr auto LastCallbackCode = CallbackCode::Wait;

/// How a stream or future copy ended (definitions.py:1023 CopyResult).
enum class CopyResult : uint8_t
{
    Completed = 0, ///< It copied what it could, and the other end is still there.
    Dropped = 1,   ///< The other end was dropped.
    Cancelled = 2, ///< It was cancelled.
};

/// What an `async` built-in returns when the operation did not finish at once (definitions.py:2374).
inline constexpr uint32_t Blocked = 0xffff'ffffU;

/// The i32s that hold a code and a payload together.
enum class Packing : uint8_t
{
    CallbackResult, ///< A callback's result: its CallbackCode, then the waitable set's index.
    CopyResult,     ///< A finished stream copy: its CopyResult, then the elements copied.
    SubtaskState,   ///< An async lower's result: the subtask's state, then its index.
};

/// The last Packing enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastPacking = Packing::SubtaskState;

/// One row of PackingTable: how one i32 holds a code and a payload, `code | payload << shift`.
struct PackingRow
{
    Packing packing;       ///< The packing; equal to the row's index.
    std::string_view what; ///< What it packs, as definitions.py names it.
    uint32_t shift;        ///< Where the payload starts.
    uint32_t mask;         ///< The code's bits, below the payload.
};

/// Every packing, in enumerator order. Each payload is below 2^28 (the tables' and buffers' MAX_LENGTH),
/// so it fits above four bits of code.
inline constexpr auto PackingTable = std::to_array<PackingRow>({
    { .packing = Packing::CallbackResult,
      .what = "callback code | waitable set << 4",
      .shift = 4,
      .mask = 0xfU },
    { .packing = Packing::CopyResult, .what = "copy result | progress << 4", .shift = 4, .mask = 0xfU },
    { .packing = Packing::SubtaskState,
      .what = "subtask state | subtask index << 4",
      .shift = 4,
      .mask = 0xfU },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: PackingTable)
        {
            // The mask is the bits below the shift, so that a code and a payload never overlap.
            if (static_cast<std::size_t>(row.packing) != index || row.shift == 0 || row.shift >= 32
                || row.mask != (1U << row.shift) - 1U)
                return false;
            ++index;
        }
        return index == static_cast<std::size_t>(LastPacking) + 1;
    }(),
    "PackingTable must hold one row per Packing, at the index of its enumerator, its mask below its shift");

/// The row of @p packing.
/// @param packing A packing.
/// @return Its PackingTable row.
[[nodiscard]] constexpr PackingRow const& packingRow(Packing packing) noexcept
{
    return PackingTable[static_cast<std::size_t>(packing)];
}

/// A code and a payload, unpacked.
struct Unpacked
{
    uint32_t code = 0;    ///< The low bits.
    uint32_t payload = 0; ///< The bits above them.

    /// Two are equal when both members are.
    bool operator==(Unpacked const&) const = default;
};

/// Packs @p code and @p payload as @p packing has it.
/// @param packing The packing.
/// @param code The code: within the row's mask (checked).
/// @param payload The payload: within the bits above the shift (checked).
/// @return `code | payload << shift`.
[[nodiscard]] uint32_t pack(Packing packing, uint32_t code, uint32_t payload) noexcept;

/// Unpacks @p packed as @p packing has it.
/// @param packing The packing.
/// @param packed The i32.
/// @return Its code and payload.
[[nodiscard]] Unpacked unpack(Packing packing, uint32_t packed) noexcept;

/// A callback's result, unpacked (definitions.py:2133 unpack_callback_result).
/// @param packed What the callback-ABI core function returned.
/// @return Its code and the waitable set's index; a code past LastCallbackCode traps
///         "unsupported callback code".
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<std::pair<CallbackCode, uint32_t>, canonical::Trap> unpackCallbackResult(
    uint32_t packed);

} // namespace isoline::component::concurrency
