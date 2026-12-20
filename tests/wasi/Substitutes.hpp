// SPDX-License-Identifier: Apache-2.0
#pragma once
// The mechanical 100 % check's rows (P14a D11, Task 19): what the wasi-testsuite run does not reach, with the
// Catch2 test that covers it instead and why the suite cannot. scripts/wasi-coverage.py reads this file's
// rows by their text, and Coverage_test.cpp checks them against the WIT, the bound functions and the tests:
// each row's fields named and in this order.
//
// The obligations are two tables, never one count: WASI 0.3.2's functions in scope, and the functions of the
// 14 WASI 0.2.9 interfaces D13's exception serves (docs/conformance.md). A row of either is a substitute
// alike.

#include <array>
#include <cstdint>
#include <string_view>

#include <isoline/component/api/Bindings.hpp>

namespace isoline::wasi::conformance
{

/// What a substitute test runs over.
enum class Services : uint8_t
{
    InMemory, ///< The in-memory test doubles of WasiFixture.
    Native,   ///< The host's own file system, standard streams or terminals.
};

/// One obligation the suite does not reach, and the test that covers it.
struct SubstituteRow
{
    std::string_view function;                         ///< The bound path, as BoundFunctions spells it.
    component::api::typed::BindingDirection direction; ///< Import or export.
    std::string_view testName; ///< The Catch2 test of isoline_wasi_test that covers it.
    Services services;         ///< What the test runs over.
    std::string_view reason;   ///< Why the suite does not reach it.
};

using component::api::typed::BindingDirection;

/// Every substitute.
inline constexpr auto Substitutes = std::to_array<SubstituteRow>({
    { .function = "wasi:cli/exit#exit-with-code",
      .direction = BindingDirection::Import,
      .testName = "Exit.withCodeRecorded",
      .services = Services::InMemory,
      .reason = "no pinned guest exits with a code" },
    { .function = "wasi:filesystem/types#descriptor.readlink-at",
      .direction = BindingDirection::Import,
      .testName = "Escape.readlinkAnswersInsideTheGrant",
      .services = Services::Native,
      .reason = "no pinned guest reads a link" },
    { .function = "wasi:cli/exit@0.2.9#exit",
      .direction = BindingDirection::Import,
      .testName = "Wasi029.exitIsTheContexts",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: Rust's std exits through wasi:cli/exit@0.3.2" },
    { .function = "wasi:clocks/monotonic-clock@0.2.9#subscribe-duration",
      .direction = BindingDirection::Import,
      .testName = "Wasi029.sleepSuspendsTheGuestNotTheStore",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: Rust's std sleeps through wasi:clocks@0.3.2" },
    { .function = "wasi:io/poll#poll",
      .direction = BindingDirection::Import,
      .testName = "Wasi029.pollReturnsTheReadyOnes",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: no pinned guest polls" },
    { .function = "wasi:io/poll#pollable.block",
      .direction = BindingDirection::Import,
      .testName = "Wasi029.sleepSuspendsTheGuestNotTheStore",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: no pinned guest blocks on a pollable" },
    { .function = "wasi:io/poll#pollable.ready",
      .direction = BindingDirection::Import,
      .testName = "Wasi029.writerDrainsBetweenCalls",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: no pinned guest asks a pollable" },
});

/// An interface prefix whose functions touch the host, so that a substitute must run over native services.
struct ServiceRequirementRow
{
    std::string_view interfacePrefix; ///< A prefix of the bound path.
    Services required;                ///< What a substitute of it must run over.
};

/// Every prefix that needs native services. wasi:io/streams is the 0.2.9 layer's standard streams and nothing
/// else.
inline constexpr auto ServiceRequirementRows = std::to_array<ServiceRequirementRow>({
    { .interfacePrefix = "wasi:filesystem/", .required = Services::Native },
    { .interfacePrefix = "wasi:cli/std", .required = Services::Native },
    { .interfacePrefix = "wasi:cli/terminal-", .required = Services::Native },
    { .interfacePrefix = "wasi:io/streams", .required = Services::Native },
});

} // namespace isoline::wasi::conformance
