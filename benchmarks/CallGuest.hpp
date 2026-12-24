// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

/// What the host call benchmarks share (docs/design/typed-host-calls.md): the guest, the loop that times a
/// call of it, and the runners' command line. It links no library, so that Isoline's and Wasmtime's runners,
/// each a program of its own, time the same thing.
namespace isoline::benchmarks
{

/// `(module (func (export "run") (param i32) (result i32) (local.get 0)))`: a call that is all call.
inline constexpr auto IdentityModule = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00,       // magic, version
    0x01, 0x06, 0x01, 0x60, 0x01, 0x7F, 0x01, 0x7F,       // type: (i32) -> i32
    0x03, 0x02, 0x01, 0x00,                               // function 0: type 0
    0x07, 0x07, 0x01, 0x03, 'r',  'u',  'n',  0x00, 0x00, // export "run"
    0x0A, 0x06, 0x01, 0x04, 0x00, 0x20, 0x00, 0x0B,       // code: local.get 0
});

/// IdentityModule's export.
inline constexpr auto IdentityExport = std::string_view { "run" };

/// The other signatures whose calls are published beside IdentityModule's, each a call that is all call:
///     (module
///       (func (export "none"))
///       (func (export "mixed") (param i32 i64 f32 f64 i32 i64 f32 f64) (result i32) (local.get 4))
///       (func (export "swap") (param i32 i64) (result i64 i32) (local.get 1) (local.get 0))
///       (func (export "vector") (param v128) (result v128) (local.get 0)))
/// As `isoline compile` writes it.
inline constexpr auto ShapesModule = std::to_array<uint8_t>({
    // clang-format off
    0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x1C, 0x04, 0x60, 0x00, 0x00, 0x60, 0x08,
    0x7F, 0x7E, 0x7D, 0x7C, 0x7F, 0x7E, 0x7D, 0x7C,
    0x01, 0x7F, 0x60, 0x02, 0x7F, 0x7E, 0x02, 0x7E,
    0x7F, 0x60, 0x01, 0x7B, 0x01, 0x7B, 0x03, 0x05,
    0x04, 0x00, 0x01, 0x02, 0x03, 0x07, 0x20, 0x04,
    0x04, 0x6E, 0x6F, 0x6E, 0x65, 0x00, 0x00, 0x05,
    0x6D, 0x69, 0x78, 0x65, 0x64, 0x00, 0x01, 0x04,
    0x73, 0x77, 0x61, 0x70, 0x00, 0x02, 0x06, 0x76,
    0x65, 0x63, 0x74, 0x6F, 0x72, 0x00, 0x03, 0x0A,
    0x15, 0x04, 0x02, 0x00, 0x0B, 0x04, 0x00, 0x20,
    0x04, 0x0B, 0x06, 0x00, 0x20, 0x01, 0x20, 0x00,
    0x0B, 0x04, 0x00, 0x20, 0x00, 0x0B,
    // clang-format on
});

/// The guest-to-host benchmark's guest (docs/design/typed-host-functions.md): run(n) calls its import n
/// times, each given the last result plus one, so that an identity import makes run(n) return n.
///     (module
///       (import "host" "f" (func $f (param i32) (result i32)))
///       (func (export "run") (param $n i32) (result i32) (local $value i32)
///         (block (loop
///           (br_if 1 (i32.eqz (local.get $n)))
///           (local.set $value (call $f (i32.add (local.get $value) (i32.const 1))))
///           (local.set $n (i32.sub (local.get $n) (i32.const 1)))
///           (br 0)))
///         (local.get $value)))
inline constexpr auto GuestCallsModule = std::to_array<uint8_t>({
    // clang-format off
    0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00,             // magic, version
    0x01, 0x06, 0x01, 0x60, 0x01, 0x7F, 0x01, 0x7F,             // type: (i32) -> i32
    0x02, 0x0A, 0x01, 0x04, 'h', 'o', 's', 't', 0x01, 'f', 0x00, 0x00, // import "host" "f": type 0
    0x03, 0x02, 0x01, 0x00,                                     // function 1: type 0
    0x07, 0x07, 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x01,          // export "run": function 1
    0x0A, 0x25, 0x01, 0x23, 0x01, 0x01, 0x7F,                   // code: one body, one i32 local
    0x02, 0x40, 0x03, 0x40,                                     // block, loop
    0x20, 0x00, 0x45, 0x0D, 0x01,                               // br_if 1 (i32.eqz n)
    0x20, 0x01, 0x41, 0x01, 0x6A, 0x10, 0x00, 0x21, 0x01,       // value = f(value + 1)
    0x20, 0x00, 0x41, 0x01, 0x6B, 0x21, 0x00,                   // n = n - 1
    0x0C, 0x00, 0x0B, 0x0B,                                     // br 0, end, end
    0x20, 0x01, 0x0B,                                           // value
    // clang-format on
});

