// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::compiler::machine
{

/// Whether a module's functions reload the InstanceContext register after every call (P5b Decision D7). A
/// cross-instance tail call (return_call_indirect, return_call_ref, a return_call of an import) leaves the
/// callee's context in the register when it returns to the tail caller's caller, so a module that holds one
/// keeps its context in a fixed frame slot (contextSlot()) and reloads it after every call; its internal
/// convention does not preserve the register (Registers.hpp's context-reload WasmInternal row). Every other
/// module keeps P5's code: a dispatched call already restores the register, and a direct call reaches only
/// the same instance. A module with a try_table keeps its context in the slot too: the unwinder reads a
/// catching frame's instance from it (execution::unwind(), P5b Decision D6). The store, the reloads and the
/// context-reload row's calls are what P5b Tasks 6 and 7 lower: until then a module's bit is set and its
/// frames reserve the slot, but no target uses either.
enum class ContextReload : uint8_t
{
    None,           ///< No cross-instance tail call and no try_table: the register is callee-saved, as in P5.
    AfterEveryCall, ///< Stored to the context slot at entry, reloaded from it after every call.
};

/// What a function's InstanceContext register holds when it returns: its caller's, which is its own (a direct
/// call reaches the caller's instance), unless a tail call through a row or of an import, its own or one of
/// the same module's functions it tail-calls, returned to its caller from another instance (P5b Decision D7).
/// Its own calls leave it as they found it: a dispatched call restores it, and a direct one reloads it
/// where its callee may leave another's.
enum class ReturnContext : uint8_t
{
    MayBeForeign, ///< Another instance's, maybe: a caller reloads its own after the call.
    Own,          ///< Its caller's: no reload after a call of it.
};

/// The last ContextReload enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastContextReload = ContextReload::AfterEveryCall;

/// Whether a function's frame keeps its InstanceContext in the context slot (contextSlot()), apart from
/// whether it reloads it after every call: a function of a ContextReload::AfterEveryCall module does both,
/// and a function may keep the slot without the reload row (P5b-b's try_table functions, whose landing pads
/// read it).
enum class ContextSlot : uint8_t
{
    None, ///< No slot: P5's frame.
    Kept, ///< The slot, ContextSlotBytes at its fixed frame-pointer offset.
};

/// The bytes of a frame's InstanceContext slot: one InstanceContext*, on every target.
inline constexpr auto ContextSlotBytes = uint64_t { 8 };

/// The bytes of the context slot a function of a module of @p reload takes in its frame: ContextSlotBytes for
/// AfterEveryCall, none for None.
/// @param reload The module's ContextReload.
/// @return The bytes.
[[nodiscard]] constexpr uint64_t contextSlotBytesOf(ContextReload reload) noexcept
{
    return reload == ContextReload::AfterEveryCall ? ContextSlotBytes : 0;
}

/// The context slot a function of a module of @p reload keeps by default: Kept for AfterEveryCall, None
/// otherwise.
/// @param reload The module's ContextReload.
/// @return Its ContextSlot.
[[nodiscard]] constexpr ContextSlot contextSlotOf(ContextReload reload) noexcept
{
    return contextSlotBytesOf(reload) != 0 ? ContextSlot::Kept : ContextSlot::None;
}

/// The bytes of a context slot of @p slot: ContextSlotBytes when Kept, none otherwise.
/// @param slot Whether the frame keeps the slot.
/// @return The bytes.
[[nodiscard]] constexpr uint64_t contextSlotBytesOf(ContextSlot slot) noexcept
{
    return slot == ContextSlot::Kept ? ContextSlotBytes : 0;
}

} // namespace isoline::compiler::machine
