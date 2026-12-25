// SPDX-License-Identifier: Apache-2.0
// What a guest may make the WASI host hold (P14a Task 20), measured by the replaced operator new
// (AllocationCounter.cpp): a length the guest lies about is refused before the host allocates for it, the
// descriptors a guest opens are bounded by the store's handle cap, and a thousand read streams whose
// descriptors were dropped first each still run to their end, leaving nothing behind (LeakSanitizer, in an
// ASan build, checks the last at exit).

#include <core/fs/Descriptor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using isoline::testing::AllocationScope;
using isoline::wasi::testing::CallEnd;
using isoline::wasi::testing::GuestRig;
using isoline::wasi::testing::WasiFixture;
namespace api = isoline::component::api;
namespace fs = core::fs;

namespace
{

/// A guest that writes to standard output's 0.2.9 output-stream: `lie(at, length)` passes the list<u8> of
/// `length` bytes at `at`, whatever the memory holds, and returns 0.
constexpr auto LyingGuest = std::string_view { R"((component
  (import "wasi:io/error@0.2.9" (instance $error-i
    (export "error" (type (sub resource)))))
  (alias export $error-i "error" (type $error))
  (import "wasi:io/streams@0.2.9" (instance $streams-i
    (export "error" (type $e (eq $error)))
    (export "output-stream" (type $out (sub resource)))
    (type $se (variant (case "last-operation-failed" (own $e)) (case "closed")))
    (export "stream-error" (type $sev (eq $se)))
    (export "[method]output-stream.write"
      (func (param "self" (borrow $out)) (param "contents" (list u8)) (result (result (error $sev)))))))
  (alias export $streams-i "output-stream" (type $output-stream))
  (import "wasi:cli/stdout@0.2.9" (instance $stdout-i
    (export "output-stream" (type $o (eq $output-stream)))
    (export "get-stdout" (func (result (own $o))))))
  (alias export $streams-i "[method]output-stream.write" (func $write-f))
  (alias export $stdout-i "get-stdout" (func $get-stdout-f))
  (core module $libc
    (memory (export "mem") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $write (canon lower (func $write-f) (memory $mem)))
  (core func $get-stdout (canon lower (func $get-stdout-f)))
  (core func $return (canon task.return (result u32)))
  (core module $m
    (import "" "return" (func $return (param i32)))
    (import "" "write" (func $write (param i32 i32 i32 i32)))
    (import "" "get-stdout" (func $get-stdout (result i32)))
    (func (export "lie") (param $at i32) (param $length i32)
      (call $write (call $get-stdout) (local.get $at) (local.get $length) (i32.const 200))
      (call $return (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "return" (func $return))
    (export "write" (func $write))
    (export "get-stdout" (func $get-stdout))))))
  (func (export "lie") async (param "at" u32) (param "length" u32) (result u32)
    (canon lift (core func $i "lie") async)))
)" };