/// The other guest-to-host signatures published beside GuestCallsModule's
/// (docs/design/typed-host-functions.md), as text, which each runner compiles itself (Isoline's text
/// compiler, wasmtime_wat2wasm()): one loop per import, run_<name>(n) calling it n times, each call's
/// argument the last result plus one where it takes one, so that run_<name>(n) returns n. The context import
/// reads the caller's memory, whose first word is 0, and adds it.
inline constexpr auto GuestShapesText = std::string_view { R"((module
  (import "host" "none" (func $none))
  (import "host" "mixed" (func $mixed (param i32 i64 f32 f64 i32 i64 f32 f64) (result i32)))
  (import "host" "swap" (func $swap (param i32 i64) (result i64 i32)))
  (import "host" "vector" (func $vector (param v128) (result v128)))
  (import "host" "context" (func $context (param i32) (result i32)))
  (memory (export "memory") 1)
  (func (export "run_none") (param $n i32) (result i32) (local $value i32)
    (block (loop
      (br_if 1 (i32.eqz (local.get $n)))
      (call $none)
      (local.set $value (i32.add (local.get $value) (i32.const 1)))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br 0)))
    (local.get $value))
  (func (export "run_mixed") (param $n i32) (result i32) (local $value i32)
    (block (loop
      (br_if 1 (i32.eqz (local.get $n)))
      (local.set $value (call $mixed (i32.const 1) (i64.const 2) (f32.const 3) (f64.const 4)
                                     (i32.add (local.get $value) (i32.const 1))
                                     (i64.const 6) (f32.const 7) (f64.const 8)))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br 0)))
    (local.get $value))
  (func (export "run_swap") (param $n i32) (result i32) (local $value i32)
    (block (loop
      (br_if 1 (i32.eqz (local.get $n)))
      (call $swap (i32.add (local.get $value) (i32.const 1)) (i64.const 2))
      (local.set $value)
      (drop)
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br 0)))
    (local.get $value))
  (func (export "run_vector") (param $n i32) (result i32) (local $value i32)
    (block (loop
      (br_if 1 (i32.eqz (local.get $n)))
      (local.set $value (i32x4.extract_lane 0
        (call $vector (i32x4.splat (i32.add (local.get $value) (i32.const 1))))))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br 0)))
    (local.get $value))
  (func (export "run_context") (param $n i32) (result i32) (local $value i32)
    (block (loop
      (br_if 1 (i32.eqz (local.get $n)))
      (local.set $value (call $context (i32.add (local.get $value) (i32.const 1))))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br 0)))
    (local.get $value)))
)" };

/// GuestCallsModule's import's module name.
inline constexpr auto GuestCallsImportModule = std::string_view { "host" };
/// GuestCallsModule's import's name.
inline constexpr auto GuestCallsImportName = std::string_view { "f" };
/// GuestCallsModule's export.
inline constexpr auto GuestCallsExport = std::string_view { "run" };

