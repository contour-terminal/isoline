// SPDX-License-Identifier: Apache-2.0
//
// Byte streams between C hosts and components (the P17b amendment's Task 9), over the pull model: a C
// producer serving a guest's reads (1 MiB in reads of at most 64 KiB, checksummed), a C consumer serving a
// guest's writes, a producer that answers PENDING and is woken from another thread, a guest that drops a
// stream unread, reads bounded by what the guest asks for (nothing is buffered on the host's side), and
// wakers that outlive their store. The guest is tests/c/data/components/streams.wat, which
// tests/c/streams_test.c loads compiled.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/testing/JoiningThread.hpp>

using isoline::testing::JoiningThread;

namespace
{

/// The host's WIT: a stream it gives and one it takes.
constexpr auto HostWit = std::string_view { R"(package local:host;

interface bytes {
  give: func() -> stream<u8>;
  take: func(s: stream<u8>);
  give-future: func() -> future<list<u8>>;
  take-future: func(f: future<list<u8>>);
}
)" };

/// tests/c/data/components/streams.wat.
constexpr auto Guest = std::string_view { R"((component
  (type $s (stream u8))
  (type $f (future (list u8)))
  (import "local:host/bytes" (instance $host
    (type $s (stream u8))
    (type $f (future (list u8)))
    (export "give" (func (result $s)))
    (export "take" (func (param "s" $s)))
    (export "give-future" (func (result $f)))
    (export "take-future" (func (param "f" $f)))
  ))
  (alias export $host "give" (func $give))
  (alias export $host "take" (func $take))
  (alias export $host "give-future" (func $give-future))
  (alias export $host "take-future" (func $take-future))
  ;; Memory: a stream's bytes at [0, 64 KiB), what realloc hands out above them, a future's (ptr, len) at 131000,
  ;; a wait's event at 131056.
  (core module $libc
    (memory (export "mem") 2)
    (global $bump (mut i32) (i32.const 65536))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (global.get $bump))
      (global.set $bump (i32.add (global.get $bump) (local.get 3)))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $give (canon lower (func $give)))
  (core func $take (canon lower (func $take)))
  (core func $new (canon stream.new $s))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core func $drop-readable (canon stream.drop-readable $s))
  (core func $drop-writable (canon stream.drop-writable $s))
  (core func $give-future (canon lower (func $give-future)))
  (core func $take-future (canon lower (func $take-future)))
  (core func $fnew (canon future.new $f))
  (core func $fread (canon future.read $f async (memory $mem) (realloc $realloc)))
  (core func $fwrite (canon future.write $f async (memory $mem)))
  (core func $fdrop-readable (canon future.drop-readable $f))
  (core func $fdrop-writable (canon future.drop-writable $f))
  (core module $m
    (import "" "mem" (memory 2))
    (import "" "give" (func $give (result i32)))
    (import "" "take" (func $take (param i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "drop-readable" (func $drop-readable (param i32)))
    (import "" "drop-writable" (func $drop-writable (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (import "" "give-future" (func $give-future (result i32)))
    (import "" "take-future" (func $take-future (param i32)))
    (import "" "fnew" (func $fnew (result i64)))
    (import "" "fread" (func $fread (param i32 i32) (result i32)))
    (import "" "fwrite" (func $fwrite (param i32 i32) (result i32)))
    (import "" "fdrop-readable" (func $fdrop-readable (param i32)))
    (import "" "fdrop-writable" (func $fdrop-writable (param i32)))
    ;; The status of a copy on $end that answered $status: its event's payload once it blocked (-1).
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 131056)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 131060)))
    (func $min (param $a i32) (param $b i32) (result i32)
      (select (local.get $a) (local.get $b) (i32.lt_u (local.get $a) (local.get $b))))
    (func (export "sum") (param $limit i32) (result i32)
      (local $end i32) (local $total i32) (local $sum i32) (local $status i32) (local $count i32) (local $i i32)
      (local.set $end (call $give))
      (block $done
        (loop $next
          (br_if $done (i32.ge_u (local.get $total) (local.get $limit)))
          (local.set $status (call $await (local.get $end) (call $read (local.get $end) (i32.const 0)
            (call $min (i32.const 65536) (i32.sub (local.get $limit) (local.get $total))))))
          (local.set $count (i32.shr_u (local.get $status) (i32.const 4)))
          (local.set $i (i32.const 0))
          (block $summed
            (loop $add
              (br_if $summed (i32.ge_u (local.get $i) (local.get $count)))
              (local.set $sum (i32.add (local.get $sum) (i32.load8_u (local.get $i))))
              (local.set $i (i32.add (local.get $i) (i32.const 1)))
              (br $add)))
          (local.set $total (i32.add (local.get $total) (local.get $count)))
          (br_if $done (i32.ne (i32.and (local.get $status) (i32.const 15)) (i32.const 0)))
          (br $next)))
      (call $drop-readable (local.get $end))
      (local.get $sum))
    (func (export "send") (param $n i32)
      (local $pair i64) (local $w i32) (local $sent i32) (local $status i32) (local $i i32)
      (block $filled
        (loop $fill
          (br_if $filled (i32.ge_u (local.get $i) (i32.const 65536)))
          (i32.store8 (local.get $i) (local.get $i))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $fill)))
      (local.set $pair (call $new))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $take (i32.wrap_i64 (local.get $pair)))
      (block $done
        (loop $next
          (br_if $done (i32.ge_u (local.get $sent) (local.get $n)))
          (local.set $status (call $await (local.get $w) (call $write (local.get $w) (i32.const 0)
            (call $min (i32.const 65536) (i32.sub (local.get $n) (local.get $sent))))))
          (local.set $sent (i32.add (local.get $sent) (i32.shr_u (local.get $status) (i32.const 4))))
          (br_if $done (i32.ne (i32.and (local.get $status) (i32.const 15)) (i32.const 0)))
          (br $next)))
      (call $drop-writable (local.get $w)))
    (func (export "drop-given")
      (call $drop-readable (call $give)))
    (func (export "fsum") (result i32)
      (local $f i32) (local $at i32) (local $n i32) (local $i i32) (local $sum i32)
      (local.set $f (call $give-future))
      (drop (call $await (local.get $f) (call $fread (local.get $f) (i32.const 131000))))
      (call $fdrop-readable (local.get $f))
      (local.set $at (i32.load (i32.const 131000)))
      (local.set $n (i32.load (i32.const 131004)))
      (block $summed
        (loop $add
          (br_if $summed (i32.ge_u (local.get $i) (local.get $n)))
          (local.set $sum (i32.add (local.get $sum) (i32.load8_u (i32.add (local.get $at) (local.get $i)))))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $add)))
      (local.get $sum))
    (func (export "fsend") (param $n i32)
      (local $pair i64) (local $w i32) (local $i i32)
      (block $filled
        (loop $fill
          (br_if $filled (i32.ge_u (local.get $i) (local.get $n)))
          (i32.store8 (local.get $i) (local.get $i))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $fill)))
      (local.set $pair (call $fnew))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $take-future (i32.wrap_i64 (local.get $pair)))
      (i32.store (i32.const 131000) (i32.const 0))
      (i32.store (i32.const 131004) (local.get $n))
      (drop (call $await (local.get $w) (call $fwrite (local.get $w) (i32.const 131000))))
      (call $fdrop-writable (local.get $w))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "give" (func $give))
    (export "take" (func $take))
    (export "new" (func $new))
    (export "read" (func $read))
    (export "write" (func $write))
    (export "drop-readable" (func $drop-readable))
    (export "drop-writable" (func $drop-writable))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))
    (export "give-future" (func $give-future))
    (export "take-future" (func $take-future))
    (export "fnew" (func $fnew))
    (export "fread" (func $fread))
    (export "fwrite" (func $fwrite))
    (export "fdrop-readable" (func $fdrop-readable))
    (export "fdrop-writable" (func $fdrop-writable))))))
  (func (export "sum") (param "limit" u32) (result u32) (canon lift (core func $i "sum")))
  (func (export "send") (param "n" u32) (canon lift (core func $i "send")))
  (func (export "drop-given") (canon lift (core func $i "drop-given")))
  (func (export "fsum") (result u32) (canon lift (core func $i "fsum")))
  (func (export "fsend") (param "n" u32) (canon lift (core func $i "fsend")))
))" };

