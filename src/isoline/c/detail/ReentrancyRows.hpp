// SPDX-License-Identifier: Apache-2.0
//
// What a host function, or a finalizer, may call on the store it runs in (plan P17a, D7, and the P17b
// amendment's Task 8 for component stores): one row per family of C entry, and its outcome while a call into
// the store is in progress. A component store's callbacks are its host functions' (sync and async start),
// result producers, cancel callbacks, resource destroy callbacks, and stream producers and consumers; the
// wake callback runs on any thread and must not call in at all. docs/c-api.md publishes the table, and
// tests/c/reentrancy_test.c walks it, row by row, from inside a host function; the component rows are walked
// by src/isoline/c/ComponentReentrancy_test.cpp from inside each kind of component callback.
//
// The C layer refuses what a row refuses and nothing else: an entry that defines or instantiates asks
// refusalWhileRunning() of its family, and every other entry is allowed by its row. A store deleted inside a
// host function lives on until the outermost call into it returns, as every entry holds its store for the
// whole call (D3); a finalizer that store deletion runs finds the store gone (STORE_DELETED).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include <isoline/c/error.h>

namespace isoline::c::detail
{

/// A family of C entry, as the re-entrancy table groups them.
enum class Reentry : uint8_t
{
    Call,         ///< wasm_func_call(), isoline_func_call(), isoline_caller_invoke().
    Access,       ///< Global, table and memory accessors, the *_type() functions, host info, references.
    Grow,         ///< wasm_memory_grow(), wasm_table_grow(), isoline_*_grow().
    StoreDelete,  ///< wasm_store_delete().
    HandleDelete, ///< The *_delete() of a handle, wasm_engine_delete(), wasm_module_delete().
    Define,     ///< wasm_instance_new(), wasm_func_new*(), wasm_{memory,table,global}_new(), isoline_*_new().
    Interrupt,  ///< isoline_interrupt_handle_*().
    OtherStore, ///< Any call on another store.
    /// isoline_component_store_tick(), isoline_component_store_run_until(): the component store's loop.
    ComponentLoop,
    /// isoline_component_func_call_async(), isoline_call_cancel(), _state(), _take_results(), _delete().
    ComponentAsyncCall,
    ComponentStoreDelete, ///< isoline_component_store_delete().
    ComponentCall,        ///< isoline_component_func_call(): a synchronous call (P12 D12).
    ComponentInstantiate, ///< isoline_component_instantiate() on the same store.
    HostCompletion,       ///< isoline_host_completion_*(): an asynchronous host call's settlement.
    /// Value builders and readers, and the stream destinations, sources and wakers lent to a callback.
    ComponentValues,
    /// Any call on a component store from a callback its teardown runs (a resource's destroy, a finalizer).
    ComponentTeardown,
    /// isoline_wasi_host_run_until(), isoline_wasi_run_command(), isoline_component_store_new_wasi(): the
    /// WASI host's loop.
    WasiHost,
};

/// The last Reentry enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastReentry = Reentry::WasiHost;

/// What happens to a call of a family while a call into its store is in progress.
enum class ReentryOutcome : uint8_t
{
    Allowed,  ///< It runs; a call nests, charged against ISOLINE_LIMIT_NESTED_INVOCATIONS.
    Deferred, ///< It takes effect when the outermost call into the store returns.
    Refused,  ///< It is refused: REENTRANT_CALL, or NULL from a wasm_ function.
};

/// One row of the table: a family, what it covers, and its outcome. docs/c-api.md's table is written from
/// these rows (scripts/c-api-reentrancy-docs.py), and its lint fails while the two differ.
struct ReentrancyRow
{
    Reentry entry;          ///< The family.
    std::string_view calls; ///< The calls it covers, as docs/c-api.md lists them.
    ReentryOutcome outcome; ///< What happens to them while the store runs.
    std::string_view note;  ///< What the table says beside the outcome; empty for nothing.
};

/// The table, one row per Reentry, in enumerator order.
inline constexpr auto ReentrancyRows = std::to_array<ReentrancyRow>({
    { Reentry::Call,
      "wasm_func_call, isoline_func_call, isoline_caller_invoke",
      ReentryOutcome::Allowed,
      "a nested invocation, charged against ISOLINE_LIMIT_NESTED_INVOCATIONS" },
    { Reentry::Access,
      "global, table and memory accessors, *_type, host info, wasm_ref_*, wasm_foreign_new",
      ReentryOutcome::Allowed,
      "" },
    { Reentry::Grow,
      "wasm_memory_grow, wasm_table_grow, isoline_*_grow",
      ReentryOutcome::Allowed,
      "every engine sees the grown memory when the callback returns" },
    { Reentry::StoreDelete,
      "wasm_store_delete",
      ReentryOutcome::Deferred,
      "to the end of the outermost call into the store; every later call on the store is refused "
      "(STORE_DELETED)" },
    { Reentry::HandleDelete,
      "*_delete of a handle, wasm_engine_delete, wasm_module_delete",
      ReentryOutcome::Allowed,
      "" },
    { Reentry::Define,
      "wasm_instance_new, wasm_func_new*, wasm_{memory,table,global}_new, isoline_instance_new, "
      "isoline_func_new",
      ReentryOutcome::Refused,
      "REENTRANT_CALL, or NULL (and a trap from wasm_instance_new()), so that no store grows under an "
      "activation" },
    { Reentry::Interrupt, "isoline_interrupt_handle_*", ReentryOutcome::Allowed, "" },
    { Reentry::OtherStore, "calls on another store", ReentryOutcome::Allowed, "an independent unit" },
    { Reentry::ComponentLoop,
      "isoline_component_store_tick, isoline_component_store_run_until",
      ReentryOutcome::Refused,
      "REENTRANT_CALL: only the outermost caller runs a component store's loop" },
    { Reentry::ComponentAsyncCall,
      "isoline_component_func_call_async, isoline_call_cancel, isoline_call_state, "
      "isoline_call_take_results, "
      "isoline_call_delete",
      ReentryOutcome::Allowed,
      "a call started inside runs on in the outer loop" },
    { Reentry::ComponentStoreDelete,
      "isoline_component_store_delete",
      ReentryOutcome::Deferred,
      "to the end of the outermost entry into the store; its calls end FAILED, and every later call on the "
      "store is refused (STORE_DELETED)" },
    { Reentry::ComponentCall,
      "isoline_component_func_call",
      ReentryOutcome::Allowed,
      "a synchronous call into the store (P12 D12): the component model's may-enter rule decides, a trap if "
      "not" },
    { Reentry::ComponentInstantiate,
      "isoline_component_instantiate on the same store",
      ReentryOutcome::Refused,
      "REENTRANT_CALL, so that no store grows under a call" },
    { Reentry::HostCompletion,
      "isoline_host_completion_resolve, _fail, _cancelled, _on_cancel, _copy, _release",
      ReentryOutcome::Allowed,
      "a settlement is delivered in a later turn, or before the call returns when made during its start" },
    { Reentry::ComponentValues,
      "value builders and readers, isoline_stream_destination_*, isoline_stream_source_*, "
      "isoline_stream_waker_*",
      ReentryOutcome::Allowed,
      "" },
    { Reentry::ComponentTeardown,
      "any call on a component store from a callback its teardown runs",
      ReentryOutcome::Refused,
      "STORE_DELETED: the store is gone for every handle into it" },
    { Reentry::WasiHost,
      "isoline_wasi_host_run_until, isoline_component_store_new_wasi, from a callback the WASI host's loop "
      "runs",
      ReentryOutcome::Refused,
      "REENTRANT_CALL; from another thread while one drives the host, every call into its stores too" },
});

static_assert(
    [] {
        for (auto index = std::size_t { 0 }; auto const& row: ReentrancyRows)
            if (static_cast<std::size_t>(row.entry) != index++)
                return false;
        return ReentrancyRows.size() == static_cast<std::size_t>(LastReentry) + 1;
    }(),
    "ReentrancyRows: one row per Reentry, in order");

/// The outcome of @p entry's family while the store runs.
[[nodiscard]] constexpr auto reentryOutcome(Reentry entry) noexcept -> ReentryOutcome
{
    return ReentrancyRows[static_cast<std::size_t>(entry)].outcome;
}

} // namespace isoline::c::detail
