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
/// the same instance. The store, the reloads and the context-reload row's calls are what P5b Tasks 6 and 7
/// lower: until then a module's bit is set and its frames reserve the slot, but no target uses either.
enum class ContextReload : uint8_t
{
    None,           ///< No cross-instance tail call: the register is callee-saved, as in P5.
    AfterEveryCall, ///< Stored to the context slot at entry, reloaded from it after every call.
};

/// The last ContextReload enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastContextReload = ContextReload::AfterEveryCall;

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

} // namespace isoline::compiler::machine