/// A guest of wasi:filesystem's descriptors. Its exports, each lifted async (stackful) and returning a u32:
/// `hold(d)` keeps the directory d; `open-until-refused` opens `f` in it, read-only, keeping every
/// descriptor, until open-at returns an error (how many it opened) or the store's handles run out (a trap);
/// `open-streams(n)` opens `f` n times, each time starting a read-via-stream from 0, keeping its stream and
/// future, and dropping the descriptor at once (n); `drain(n, expect)` reads each of those n streams to its
/// end and its future, dropping both: how many gave `expect` bytes and ok.
constexpr auto DescriptorGuest = std::string_view { R"((component
  (type $ec (variant (case "access") (case "already") (case "bad-descriptor") (case "busy") (case "deadlock") (case "quota") (case "exist") (case "file-too-large") (case "illegal-byte-sequence") (case "in-progress") (case "interrupted") (case "invalid") (case "io") (case "is-directory") (case "loop") (case "too-many-links") (case "message-size") (case "name-too-long") (case "no-device") (case "no-entry") (case "no-lock") (case "insufficient-memory") (case "insufficient-space") (case "not-directory") (case "not-empty") (case "not-recoverable") (case "unsupported") (case "no-tty") (case "no-such-device") (case "overflow") (case "not-permitted") (case "pipe") (case "read-only") (case "invalid-seek") (case "text-file-busy") (case "cross-device") (case "other" (option string))))
  (type $r (result (error $ec)))
  (type $f (future $r))
  (type $s (stream u8))
  (type $pf (flags "symlink-follow"))
  (type $of (flags "create" "directory" "exclusive" "truncate"))
  (type $df (flags "read" "write" "file-integrity-sync" "data-integrity-sync" "requested-write-sync" "mutate-directory"))
  (import "wasi:filesystem/types@0.3.3" (instance $types
    (export "descriptor" (type $d (sub resource)))
    (export "error-code" (type $e (eq $ec)))
    (type $fe (future (result (error $e))))
    (export "path-flags" (type $pfe (eq $pf)))
    (export "open-flags" (type $ofe (eq $of)))
    (export "descriptor-flags" (type $dfe (eq $df)))
    (export "[method]descriptor.open-at"
      (func async (param "self" (borrow $d)) (param "path-flags" $pfe) (param "path" string)
                  (param "open-flags" $ofe) (param "flags" $dfe) (result (result (own $d) (error $e)))))
    (export "[method]descriptor.read-via-stream"
      (func (param "self" (borrow $d)) (param "offset" u64) (result (tuple (stream u8) $fe))))))
  (alias export $types "descriptor" (type $descriptor))
  (alias export $types "[method]descriptor.open-at" (func $open-at))
  (alias export $types "[method]descriptor.read-via-stream" (func $read-via-stream))
  (core module $libc
    (memory (export "mem") 1)
    (global $next (mut i32) (i32.const 32768))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $next) (i32.const 7)) (i32.const -8)))
      (global.set $next (i32.add (local.get $at) (local.get 3)))
      (if (i32.gt_u (global.get $next) (i32.mul (memory.size) (i32.const 65536)))
        (then (drop (memory.grow
          (i32.add (i32.div_u (i32.sub (global.get $next) (i32.mul (memory.size) (i32.const 65536))) (i32.const 65536))
                   (i32.const 1))))))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $open-at-l (canon lower (func $open-at) (memory $mem) (realloc $realloc)))
  (core func $read-via-stream-l (canon lower (func $read-via-stream) (memory $mem)))
  (core func $drop-descriptor (canon resource.drop $descriptor))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $drop-readable (canon stream.drop-readable $s))
  (core func $fread (canon future.read $f async (memory $mem) (realloc $realloc)))
  (core func $fdrop (canon future.drop-readable $f))
  (core func $return (canon task.return (result u32)))
  (core func $set-new (canon waitable-set.new))
  (core func $set-drop (canon waitable-set.drop))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "return" (func $return (param i32)))
    (import "" "open-at" (func $open-at (param i32 i32 i32 i32 i32 i32 i32)))
    (import "" "read-via-stream" (func $read-via-stream (param i32 i64 i32)))
    (import "" "drop-descriptor" (func $drop-descriptor (param i32)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "drop-readable" (func $drop-readable (param i32)))
    (import "" "fread" (func $fread (param i32 i32) (result i32)))
    (import "" "fdrop" (func $fdrop (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "set-drop" (func $set-drop (param i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (data (i32.const 20000) "f")
    (global $base (mut i32) (i32.const 0))
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 20300)))
      (call $join (local.get $end) (i32.const 0))
      (call $set-drop (local.get $set))
      (i32.load (i32.const 20304)))
    ;; `f`, opened read-only: its handle, or 0 for an error.
    (func $open (result i32)
      (call $open-at (global.get $base) (i32.const 0) (i32.const 20000) (i32.const 1) (i32.const 0) (i32.const 1)
                     (i32.const 20100))
      (if (result i32) (i32.eqz (i32.load8_u (i32.const 20100)))
        (then (i32.load (i32.const 20104)))
        (else (i32.const 0))))
    (func $impl-open-until-refused (result i32)
      (local $count i32)
      (block $refused
        (loop $more
          (br_if $refused (i32.eqz (call $open)))
          (local.set $count (i32.add (local.get $count) (i32.const 1)))
          (br $more)))
      (local.get $count))
    (func $impl-open-streams (param $n i32) (result i32)
      (local $i i32) (local $d i32)
      (block $done
        (loop $more
          (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
          (local.set $d (call $open))
          (if (i32.eqz (local.get $d)) (then unreachable))
          (call $read-via-stream (local.get $d) (i64.const 0) (i32.const 20200))
          (i32.store (i32.add (i32.const 4096) (i32.shl (local.get $i) (i32.const 3))) (i32.load (i32.const 20200)))
          (i32.store (i32.add (i32.const 4100) (i32.shl (local.get $i) (i32.const 3))) (i32.load (i32.const 20204)))
          (call $drop-descriptor (local.get $d))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $more)))
      (local.get $n))
    (func $impl-drain (param $n i32) (param $expect i32) (result i32)
      (local $i i32) (local $stream i32) (local $future i32) (local $payload i32) (local $total i32)
      (local $completed i32)
      (block $done
        (loop $more
          (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
          (local.set $stream (i32.load (i32.add (i32.const 4096) (i32.shl (local.get $i) (i32.const 3)))))
          (local.set $future (i32.load (i32.add (i32.const 4100) (i32.shl (local.get $i) (i32.const 3)))))
          (local.set $total (i32.const 0))
          (block $ended
            (loop $read
              (local.set $payload
                (call $await (local.get $stream) (call $read (local.get $stream) (i32.const 0) (i32.const 4096))))
              (local.set $total (i32.add (local.get $total) (i32.shr_u (local.get $payload) (i32.const 4))))
              (br_if $ended (i32.ne (i32.and (local.get $payload) (i32.const 15)) (i32.const 0)))
              (br $read)))
          (call $drop-readable (local.get $stream))
          (i32.store8 (i32.const 20400) (i32.const 255))
          (drop (call $await (local.get $future) (call $fread (local.get $future) (i32.const 20400))))
          (call $fdrop (local.get $future))
          (if (i32.and (i32.eq (local.get $total) (local.get $expect))
                       (i32.eqz (i32.load8_u (i32.const 20400))))
            (then (local.set $completed (i32.add (local.get $completed) (i32.const 1)))))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $more)))
      (local.get $completed))
    (func (export "hold") (param $d i32)
      (global.set $base (local.get $d)) (call $return (i32.const 0)))
    (func (export "open-until-refused")
      (call $return (call $impl-open-until-refused)))
    (func (export "open-streams") (param $n i32)
      (call $return (call $impl-open-streams (local.get $n))))
    (func (export "drain") (param $n i32) (param $expect i32)
      (call $return (call $impl-drain (local.get $n) (local.get $expect)))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "open-at" (func $open-at-l))
    (export "read-via-stream" (func $read-via-stream-l))
    (export "drop-descriptor" (func $drop-descriptor))
    (export "read" (func $read))
    (export "drop-readable" (func $drop-readable))
    (export "fread" (func $fread))
    (export "fdrop" (func $fdrop))
    (export "set-new" (func $set-new))
    (export "set-drop" (func $set-drop))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (func (export "hold") async (param "d" (own $descriptor)) (result u32) (canon lift (core func $i "hold") async))
  (func (export "open-until-refused") async (result u32) (canon lift (core func $i "open-until-refused") async))
  (func (export "open-streams") async (param "n" u32) (result u32) (canon lift (core func $i "open-streams") async))
  (func (export "drain") async (param "n" u32) (param "expect" u32) (result u32)
    (canon lift (core func $i "drain") async)))
)" };