/// A MiB.
constexpr auto MiB = uint32_t { 1U << 20U };

/// The most a guest's read or write asks for.
constexpr auto Chunk = uint32_t { 64U << 10U };

/// The code of @p error, which it deletes; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// Byte @p index of the stream every producer here writes, and streams.wat's `send` too: its index mod 256.
constexpr auto byteAt(uint64_t index) -> uint8_t
{
    return static_cast<uint8_t>(index & 0xFFU);
}

/// The u32 sum of the first @p count bytes of that stream.
constexpr auto sumOf(uint64_t count) -> uint32_t
{
    auto sum = uint32_t { 0 };
    for (auto const index: std::views::iota(uint64_t { 0 }, count))
        sum += byteAt(index);
    return sum;
}

/// What the producer does and saw.
struct Producer
{
    uint64_t length = MiB;    ///< The bytes it writes before it answers DROPPED; UINT64_MAX for no end.
    uint64_t written = 0;     ///< The bytes written so far.
    uint32_t largestAsk = 0;  ///< The most a read asked for.
    int asks = 0;             ///< How often it was asked.
    int fullWrites = 0;       ///< How often it wrote one byte more into a read it had filled.
    uint64_t overwritten = 0; ///< The bytes those writes were said to write.
    int pendingFirst = 0;     ///< How many asks it answers PENDING first, keeping the waker.
    std::atomic<isoline_stream_waker_t*> kept { nullptr }; ///< The waker it kept.
    std::atomic<int> finalized { 0 };                      ///< How often its finalizer ran.
};

