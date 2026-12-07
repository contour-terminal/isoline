// SPDX-License-Identifier: Apache-2.0
//
// isoline-benchmark-memory-paths <guest> <iterations>
//
// Runs one of the guests below on the interpreter: run(iterations), once. Neither uses threads; they measure
// the interpreter's memory paths that the threads proposal touched, so that a change to them is measured on
// code that never shares a memory:
//
//   multi-memory         loads, stores, memory.size and memory.fill of a memory other than memory 0
//                        (LoadIndexed, StoreIndexed and the generic bulk path).
//   cross-instance-call  a call into another instance and back, each switching memory 0 (loadMemory0()).
//
// Under callgrind, pinned to a core of its own, the instruction count of one iteration is the difference of
// two runs over the difference of their iterations, which cancels the load and the instantiation:
//
//   taskset -c 6 valgrind --tool=callgrind isoline-benchmark-memory-paths multi-memory 0
//   taskset -c 6 valgrind --tool=callgrind isoline-benchmark-memory-paths multi-memory 1000000
//
// Prints run()'s checksum, so that no iteration is dead.
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <format>
#include <iostream>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

/// The multi-memory guest: every iteration stores to and loads from memory 1, reads its size and fills
/// 16 of its bytes.
constexpr auto MultiMemoryGuest = std::string_view { R"wat(
(module
  (memory 1)
  (memory 1)
  (func (export "run") (param $n i32) (result i32)
    (local $i i32) (local $sum i32)
    (block $done
      (br_if $done (i32.eqz (local.get $n)))
      (loop $next
        (i32.store 1 (i32.and (i32.mul (local.get $i) (i32.const 4)) (i32.const 0xfffc)) (local.get $i))
        (local.set $sum
          (i32.add (local.get $sum)
                   (i32.load 1 (i32.and (i32.mul (local.get $i) (i32.const 12)) (i32.const 0xfffc)))))
        (local.set $sum (i32.add (local.get $sum) (memory.size 1)))
        (memory.fill 1 (i32.and (local.get $i) (i32.const 0xff00)) (local.get $i) (i32.const 16))
        (br_if $next (i32.lt_u (local.tee $i (i32.add (local.get $i) (i32.const 1))) (local.get $n)))))
    (local.get $sum)))
)wat" };

/// The callee of the cross-instance-call guest: adds its argument to a word of its own memory.
constexpr auto CalleeGuest = std::string_view { R"wat(
(module
  (memory 1)
  (func (export "bump") (param $value i32) (result i32)
    (i32.store (i32.const 0) (i32.add (i32.load (i32.const 0)) (local.get $value)))
    (i32.load (i32.const 0))))
)wat" };

/// The caller of the cross-instance-call guest: every iteration calls the callee, then stores to its own
/// memory 0.
constexpr auto CallerGuest = std::string_view { R"wat(
(module
  (import "callee" "bump" (func $bump (param i32) (result i32)))
  (memory 1)
  (func (export "run") (param $n i32) (result i32)
    (local $i i32) (local $sum i32)
    (block $done
      (br_if $done (i32.eqz (local.get $n)))
      (loop $next
        (local.set $sum (i32.add (local.get $sum) (call $bump (local.get $i))))
        (i32.store (i32.const 8) (local.get $sum))
        (br_if $next (i32.lt_u (local.tee $i (i32.add (local.get $i) (i32.const 1))) (local.get $n)))))
    (i32.load (i32.const 8))))
)wat" };

/// One guest: its name on the command line, and the modules it instantiates in order, each importing the
/// exports of the one before it under the module name "callee"; the last one's run() is called.
struct MemoryPathGuest
{
    std::string_view name; ///< As the command line spells it.
    std::array<std::string_view, 2>
        modules; ///< Its modules' text, in instantiation order; empty when unused.
};

/// The guests.
constexpr auto MemoryPathGuests = std::to_array<MemoryPathGuest>({
    { .name = "multi-memory", .modules = { MultiMemoryGuest, {} } },
    { .name = "cross-instance-call", .modules = { CalleeGuest, CallerGuest } },
});

/// Runs @p guest's run(@p iterations) on the interpreter.
/// @return Its checksum, or nothing where a step failed (reported on stderr).
std::optional<uint32_t> runGuest(MemoryPathGuest const& guest, uint32_t iterations)
{
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto imports = isoline::api::Imports {};
    auto last = std::optional<isoline::api::Instance> {};
    for (auto const text: guest.modules | std::views::filter([](auto text) { return !text.empty(); }))
    {
        auto const bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
        if (!bytes)
        {
            std::cerr << "the guest's text does not compile\n";
            return std::nullopt;
        }
        auto const module = engine.load(*bytes);
        if (!module)
        {
            std::cerr << "the guest does not load\n";
            return std::nullopt;
        }
        auto instance = store.instantiate(*module, imports);
        if (!instance)
        {
            std::cerr << "the guest does not instantiate\n";
            return std::nullopt;
        }
        if (auto const bump = instance->function("bump"))
            imports.define("callee", "bump", isoline::api::Extern { *bump });
        last.emplace(std::move(*instance));
    }
    auto const run = last->function("run");
    auto const args = std::array<isoline::api::Value, 1> { isoline::api::I32 { iterations } };
    auto results = std::array<isoline::api::Value, 1> {};
    if (!run || !last->call(*run, args, results))
    {
        std::cerr << "run() did not return\n";
        return std::nullopt;
    }
    return std::get<isoline::api::I32>(results[0]).bits;
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto iterations = uint32_t { 0 };
    auto const* const guest =
        arguments.size() == 3
            ? std::ranges::find(MemoryPathGuests, std::string_view { arguments[1] }, &MemoryPathGuest::name)
            : MemoryPathGuests.end();
    auto const count = arguments.size() == 3 ? std::string_view { arguments[2] } : std::string_view {};
    if (guest == MemoryPathGuests.end()
        || std::from_chars(count.data(), count.data() + count.size(), iterations).ec != std::errc {})
    {
        std::cerr << "usage: isoline-benchmark-memory-paths <guest> <iterations>; the guests are:";
        for (auto const& row: MemoryPathGuests)
            std::cerr << ' ' << row.name;
        std::cerr << '\n';
        return 2;
    }
    auto const checksum = runGuest(*guest, iterations);
    if (!checksum)
        return 1;
    std::cout << std::format(
        "{{\"guest\": \"{}\", \"iterations\": {}, \"checksum\": {}}}\n", guest->name, iterations, *checksum);
    return 0;
}
