// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <format>
#include <string>
#include <string_view>

// Commands whose component has threads of its own (`thread.new-indirect`), in the text format.
namespace isoline::cli::testing
{

/// A wasi:cli/command component. @p functions is the text of its core module's functions, which define
/// `$worker`, of one i32, and export `run`; they may call `$new`, `$index`, `$resume-later`, `$suspend`,
/// `$yield` and `$return` (task.return of the command's result), and use the global `$done`.
/// @param functions The functions.
/// @return The component's text.
[[nodiscard]] inline std::string threadedCommand(std::string_view functions)
{
    return std::format(R"((component
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (core type $start (func (param i32)))
  (alias core export $libc "t" (core table $t))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $index (canon thread.index))
  (core func $resume-later (canon thread.resume-later))
  (core func $suspend (canon thread.suspend))
  (core func $yield (canon thread.yield))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "t" (table 1 funcref))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "index" (func $index (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "suspend" (func $suspend (result i32)))
    (import "" "yield" (func $yield (result i32)))
    (import "" "return" (func $return (param i32)))
    (global $done (mut i32) (i32.const 0))
    (elem (i32.const 0) func $worker)
    {})
  (core instance $i (instantiate $m (with "" (instance
    (export "t" (table $t))
    (export "new" (func $new))
    (export "index" (func $index))
    (export "resume-later" (func $resume-later))
    (export "suspend" (func $suspend))
    (export "yield" (func $yield))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))",
                       functions);
}

/// The first thread starts a second one and yields until that has recorded its work; the command succeeds if
/// it has.
inline constexpr auto RecordingThread = std::string_view { R"(
    (func $record (param $value i32) (global.set $done (local.get $value)))
    (func $worker (param $argument i32) (call $record (i32.add (local.get $argument) (i32.const 1))))
    (func $waits
      (loop $again (drop (call $yield)) (br_if $again (i32.eqz (global.get $done)))))
    (func (export "run")
      (call $resume-later (call $new (i32.const 0) (i32.const 41)))
      (call $waits)
      (call $return (i32.ne (global.get $done) (i32.const 42))))
)" };

/// Each thread suspends once and is resumed by the other.
inline constexpr auto SuspendingThreads = std::string_view { R"(
    (func $worker (param $first i32)
      (call $resume-later (local.get $first))
      (drop (call $suspend))
      (global.set $done (i32.const 1)))
    (func (export "run")
      (local $second i32)
      (local.set $second (call $new (i32.const 0) (call $index)))
      (call $resume-later (local.get $second))
      (drop (call $suspend))
      (call $resume-later (local.get $second))
      (loop $again (drop (call $yield)) (br_if $again (i32.eqz (global.get $done))))
      (call $return (i32.const 0)))
)" };

/// The command has its result while the second thread still has work, which is never done: the run ends with
/// the result. Were it done, the thread would trap.
inline constexpr auto ThreadCutShort = std::string_view { R"(
    (func $worker (param i32)
      (drop (call $yield))
      (drop (call $yield))
      (unreachable))
    (func (export "run")
      (call $resume-later (call $new (i32.const 0) (i32.const 0)))
      (call $return (i32.const 0)))
)" };

/// The second thread traps while the first waits for it.
inline constexpr auto TrappingThread = std::string_view { R"(
    (func $worker (param i32) (unreachable))
    (func (export "run")
      (call $resume-later (call $new (i32.const 0) (i32.const 0)))
      (loop $again (drop (call $yield)) (br_if $again (i32.eqz (global.get $done))))
      (call $return (i32.const 0)))
)" };

} // namespace isoline::cli::testing