/// What `f` holds in the descriptor tests.
constexpr auto FileText = std::string_view { "isoline wasi memory" };

/// A descriptor guest over a fixture whose root holds `f`, in a store of @p maxHandles handles, holding the
/// root.
struct DescriptorWorld
{
    explicit DescriptorWorld(uint32_t maxHandles):
        rig { fixture, DescriptorGuest, {}, isoline::wasi::WasiLimits {}, storeConfig(maxHandles) }
    {
        auto root = fixture.files().root();
        auto file = fixture.run(root->openAt(fs::SymlinkPolicy::NoFollow,
                                             "f",
                                             fs::OpenFlags::Create | fs::OpenFlags::Truncate,
                                             fs::DescriptorFlags::Read | fs::DescriptorFlags::Write));
        REQUIRE(file.has_value());
        auto bytes = std::vector<std::byte> {};
        for (auto const character: FileText)
            bytes.push_back(static_cast<std::byte>(character));
        auto const written = fixture.run((*file)->write(std::move(bytes), 0));
        REQUIRE(written.has_value());
        auto host = std::make_unique<isoline::wasi::filesystem::HostDescriptor>(
            fixture.files().root(),
            isoline::wasi::filesystem::descriptorEnvironment(
                fixture.services(), isoline::wasi::WasiLimits {}, rig.host().resourceTypes()));
        auto own =
            rig.store().newObject(rig.host().resourceTypes().filesystemTypesDescriptor, std::move(host));
        REQUIRE(own.has_value());
        auto const value = *own;
        REQUIRE(rig.callWith("hold", [value](auto& builder) { builder.resource(value); }).end
                == CallEnd::Returned);
    }