auto ISOLINE_CALL produce(void* context,
                          isoline_stream_destination_t* destination,
                          isoline_stream_finish_t finish,
                          isoline_stream_waker_t const* waker,
                          isoline_stream_progress_t* outProgress) -> isoline_error_t*
{
    auto& producer = *static_cast<Producer*>(context);
    ++producer.asks;
    auto const remaining = isoline_stream_destination_remaining(destination);
    producer.largestAsk = std::max(producer.largestAsk, remaining);
    if (finish == ISOLINE_STREAM_FINISH)
    {
        *outProgress = ISOLINE_STREAM_CANCELLED;
        return nullptr;
    }
    if (producer.pendingFirst > 0)
    {
        --producer.pendingFirst;
        isoline_stream_waker_delete(producer.kept.exchange(isoline_stream_waker_copy(waker)));
        *outProgress = ISOLINE_STREAM_PENDING;
        return nullptr;
    }
    auto const left = producer.length - producer.written;
    auto chunk = std::vector<uint8_t>(static_cast<std::size_t>(std::min<uint64_t>(left, remaining)));
    for (auto const index: std::views::iota(std::size_t { 0 }, chunk.size()))
        chunk[index] = byteAt(producer.written + index);
    auto taken = uint32_t { 0 };
    if (auto* error = isoline_stream_destination_write(destination, chunk.data(), chunk.size(), &taken))
        return error;
    producer.written += taken;
    if (isoline_stream_destination_remaining(destination) == 0)
    {
        auto const more = uint8_t { 0xFF };
        if (auto* error = isoline_stream_destination_write(destination, &more, 1, &taken))
            return error;
        ++producer.fullWrites;
        producer.overwritten += taken;
    }
    *outProgress = static_cast<isoline_stream_progress_t>(
        producer.written == producer.length ? ISOLINE_STREAM_DROPPED : ISOLINE_STREAM_COMPLETED);
    return nullptr;
}

