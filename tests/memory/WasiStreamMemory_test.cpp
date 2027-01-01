// SPDX-License-Identifier: Apache-2.0
// What the host holds of a guest's streams (#587), measured by the replaced operator new
// (AllocationCounter.cpp): the chunks it copied from the guest or read for it, and the pumps that move them,
// also once the guest dropped every handle to them and before the loop turned once; and the bytes queued on
// an output that takes none.

#include <core/async/AsyncQueue.hpp>
#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <ranges>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/SlotQueue.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>
#include <isoline/wasi/testing/CliGuest.hpp>
#include <isoline/wasi/testing/FilesystemGuest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using isoline::testing::AllocationScope;
using isoline::wasi::WasiLimits;
using isoline::wasi::testing::CallEnd;
using isoline::wasi::testing::CopyStatus;
using isoline::wasi::testing::countOf;
using isoline::wasi::testing::DrivenCall;
using isoline::wasi::testing::FilesystemGuest;
using isoline::wasi::testing::GuestRig;
using isoline::wasi::testing::statusOf;
using isoline::wasi::testing::WasiFixture;
namespace fs = core::fs;

namespace
{

/// The budget the tests give a store's streams: what serve gives a request's.
constexpr auto StreamBudget = std::size_t { 1 } << 20U;

/// What a store may hold beside a budget in these tests: the records of the guest's calls and handles, and
/// what the containers of a debug build add.
constexpr auto Margin = std::size_t { 512 } << 10U;

/// A guest of standard output that leaves nothing of its streams behind but what the host keeps.
/// `flood(rounds, bytes)`: as often as `rounds`, makes a stream, hands it to write-via-stream, writes `bytes`
/// bytes (none: does not write), cancels the write, and drops the stream and the future. It never yields.
constexpr auto FloodGuest = std::string_view { R"((component
  (type $s (stream u8))
  (type $ec (enum "io" "illegal-byte-sequence" "pipe"))
  (type $r (result (error $ec)))
  (type $f (future $r))
  (import "wasi:cli/stdout@0.3.2" (instance $stdout
    (export "error-code" (type $e (eq $ec)))
    (type $fe (future (result (error $e))))
    (export "write-via-stream" (func (param "data" (stream u8)) (result $fe)))))
  (alias export $stdout "write-via-stream" (func $write-via-stream))
  (core module $libc (memory (export "mem") 2))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $write-via-stream-l (canon lower (func $write-via-stream)))
  (core func $new (canon stream.new $s))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $cancel (canon stream.cancel-write $s))
  (core func $drop-writable (canon stream.drop-writable $s))
  (core func $fdrop (canon future.drop-readable $f))
  (core func $return (canon task.return (result u32)))
  (core module $m
    (import "" "return" (func $return (param i32)))
    (import "" "write-via-stream" (func $write-via-stream (param i32) (result i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "cancel" (func $cancel (param i32) (result i32)))
    (import "" "drop-writable" (func $drop-writable (param i32)))
    (import "" "fdrop" (func $fdrop (param i32)))
    (func (export "flood") (param $rounds i32) (param $bytes i32)
      (local $pair i64) (local $w i32) (local $future i32) (local $i i32)
      (block $done
        (loop $more
          (br_if $done (i32.ge_u (local.get $i) (local.get $rounds)))
          (local.set $pair (call $new))
          (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
          (local.set $future (call $write-via-stream (i32.wrap_i64 (local.get $pair))))
          (if (local.get $bytes)
            (then (if (i32.eq (call $write (local.get $w) (i32.const 0) (local.get $bytes)) (i32.const -1))
              (then (drop (call $cancel (local.get $w)))))))
          (call $drop-writable (local.get $w))
          (call $fdrop (local.get $future))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $more)))
      (call $return (local.get $i))))
  (core instance $i (instantiate $m (with "" (instance
    (export "return" (func $return))
    (export "write-via-stream" (func $write-via-stream-l))
    (export "new" (func $new))
    (export "write" (func $write))
    (export "cancel" (func $cancel))
    (export "drop-writable" (func $drop-writable))
    (export "fdrop" (func $fdrop))))))
  (func (export "flood") async (param "rounds" u32) (param "bytes" u32) (result u32)
    (canon lift (core func $i "flood") async)))
)" };