/// The nested-call benchmark's guest (#416, milestone 2): guest to host to guest. run(n) calls its import h n
/// times, each given the last result plus one, as GuestCallsModule's run does; h calls the export down back,
/// and down(k) returns k at k == 0, else what h(k) returns. NestedHops is the host's side of h.
///     (module
///       (import "host" "h" (func $h (param i32) (result i32)))
///       (func (export "run") (param $n i32) (result i32) (local $value i32)
///         (block (loop
///           (br_if 1 (i32.eqz (local.get $n)))
///           (local.set $value (call $h (i32.add (local.get $value) (i32.const 1))))
///           (local.set $n (i32.sub (local.get $n) (i32.const 1)))
///           (br 0)))
///         (local.get $value))
///       (func (export "down") (param $k i32) (result i32)
///         (if (result i32) (i32.eqz (local.get $k))
///           (then (local.get $k))
///           (else (call $h (local.get $k))))))
inline constexpr auto NestedCallsModule = std::to_array<uint8_t>({
    // clang-format off
    0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00,             // magic, version
    0x01, 0x06, 0x01, 0x60, 0x01, 0x7F, 0x01, 0x7F,             // type: (i32) -> i32
    0x02, 0x0A, 0x01, 0x04, 'h', 'o', 's', 't', 0x01, 'h', 0x00, 0x00, // import "host" "h": type 0
    0x03, 0x03, 0x02, 0x00, 0x00,                               // functions 1 and 2: type 0
    0x07, 0x0E, 0x02,                                           // two exports:
    0x03, 'r', 'u', 'n', 0x00, 0x01,                            //   "run": function 1
    0x04, 'd', 'o', 'w', 'n', 0x00, 0x02,                       //   "down": function 2
    0x0A, 0x35, 0x02,                                           // code: two bodies
    0x23, 0x01, 0x01, 0x7F,                                     // run: one i32 local
    0x02, 0x40, 0x03, 0x40,                                     // block, loop
    0x20, 0x00, 0x45, 0x0D, 0x01,                               // br_if 1 (i32.eqz n)
    0x20, 0x01, 0x41, 0x01, 0x6A, 0x10, 0x00, 0x21, 0x01,       // value = h(value + 1)
    0x20, 0x00, 0x41, 0x01, 0x6B, 0x21, 0x00,                   // n = n - 1
    0x0C, 0x00, 0x0B, 0x0B,                                     // br 0, end, end
    0x20, 0x01, 0x0B,                                           // value
    0x0F, 0x00,                                                 // down: no locals
    0x20, 0x00, 0x45, 0x04, 0x7F,                               // if (result i32) (i32.eqz k)
    0x20, 0x00,                                                 //   k
    0x05, 0x20, 0x00, 0x10, 0x00,                               // else h(k)
    0x0B, 0x0B,                                                 // end, end
    // clang-format on
});

/// NestedCallsModule's import's module name.
inline constexpr auto NestedCallsImportModule = std::string_view { "host" };
/// NestedCallsModule's import's name.
inline constexpr auto NestedCallsImportName = std::string_view { "h" };
/// NestedCallsModule's export that loops over the calls of its import.
inline constexpr auto NestedCallsRunExport = std::string_view { "run" };
/// NestedCallsModule's export that the import calls back.
inline constexpr auto NestedCallsDownExport = std::string_view { "down" };
/// The deep nested-call kinds' depth: below the default StoreLimits::maxNestedInvocations (100), and far
/// inside Wasmtime's default stack.
inline constexpr auto NestedCallsDeepDepth = uint32_t { 32 };

/// The host's side of NestedCallsModule's import h, at a depth: one call of run's makes depth hops, each a
/// call of h and the call of down it makes. The first hop, h's call from run, calls down(depth - 1); every
/// other, h(k) from down(k), calls down(k - 1), so down(k) returns k. The first returns its argument plus
/// depth - 1, so that each of run's calls adds depth to its value: run(n) returns its hop count, n × depth.
class NestedHops
{
  public:
    /// @param depth The hops per call of run's; at least 1.
    explicit NestedHops(uint32_t depth) noexcept: _depth { depth } {}

    /// One call of h.
    /// @param argument h's argument.
    /// @param down Calls down: `uint32_t(uint32_t k)`.
    /// @return What h returns.
    template <typename Down>
    [[nodiscard]] uint32_t operator()(uint32_t argument, Down&& down)
    {
        if (_openChains != 0)
            return 1 + down(argument - 1);
        ++_openChains;
        auto const below = down(_depth - 1);
        --_openChains;
        return argument + below;
    }

  private:
    uint32_t _depth;
    uint32_t _openChains = 0; ///< The calls of run's under way: 1 inside one, else 0.
};

