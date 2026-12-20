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
    { .function = "wasi:io/streams#output-stream.check-write",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std reaches it only to report a panic" },
    { .function = "wasi:io/streams#output-stream.write",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std reaches it only to report a panic" },
    { .function = "wasi:io/streams#output-stream.blocking-flush",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std reaches it only to report a panic" },
    { .function = "wasi:cli/environment@0.2.9#get-environment",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.environmentIsTheContexts",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: Rust's std reaches it only to report a panic" },
    { .function = "wasi:cli/stderr@0.2.9#get-stderr",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std reaches it only to report a panic" },
    { .function = "wasi:io/error#error.to-debug-string",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.writeFailureDescribed",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest's standard stream fails" },
    { .function = "wasi:io/streams#input-stream.read",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdinReadsSkipsAndSplices",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std reads stdin through wasi:cli/stdin@0.3.2" },
    { .function = "wasi:io/streams#input-stream.blocking-read",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdinReadsSkipsAndSplices",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std reads stdin through wasi:cli/stdin@0.3.2" },
    { .function = "wasi:io/streams#input-stream.skip",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdinReadsSkipsAndSplices",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest skips input" },
    { .function = "wasi:io/streams#input-stream.blocking-skip",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdinReadsSkipsAndSplices",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest skips input" },
    { .function = "wasi:io/streams#input-stream.subscribe",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdinReadsSkipsAndSplices",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest polls stdin" },
    { .function = "wasi:io/streams#output-stream.blocking-write-and-flush",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std writes with check-write, write and blocking-flush" },
    { .function = "wasi:io/streams#output-stream.flush",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std flushes with blocking-flush" },
    { .function = "wasi:io/streams#output-stream.subscribe",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest polls an output-stream" },
    { .function = "wasi:io/streams#output-stream.write-zeroes",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest writes zeroes" },
    { .function = "wasi:io/streams#output-stream.blocking-write-zeroes-and-flush",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest writes zeroes" },
    { .function = "wasi:io/streams#output-stream.splice",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdinReadsSkipsAndSplices",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest splices" },
    { .function = "wasi:io/streams#output-stream.blocking-splice",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdinReadsSkipsAndSplices",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: no pinned guest splices" },
    { .function = "wasi:clocks/monotonic-clock@0.2.9#now",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.monotonicClockIsTheLoops",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: Rust's std reads the clock through wasi:clocks@0.3.2" },
    { .function = "wasi:clocks/monotonic-clock@0.2.9#resolution",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.monotonicClockIsTheLoops",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: Rust's std reads the clock through wasi:clocks@0.3.2" },
    { .function = "wasi:clocks/monotonic-clock@0.2.9#subscribe-instant",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.monotonicClockIsTheLoops",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: Rust's std sleeps through wasi:clocks@0.3.2" },
    { .function = "wasi:cli/environment@0.2.9#get-arguments",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.environmentIsTheContexts",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: Rust's std reads arguments through wasi:cli/environment@0.3.2" },
    { .function = "wasi:cli/environment@0.2.9#initial-cwd",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.environmentIsTheContexts",
      .services = Services::InMemory,
      .reason = "the 0.2.9 layer: Rust's std asks the working directory through wasi:cli/environment@0.3.2" },
    { .function = "wasi:cli/stdin@0.2.9#get-stdin",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdinReadsSkipsAndSplices",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std reads stdin through wasi:cli/stdin@0.3.2" },
    { .function = "wasi:cli/stdout@0.2.9#get-stdout",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.stdoutWritesReachTheFile",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std prints through wasi:cli/stdout@0.3.2" },
    { .function = "wasi:cli/terminal-stdin@0.2.9#get-terminal-stdin",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.terminalsOfFilesAreAbsent",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std asks for terminals through wasi:cli@0.3.2" },
    { .function = "wasi:cli/terminal-stdout@0.2.9#get-terminal-stdout",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.terminalsOfFilesAreAbsent",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std asks for terminals through wasi:cli@0.3.2" },
    { .function = "wasi:cli/terminal-stderr@0.2.9#get-terminal-stderr",
      .direction = BindingDirection::Import,
      .testName = "Wasi029Layer.terminalsOfFilesAreAbsent",
      .services = Services::Native,
      .reason = "the 0.2.9 layer: Rust's std asks for terminals through wasi:cli@0.3.2" },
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