/// A guest of standard output's 0.2.9 output-stream. `trickle(rounds)` writes one byte as often as `rounds`,
/// as far as check-write permits, and returns how many it wrote.
constexpr auto TrickleGuest = std::string_view { R"((component
  (import "wasi:io/error@0.2.9" (instance $error-i
    (export "error" (type (sub resource)))))
  (alias export $error-i "error" (type $error))
  (import "wasi:io/streams@0.2.9" (instance $streams-i
    (export "error" (type $e (eq $error)))
    (export "output-stream" (type $out (sub resource)))
    (type $se (variant (case "last-operation-failed" (own $e)) (case "closed")))
    (export "stream-error" (type $sev (eq $se)))
    (export "[method]output-stream.check-write"
      (func (param "self" (borrow $out)) (result (result u64 (error $sev)))))
    (export "[method]output-stream.write"
      (func (param "self" (borrow $out)) (param "contents" (list u8)) (result (result (error $sev)))))))
  (alias export $streams-i "output-stream" (type $output-stream))
  (import "wasi:cli/stdout@0.2.9" (instance $stdout-i
    (export "output-stream" (type $o (eq $output-stream)))
    (export "get-stdout" (func (result (own $o))))))
  (alias export $streams-i "[method]output-stream.check-write" (func $check-write-f))
  (alias export $streams-i "[method]output-stream.write" (func $write-f))
  (alias export $stdout-i "get-stdout" (func $get-stdout-f))
  (core module $libc (memory (export "mem") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $check-write (canon lower (func $check-write-f) (memory $mem)))
  (core func $write (canon lower (func $write-f) (memory $mem)))
  (core func $get-stdout (canon lower (func $get-stdout-f)))
  (core func $return (canon task.return (result u32)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "return" (func $return (param i32)))
    (import "" "check-write" (func $check-write (param i32 i32)))
    (import "" "write" (func $write (param i32 i32 i32 i32)))
    (import "" "get-stdout" (func $get-stdout (result i32)))
    (func (export "trickle") (param $rounds i32)
      (local $out i32) (local $i i32)
      (local.set $out (call $get-stdout))
      (block $done
        (loop $more
          (br_if $done (i32.ge_u (local.get $i) (local.get $rounds)))
          (call $check-write (local.get $out) (i32.const 8192))
          (br_if $done (i64.eqz (i64.load (i32.const 8200))))
          (call $write (local.get $out) (i32.const 0) (i32.const 1) (i32.const 8192))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $more)))
      (call $return (local.get $i))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "check-write" (func $check-write))
    (export "write" (func $write))
    (export "get-stdout" (func $get-stdout))))))
  (func (export "trickle") async (param "rounds" u32) (result u32) (canon lift (core func $i "trickle") async)))
)" };

/// An output that takes nothing until release(): a log whose reader stands still.
class StalledOutput final: public core::net::IOutputStream
{
  public:
    explicit StalledOutput(core::net::EventLoop& loop):
        _released { loop, core::async::AsyncQueueOptions { .capacity = 1 } }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<std::size_t, core::net::NetError>> write(
        std::vector<std::byte> bytes) override
    {
        std::ignore = co_await _released.pop();
        written += bytes.size();
        co_return bytes.size();
    }

    /// Takes everything from now on.
    void release() { _released.close(); }

    std::size_t written = 0; ///< The bytes it took.

  private:
    core::async::AsyncQueue<uint8_t> _released;
};

/// The value of a call that returned one (REQUIREd).
[[nodiscard]] uint32_t valueOf(DrivenCall const& call)
{
    REQUIRE(call.end == CallEnd::Returned);
    REQUIRE(call.value.has_value());
    return *call.value;
}

/// A guest that holds the file `f` of @p size bytes, and reads it through as many streams as it is told.
struct FileWorld
{
    FileWorld(std::size_t size, WasiLimits limits): rig { fixture, FilesystemGuest, {}, limits }
    {
        auto root = fixture.files().root();
        auto file = fixture.run(root->openAt(fs::SymlinkPolicy::NoFollow,
                                             "f",
                                             fs::OpenFlags::Create | fs::OpenFlags::Truncate,
                                             fs::DescriptorFlags::Read | fs::DescriptorFlags::Write));
        REQUIRE(file.has_value());
        REQUIRE(fixture.run((*file)->write(std::vector<std::byte>(size, std::byte { 'x' }), 0)).has_value());
        auto own = rig.store().newObject(rig.host().resourceTypes().filesystemTypesDescriptor,
                                         std::make_unique<isoline::wasi::filesystem::HostDescriptor>(
                                             std::shared_ptr<fs::IDescriptor> { std::move(*file) },
                                             isoline::wasi::filesystem::descriptorEnvironment(
                                                 fixture.services(), limits, rig.host().resourceTypes())));
        REQUIRE(own.has_value());
        auto const value = *own;
        REQUIRE(rig.callWith("hold", [value](auto& builder) { builder.resource(value); }).end
                == CallEnd::Returned);
    }

    /// Opens one more stream of the file, which the guest reads from now on.
    void openStream()
    {
        REQUIRE(rig.callWith("read-open", [](auto& builder) { builder.scalar(uint64_t { 0 }); }).end
                == CallEnd::Returned);
    }

    WasiFixture fixture {};
    GuestRig rig;
};

} // namespace

