// SPDX-License-Identifier: Apache-2.0
#pragma once

// The one module of context slot imports the object, component and fuzz tests share. No test framework: the
// fuzz targets include it.

#include <array>
#include <string_view>

#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::runtime::testing
{

/// A module that keeps its stack pointer as a wasm32-wasip3 program does, through an import that gets it and
/// one that sets it: run() raises it by 41 and is one more than it then is.
inline constexpr auto ContextSlotModule = std::string_view { R"((module
    (import "env" "__wasm_get_stack_pointer" (func (result i32)))
    (import "env" "__wasm_set_stack_pointer" (func (param i32)))
    (func (export "run") (result i32)
      (call 1 (i32.add (call 0) (i32.const 41)))
      (i32.add (call 0) (i32.const 1)))))" };

/// ContextSlotModule's fields, between its `(module` and its last parenthesis: for a module with a name.
inline constexpr auto ContextSlotModuleFields = ContextSlotModule.substr(
    std::string_view { "(module" }.size(), ContextSlotModule.size() - std::string_view { "(module)" }.size());

/// ContextSlotModule's imports as accesses of slot 0: the list it is loaded with where a component binds them
/// so.
inline constexpr auto ContextSlotModuleList = std::to_array<ContextSlotImport>({
    { .function = 0,
      .access = { .direction = ContextSlotDirection::Get, .width = ContextSlotWidth::Bits32, .slot = 0 } },
    { .function = 1,
      .access = { .direction = ContextSlotDirection::Set, .width = ContextSlotWidth::Bits32, .slot = 0 } },
});

} // namespace isoline::runtime::testing