void ISOLINE_CALL finalizeProducer(void* context)
{
    ++static_cast<Producer*>(context)->finalized;
}

/// What the consumer saw.
struct Consumer
{
    uint64_t read = 0;                ///< The bytes read so far.
    uint32_t sum = 0;                 ///< Their u32 sum.
    uint32_t largestOffer = 0;        ///< The most a write offered.
    int emptyReads = 0;               ///< How often it read one byte more of a write it had read whole.
    uint64_t overread = 0;            ///< The bytes those reads were said to read.
    std::atomic<int> finalized { 0 }; ///< How often its finalizer ran.
};

auto ISOLINE_CALL consume(void* context,
                          isoline_stream_source_t* source,
                          isoline_stream_finish_t finish,
                          isoline_stream_waker_t const* /*waker*/,
                          isoline_stream_progress_t* outProgress) -> isoline_error_t*
{
    auto& consumer = *static_cast<Consumer*>(context);
    if (finish == ISOLINE_STREAM_FINISH)
    {
        *outProgress = ISOLINE_STREAM_CANCELLED;
        return nullptr;
    }
    auto const offered = isoline_stream_source_remaining(source);
    consumer.largestOffer = std::max(consumer.largestOffer, offered);
    auto bytes = std::vector<uint8_t>(offered);
    auto read = uint32_t { 0 };
    if (auto* error = isoline_stream_source_read(source, bytes.data(), bytes.size(), &read))
        return error;
    for (auto const byte: std::span { bytes }.first(read))
        consumer.sum += byte;
    consumer.read += read;
    if (isoline_stream_source_remaining(source) == 0)
    {
        auto more = uint8_t { 0 };
        if (auto* error = isoline_stream_source_read(source, &more, 1, &read))
            return error;
        ++consumer.emptyReads;
        consumer.overread += read;
    }
    *outProgress = ISOLINE_STREAM_COMPLETED;
    return nullptr;
}

void ISOLINE_CALL finalizeConsumer(void* context)
{
    ++static_cast<Consumer*>(context)->finalized;
}

/// What the future producer does and the future consumer saw.
struct Futures
{
    std::vector<uint8_t> value { 1, 2, 3, 250 }; ///< What the producer resolves with.
    int pendingFirst = 0; ///< How many asks it answers PENDING first, keeping the waker.
    std::atomic<isoline_stream_waker_t*> kept { nullptr }; ///< The waker it kept.
    int asks = 0;                                          ///< How often it was asked.
    std::vector<uint8_t> taken {};                         ///< What the consumer took.
    std::atomic<int> finalized { 0 };                      ///< How often a finalizer ran.
};

auto ISOLINE_CALL produceFuture(void* context,
                                isoline_stream_finish_t finish,
                                isoline_stream_waker_t const* waker,
                                uint8_t const** outBytes,
                                size_t* outLength,
                                isoline_stream_progress_t* outProgress) -> isoline_error_t*
{
    auto& futures = *static_cast<Futures*>(context);
    ++futures.asks;
    if (finish == ISOLINE_STREAM_FINISH)
        *outProgress = ISOLINE_STREAM_CANCELLED;
    else if (futures.pendingFirst > 0)
    {
        --futures.pendingFirst;
        isoline_stream_waker_delete(futures.kept.exchange(isoline_stream_waker_copy(waker)));
        *outProgress = ISOLINE_STREAM_PENDING;
    }
    else
    {
        *outBytes = futures.value.data();
        *outLength = futures.value.size();
        *outProgress = ISOLINE_STREAM_COMPLETED;
    }
    return nullptr;
}

auto ISOLINE_CALL consumeFuture(void* context, uint8_t const* bytes, size_t length) -> isoline_error_t*
{
    static_cast<Futures*>(context)->taken.assign(bytes, bytes + length);
    return nullptr;
}