    /// A store's configuration of @p maxHandles handles.
    [[nodiscard]] static api::ComponentConfig storeConfig(uint32_t maxHandles)
    {
        auto config = api::ComponentConfig {};
        config.limits.maxHandles = maxHandles;
        return config;
    }

    WasiFixture fixture {};
    GuestRig rig;
};

} // namespace

TEST_CASE("WasiMemory.argumentsLieAboutLength")
{
    constexpr auto Budget = std::size_t { 1 } << 20U;
    constexpr auto Lie = uint32_t { 1 } << 31U;
    // Past the memory's one page, and within it but longer than it.
    for (auto const at: { uint32_t { 0xFFFF'0000 }, uint32_t { 0 } })
    {
        auto fixture = WasiFixture {};
        auto rig = GuestRig { fixture, LyingGuest };
        auto const scope = AllocationScope { Budget };
        auto const call = rig.call("lie", { at, Lie });
        INFO(std::format("at {:#x}: the host held {} bytes at most", at, scope.peakBytes()));
        CHECK(call.end == CallEnd::Failed);
        CHECK(scope.peakBytes() <= Budget);
    }
}

TEST_CASE("WasiMemory.manyDescriptors")
{
    // A store of a few thousand handles, so that the guest runs into them quickly; what the host holds per
    // descriptor is what bounds it under the default cap too.
    constexpr auto MaxHandles = uint32_t { 2'000 };
    constexpr auto BytesPerHandle = std::size_t { 1 } << 10U;
    auto world = DescriptorWorld { MaxHandles };
    auto const scope = AllocationScope {};
    auto const call = world.rig.call("open-until-refused");
    INFO(std::format("the host held {} bytes at most", scope.peakBytes()));
    // The handle cap traps (the in-memory file system refuses no open, 2026-12-20: some 300 bytes a
    // descriptor), or open-at refuses first, having opened some: either ends the loop.
    CHECK((call.end == CallEnd::Failed || (call.end == CallEnd::Returned && call.value.value_or(0) > 0)));
    CHECK(scope.peakBytes() <= MaxHandles * BytesPerHandle);
}

TEST_CASE("WasiMemory.dropUnderManyStreams")
{
    constexpr auto Streams = uint32_t { 1'000 };
    auto world = DescriptorWorld { api::ComponentConfig {}.limits.maxHandles };
    auto const opened = world.rig.call("open-streams", { Streams });
    REQUIRE(opened.end == CallEnd::Returned);
    CHECK(opened.value == Streams);
    auto const drained = world.rig.call("drain", { Streams, static_cast<uint32_t>(FileText.size()) });
    REQUIRE(drained.end == CallEnd::Returned);
    CHECK(drained.value == Streams);
}