// A guest that hands the host a chunk, cancels the write and drops every handle, again and again, in one
// turn: nothing of it counts for a handle or a live value, and the loop has no chance to write a byte.
TEST_CASE("WasiMemory.droppedStreamsHoldTheirBudget")
{
    struct Row
    {
        uint32_t rounds;
        uint32_t bytes;
    };
    // Whole chunks, single bytes, and streams nothing is written to, whose pumps alone are left.
    for (auto const& row: { Row { .rounds = 200, .bytes = 65'536 }, Row { 2'000, 1 }, Row { 2'000, 0 } })
    {
        auto fixture = WasiFixture {};
        auto output = StalledOutput { fixture.loop() };
        output.release();
        fixture.useOutput(output); // The fixture's own keeps what is written.
        auto rig = GuestRig { fixture, FloodGuest, {}, WasiLimits { .maxStreamHostBytes = StreamBudget } };
        auto const scope = AllocationScope {};
        CHECK(valueOf(rig.call("flood", { row.rounds, row.bytes })) == row.rounds);
        INFO(std::format("{} rounds of {} bytes: {} bytes held", row.rounds, row.bytes, scope.peakBytes()));
        CHECK(scope.peakBytes() <= StreamBudget + Margin);
        CHECK((output.written > 0) == (row.bytes > 0));
        CHECK(rig.context().streamBytes()->held() == 0);
    }
}

// What a pump holds is no more than it counts for, whatever the standard library: twice the budget lets twice
// as many pumps run, which hold no more than the budget's growth. The difference of the two peaks leaves out
// what the guest's calls hold, the same for both.
TEST_CASE("WasiMemory.pumpsHoldWhatTheyCount")
{
    constexpr auto Rounds = uint32_t { 2'000 };
    static_assert(Rounds > 2 * StreamBudget / isoline::wasi::PumpHeldBytes, "both budgets are used up");
    auto const peakWith = [](std::size_t budget, uint32_t bytes) {
        auto fixture = WasiFixture {};
        auto output = StalledOutput { fixture.loop() };
        output.release();
        fixture.useOutput(output);
        auto rig = GuestRig { fixture, FloodGuest, {}, WasiLimits { .maxStreamHostBytes = budget } };
        auto const scope = AllocationScope {};
        CHECK(valueOf(rig.call("flood", { Rounds, bytes })) == Rounds);
        return scope.peakBytes();
    };
    for (auto const bytes: { uint32_t { 0 }, uint32_t { 1 } })
    {
        auto const small = peakWith(StreamBudget, bytes);
        auto const large = peakWith(2 * StreamBudget, bytes);
        INFO(std::format("{} bytes a round: {} and {} bytes held", bytes, small, large));
        CHECK(large > small);
        CHECK(large - small <= StreamBudget);
    }
}

// The queues a pump waits on keep their items in themselves, so no standard library adds a block to them.
TEST_CASE("WasiMemory.slotQueuesAllocateNothing")
{
    // Stands for a chunk, whose own vector allocates in a debug build even while it is empty.
    using Item = std::array<std::byte, sizeof(isoline::wasi::HeldBytes)>;
    auto fixture = WasiFixture {};
    auto const scope = AllocationScope {};
    {
        auto demand = isoline::wasi::SlotQueue<uint8_t> { fixture.loop() };
        auto chunks = isoline::wasi::SlotQueue<Item, 2> { fixture.loop() };
        for ([[maybe_unused]] auto const round: std::views::iota(0, 3))
        {
            demand.push(uint8_t { 1 });
            chunks.push(Item {});
        }
        chunks.close();
    }
    CHECK(scope.allocatedBytes() == 0);
}

// The other direction: the host read a whole chunk for a guest that took one byte of it.
TEST_CASE("WasiMemory.restsOfReadsHoldTheirBudget")
{
    constexpr auto Streams = uint32_t { 100 };
    constexpr auto Size = std::size_t { 64 } << 10U;
    auto world = FileWorld { Size, WasiLimits { .maxStreamHostBytes = StreamBudget } };
    auto const scope = AllocationScope {};
    for ([[maybe_unused]] auto const stream: std::views::iota(uint32_t { 0 }, Streams))
    {
        world.openStream();
        CHECK(countOf(valueOf(world.rig.call("read", { 1 }))) == 1);
    }
    INFO(std::format("{} bytes held", scope.peakBytes()));
    CHECK(scope.peakBytes() <= StreamBudget + Margin);
    // With the budget full of rests nobody takes, the last stream still gives all of its file.
    auto read = std::size_t { 1 };
    auto status = CopyStatus::Completed;
    while (status == CopyStatus::Completed)
    {
        auto const payload = valueOf(world.rig.call("read", { 30'000 }));
        read += countOf(payload);
        status = statusOf(payload);
    }
    CHECK(read == Size);
}

// What a guest queues on an output that takes nothing, a byte at a time: each byte costs its chunk's record
// too.
TEST_CASE("WasiMemory.stalledOutputHoldsItsBacklog")
{
    constexpr auto Backlog = std::size_t { 64 } << 10U;
    auto fixture = WasiFixture {};
    auto output = StalledOutput { fixture.loop() };
    fixture.useOutput(output);
    auto rig = GuestRig { fixture, TrickleGuest, {}, WasiLimits { .maxOutputBacklog = Backlog } };
    auto const scope = AllocationScope {};
    CHECK(valueOf(rig.call("trickle", { 200'000 })) == Backlog);
    INFO(std::format("{} bytes held", scope.peakBytes()));
    CHECK(scope.peakBytes() <= (2 * Backlog) + Margin);
    output.release();
    std::ignore = fixture.loop().drain();
    CHECK(output.written == Backlog);
}