void ISOLINE_CALL finalizeFutures(void* context)
{
    ++static_cast<Futures*>(context)->finalized;
}

/// What the host functions hand the producer and the consumer, and what they answered.
struct Host
{
    Producer* producer = nullptr;
    Consumer* consumer = nullptr;
    Futures* futures = nullptr;
    isoline_error_code_t gave = 0xFF; ///< What building the stream gave.
    isoline_error_code_t took = 0xFF; ///< What adopting the stream gave.
};

auto ISOLINE_CALL give(void* context,
                       isoline_component_caller_t* /*caller*/,
                       isoline_component_values_t const* /*arguments*/,
                       isoline_component_value_builder_t* results) -> isoline_error_t*
{
    auto& host = *static_cast<Host*>(context);
    host.gave =
        codeOf(isoline_component_value_builder_stream(results, produce, host.producer, finalizeProducer));
    return nullptr;
}

auto ISOLINE_CALL take(void* context,
                       isoline_component_caller_t* /*caller*/,
                       isoline_component_values_t const* arguments,
                       isoline_component_value_builder_t* /*results*/) -> isoline_error_t*
{
    auto& host = *static_cast<Host*>(context);
    auto stream = isoline_component_value_t {};
    if (auto* error = isoline_component_values_root(arguments, 0, &stream))
        return error;
    host.took = codeOf(
        isoline_component_value_stream_consume(arguments, stream, consume, host.consumer, finalizeConsumer));
    return nullptr;
}

auto ISOLINE_CALL giveFuture(void* context,
                             isoline_component_caller_t* /*caller*/,
                             isoline_component_values_t const* /*arguments*/,
                             isoline_component_value_builder_t* results) -> isoline_error_t*
{
    auto& host = *static_cast<Host*>(context);
    host.gave =
        codeOf(isoline_component_value_builder_future(results, produceFuture, host.futures, finalizeFutures));
    return nullptr;
}

auto ISOLINE_CALL takeFuture(void* context,
                             isoline_component_caller_t* /*caller*/,
                             isoline_component_values_t const* arguments,
                             isoline_component_value_builder_t* /*results*/) -> isoline_error_t*
{
    auto& host = *static_cast<Host*>(context);
    auto future = isoline_component_value_t {};
    if (auto* error = isoline_component_values_root(arguments, 0, &future))
        return error;
    host.took = codeOf(isoline_component_value_future_consume(
        arguments, future, consumeFuture, host.futures, finalizeFutures));
    return nullptr;
}