/// Whether @p hops hops can be timed at @p depth by timeNestedCalls(): its short run and its long run each a
/// whole number of run's calls.
/// @param hops How many hops.
/// @param depth The hops per call of run's.
/// @return Whether @p hops is a positive multiple of 10 × @p depth.
[[nodiscard]] constexpr bool isNestedHopCount(uint32_t hops, uint32_t depth) noexcept
{
    return hops != 0 && depth != 0 && hops % (10 * depth) == 0;
}

/// What timeCalls() measured.
struct CallTime
{
    double nanoseconds = 0; ///< The wall clock per call.
    uint32_t checksum = 0; ///< The last call's result: the number of calls, where each returned its argument.
};

/// Times @p calls calls of @p call, each given the last one's result plus one, so that no call can be left
/// out or run ahead of the one before it.
/// @param calls How many; at least 1.
/// @param call `uint32_t(uint32_t)`.
/// @return The time of one, and the checksum.
template <typename Call>
[[nodiscard]] CallTime timeCalls(uint32_t calls, Call&& call)
{
    auto value = uint32_t { 0 };
    auto const start = std::chrono::steady_clock::now();
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, calls))
        value = call(value + 1);
    auto const elapsed = std::chrono::steady_clock::now() - start;
    return CallTime { .nanoseconds = std::chrono::duration<double, std::nano> { elapsed }.count() / calls,
                      .checksum = value };
}

/// Times one guest-to-host call: @p run, `uint32_t(uint32_t n)`, makes n calls in the guest and returns the
/// checksum. A run of a tenth of @p calls to warm up, then one of a tenth and one of @p calls timed, so that
/// what a run costs besides its calls (the host's call of run, its return) drops out of their difference.
/// @param calls How many; at least 10.
/// @param run `uint32_t(uint32_t)`.
/// @return The time of one call, and the long run's checksum: @p calls, where the import returns its
/// argument.
template <typename Run>
[[nodiscard]] CallTime timeGuestCalls(uint32_t calls, Run&& run)
{
    auto const timed = [&](uint32_t count) {
        auto const start = std::chrono::steady_clock::now();
        auto const checksum = run(count);
        return std::pair {
            std::chrono::duration<double, std::nano> { std::chrono::steady_clock::now() - start }, checksum
        };
    };
    auto const few = calls / 10;
    // Untimed first: the one-time costs of a first run would otherwise land in the short run, which is
    // subtracted, and bias the call low.
    std::ignore = run(few);
    auto const shortRun = timed(few);
    auto const longRun = timed(calls);
    return CallTime { .nanoseconds = (longRun.first - shortRun.first).count() / (calls - few),
                      .checksum = longRun.second };
}

/// Times one hop of NestedCallsModule (NestedHops) as timeGuestCalls() times a guest-to-host call: @p run,
/// `uint32_t(uint32_t n)`, makes n calls of run's, each @p depth hops, and returns the checksum.
/// @param hops How many; isNestedHopCount() of @p hops and @p depth.
/// @param depth The hops per call of run's.
/// @param run `uint32_t(uint32_t)`.
/// @return The time of one hop, and the long run's checksum: @p hops.
template <typename Run>
[[nodiscard]] CallTime timeNestedCalls(uint32_t hops, uint32_t depth, Run&& run)
{
    return timeGuestCalls(hops, [&](uint32_t count) { return run(count / depth); });
}

/// A runner's command line: `<kind> <calls>`.
struct CallArguments
{
    std::string_view kind; ///< Which call to time.
    uint32_t calls = 0;    ///< How often.
};

/// The command line @p arguments, the program's name first.
/// @param arguments As main() has them.
/// @return The arguments; nothing where they are not a kind and a positive number.
[[nodiscard]] inline std::optional<CallArguments> callArgumentsOf(std::span<char const* const> arguments)
{
    if (arguments.size() != 3)
        return std::nullopt;
    auto const number = std::string_view { arguments[2] };
    auto parsed = CallArguments { .kind = arguments[1], .calls = 0 };
    auto const [end, error] = std::from_chars(number.data(), number.data() + number.size(), parsed.calls);
    if (error != std::errc {} || end != number.data() + number.size() || parsed.calls == 0)
        return std::nullopt;
    return parsed;
}

} // namespace isoline::benchmarks