/// A store with an instance of Guest, its host functions handing out the rig's producer and consumer.
struct Rig
{
    Rig(): engine { wasm_engine_new() }
    {
        host.producer = &producer;
        host.consumer = &consumer;
        host.futures = &futures;
        auto const bytes = isoline::component::runtime::testing::componentOfText(Guest);
        REQUIRE(isoline_component_new(
                    engine, nullptr, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
                == nullptr);
        REQUIRE(isoline_component_interface_new(
                    HostWit.data(), HostWit.size(), "local:host/bytes", 16, &hostInterface)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(hostInterface, "give", 4, give, &host, nullptr)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(hostInterface, "take", 4, take, &host, nullptr)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(
                    hostInterface, "give-future", 11, giveFuture, &host, nullptr)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(
                    hostInterface, "take-future", 11, takeFuture, &host, nullptr)
                == nullptr);
        REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
        REQUIRE(isoline_component_linker_define_interface(linker, hostInterface) == nullptr);
        REQUIRE(isoline_component_store_new(engine, nullptr, &store) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
    }
    Rig(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig& operator=(Rig&&) = delete;
    ~Rig()
    {
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_linker_delete(linker);
        isoline_component_interface_delete(hostInterface);
        isoline_component_delete(component);
        wasm_engine_delete(engine);
        isoline_stream_waker_delete(producer.kept.load());
        isoline_stream_waker_delete(futures.kept.load());
    }

    /// Calls the export @p name with the u32 arguments @p args: its u32 result, or 0 for none. @p trap
    /// receives how it ended abruptly, if it did.
    [[nodiscard]] auto call(std::string_view name, std::vector<uint32_t> const& args) const -> uint32_t
    {
        auto* func = static_cast<isoline_component_func_t*>(nullptr);
        REQUIRE(isoline_component_instance_func(instance, name.data(), name.size(), &func) == nullptr);
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(func, &builder) == nullptr);
        for (auto const arg: args)
            REQUIRE(isoline_component_value_builder_scalar(builder, arg) == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_component_func_call(func, arguments, &results, &trap) == nullptr);
        if (trap != nullptr)
        {
            auto message = wasm_message_t {};
            wasm_trap_message(trap, &message);
            FAIL(std::string_view(message.data, message.size));
        }
        auto result = uint32_t { 0 };
        auto root = isoline_component_value_t {};
        if (isoline_component_values_count(results) > 0
            && isoline_component_values_root(results, 0, &root) == nullptr)
            result = static_cast<uint32_t>(isoline_component_value_scalar_bits(results, root));
        isoline_component_values_delete(results);
        isoline_component_values_delete(arguments);
        isoline_component_func_delete(func);
        return result;
    }

    Producer producer;
    Consumer consumer;
    Futures futures;
    Host host;
    wasm_engine_t* engine = nullptr;
    isoline_component_t* component = nullptr;
    isoline_component_interface_t* hostInterface = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
};

} // namespace

TEST_CASE("streams.hostProducesGuestReads", "[c-api][component]")
{
    auto rig = Rig {};
    CHECK(rig.call("sum", { UINT32_MAX }) == sumOf(MiB));
    CHECK(rig.host.gave == 0);
    CHECK(rig.producer.written == MiB);
    CHECK(rig.producer.largestAsk <= Chunk);
    CHECK(std::cmp_greater_equal(rig.producer.asks, MiB / Chunk));
    // A write into a read already full takes nothing.
    CHECK(rig.producer.fullWrites > 0);
    CHECK(rig.producer.overwritten == 0);
}

TEST_CASE("streams.hostConsumesGuestWrites", "[c-api][component]")
{
    auto rig = Rig {};
    std::ignore = rig.call("send", { MiB });
    CHECK(rig.host.took == 0);
    CHECK(rig.consumer.read == MiB);
    CHECK(rig.consumer.sum == sumOf(MiB));
    CHECK(rig.consumer.largestOffer <= Chunk);
    // A read of a write already read whole gives nothing.
    CHECK(rig.consumer.emptyReads > 0);
    CHECK(rig.consumer.overread == 0);
}

TEST_CASE("streams.pendingThenWakeFromOtherThread", "[c-api][component][threading]")
{
    auto rig = Rig {};
    rig.producer.length = 4;
    rig.producer.pendingFirst = 1;
    // The guest's read waits for the host: the call parks until the other thread wakes the producer.
    auto waker = JoiningThread { [&rig] {
        auto const began = std::chrono::steady_clock::now();
        while (rig.producer.kept.load() == nullptr
               && std::chrono::steady_clock::now() - began < std::chrono::seconds { 10 })
            std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
        std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
        isoline_stream_waker_wake(rig.producer.kept.load());
    } };
    CHECK(rig.call("sum", { UINT32_MAX }) == sumOf(4));
    CHECK(rig.producer.asks == 2);
}

TEST_CASE("streams.guestDropEnds", "[c-api][component]")
{
    auto rig = Rig {};
    std::ignore = rig.call("drop-given", {});
    CHECK(rig.host.gave == 0);
    CHECK(rig.producer.asks == 0);
    CHECK(rig.producer.finalized == 1);
}

TEST_CASE("streams.backpressureBounded", "[c-api][component]")
{
    auto rig = Rig {};
    // A producer that never ends writes only what the guest asks for: nothing waits on the host's side.
    rig.producer.length = UINT64_MAX;
    constexpr auto Asked = uint32_t { 4 * Chunk };
    CHECK(rig.call("sum", { Asked }) == sumOf(Asked));
    CHECK(rig.producer.written == Asked);
    CHECK(rig.producer.largestAsk <= Chunk);
    CHECK(rig.producer.finalized == 1);
}

TEST_CASE("streams.wakerOutlivesStore", "[c-api][component][threading]")
{
    auto copy = std::atomic<isoline_stream_waker_t*> { nullptr };
    {
        auto rig = Rig {};
        rig.producer.length = 1;
        rig.producer.pendingFirst = 1;
        auto waker = JoiningThread { [&rig, &copy] {
            auto const began = std::chrono::steady_clock::now();
            while (rig.producer.kept.load() == nullptr
                   && std::chrono::steady_clock::now() - began < std::chrono::seconds { 10 })
                std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
            // A copy of a copy, kept past the store.
            copy = isoline_stream_waker_copy(rig.producer.kept.load());
            isoline_stream_waker_wake(copy.load());
        } };
        CHECK(rig.call("sum", { UINT32_MAX }) == sumOf(1));
    }
    REQUIRE(copy.load() != nullptr);
    // Nothing happens: the store is gone.
    isoline_stream_waker_wake(copy.load());
    isoline_stream_waker_delete(copy.load());
}

TEST_CASE("futures.hostResolvesGuestRead", "[c-api][component][threading]")
{
    auto rig = Rig {};
    rig.futures.pendingFirst = 1;
    auto waker = JoiningThread { [&rig] {
        auto const began = std::chrono::steady_clock::now();
        while (rig.futures.kept.load() == nullptr
               && std::chrono::steady_clock::now() - began < std::chrono::seconds { 10 })
            std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
        isoline_stream_waker_wake(rig.futures.kept.load());
    } };
    CHECK(rig.call("fsum", {}) == 1 + 2 + 3 + 250);
    CHECK(rig.host.gave == 0);
    CHECK(rig.futures.asks == 2);
}

TEST_CASE("futures.hostConsumesGuestWrite", "[c-api][component]")
{
    auto rig = Rig {};
    std::ignore = rig.call("fsend", { 300 });
    CHECK(rig.host.took == 0);
    REQUIRE(rig.futures.taken.size() == 300);
    for (auto const index: std::views::iota(std::size_t { 0 }, rig.futures.taken.size()))
        CHECK(rig.futures.taken[index] == byteAt(index));
}

TEST_CASE("streams.nullArgumentsRefused", "[c-api][component]")
{
    auto written = uint32_t { 0 };
    CHECK(isoline_stream_destination_remaining(nullptr) == 0);
    CHECK(isoline_stream_source_remaining(nullptr) == 0);
    CHECK(codeOf(isoline_stream_destination_write(nullptr, nullptr, 0, &written))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_stream_source_read(nullptr, nullptr, 0, &written))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_stream_waker_copy(nullptr) == nullptr);
    isoline_stream_waker_wake(nullptr);
    isoline_stream_waker_delete(nullptr);
    auto producer = Producer {};
    CHECK(codeOf(isoline_component_value_builder_stream(nullptr, produce, &producer, finalizeProducer))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(producer.finalized == 1);
    auto consumer = Consumer {};
    CHECK(codeOf(isoline_component_value_stream_consume(
              nullptr, isoline_component_value_t {}, consume, &consumer, finalizeConsumer))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(consumer.finalized == 1);
    auto futures = Futures {};
    CHECK(codeOf(isoline_component_value_builder_future(nullptr, produceFuture, &futures, finalizeFutures))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_component_value_future_consume(
              nullptr, isoline_component_value_t {}, consumeFuture, &futures, finalizeFutures))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(futures.finalized == 2);
}
