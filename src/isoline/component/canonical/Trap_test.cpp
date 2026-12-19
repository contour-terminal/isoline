// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/GuestMemory.hpp>
#include <isoline/component/canonical/Trap.hpp>

using isoline::component::ComponentLimit;
using isoline::component::canonical::carrierTrap;
using isoline::component::canonical::checkRange;
using isoline::component::canonical::fromCore;
using isoline::component::canonical::outOfBounds;
using isoline::component::canonical::PendingTrap;
using isoline::component::canonical::placeholderCount;
using isoline::component::canonical::Trap;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::TrapCodeTable;
using isoline::component::canonical::trapOf;

namespace
{

/// The trap @p result failed with.
template <typename T>
[[nodiscard]] Trap trapIn(std::expected<T, Trap> const& result)
{
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

} // namespace

TEST_CASE("Trap.messagesCarryValues")
{
    CHECK(Trap { .code = TrapCode::UnknownHandle, .arguments = { "5" } }.message()
          == "unknown handle index 5");
    CHECK(trapOf(TrapCode::UnknownHandle, 5U)
          == Trap { .code = TrapCode::UnknownHandle, .arguments = { "5" } });
    CHECK(trapOf(TrapCode::WrongHandleType, 1, "R1", "R2").message()
          == "handle index 1 used with the wrong type, expected R1 but found R2");

    // Every row formats: each placeholder takes an argument, and nothing of the format is left over.
    for (auto const& row: TrapCodeTable)
    {
        auto trap = Trap { .code = row.code };
        trap.arguments.assign(placeholderCount(row.format), "<value>");
        auto const message = trap.message();
        CAPTURE(row.format, message);
        CHECK_FALSE(message.empty());
        CHECK_FALSE(message.contains("{}"));
        CHECK(std::ranges::count(message, '<') == static_cast<std::ptrdiff_t>(placeholderCount(row.format)));
    }

    // The caps read as their LimitTable rows do.
    for (auto const& [code, limit]:
         { std::pair { TrapCode::LiveValueBytes, ComponentLimit::LiveValueBytes },
           std::pair { TrapCode::Handles, ComponentLimit::Handles },
           std::pair { TrapCode::ResourceTypes, ComponentLimit::ResourceTypes },
           std::pair { TrapCode::HostOwns, ComponentLimit::HostOwns },
           std::pair { TrapCode::Threads, ComponentLimit::Threads },
           std::pair { TrapCode::FiberStackBytes, ComponentLimit::FiberStackBytes } })
        CHECK(trapOf(code, 7).message() == isoline::component::limitMessage(limit, 7));

    // One wording per trap: the component-model tests' as a prefix, the values after it.
    CHECK(trapOf(TrapCode::InvalidDiscriminant, 2, 2).message()
          == "invalid variant discriminant 2 of 2 cases");
    CHECK(trapOf(TrapCode::InvalidChar, "0xd800").message() == "invalid `char` bit pattern 0xd800");
    CHECK(trapOf(TrapCode::UnalignedPointer, 4, 8).message().starts_with("unaligned pointer"));
    CHECK(outOfBounds(4092, 8, 4096).message()
          == "out of bounds of memory: 8 bytes at 4092 pass its end at 4096");
}

TEST_CASE("Trap.asyncRows")
{
    // The async canonical ABI's traps: the reference suites' wording where they assert one (deadlock.wast,
    // through the spec runner's ComponentWording), Wasmtime 51's trap_encoding.rs text for the waitables.
    CHECK(trapOf(TrapCode::BlockSync).message() == "cannot block a synchronous task before returning");
    CHECK(trapOf(TrapCode::Deadlock).message()
          == "deadlock detected: event loop cannot make further progress");
    CHECK(trapOf(TrapCode::CallbackCode).message() == "unsupported callback code");
    CHECK(trapOf(TrapCode::TaskResolved).message() == "task already resolved");
    CHECK(trapOf(TrapCode::TaskSynchronous, "task.wait").message()
          == "`task.wait` called by a synchronous task");
    CHECK(trapOf(TrapCode::TaskReturnMismatch).message()
          == "invalid `task.return` signature and/or options for current task");
    CHECK(trapOf(TrapCode::TaskUnresolved).message() == "task exited without resolving");
    CHECK(trapOf(TrapCode::FiberUnavailable, "out of memory").message()
          == "fiber stack unavailable: out of memory");
    CHECK(trapOf(TrapCode::Unwound).message() == "thread unwound by its store");
    CHECK(trapOf(TrapCode::HostCallOutOfMemory).message() == "out of host memory for a host call");
    CHECK(trapOf(TrapCode::ForwardHostToHost, "stream").message()
          == "cannot forward a host's stream to a host");
    CHECK(trapOf(TrapCode::WaitableSyncAndAsync).message()
          == "waitable cannot be used synchronously while added to a waitable set");
    CHECK(trapOf(TrapCode::DropSetWithWaiters).message() == "cannot drop waitable set with waiters");
    CHECK(trapOf(TrapCode::DropSetWithMembers).message() == "cannot drop waitable set with members");
    CHECK(trapOf(TrapCode::TaskNotCancelled).message()
          == "`task.cancel` called by task which has not been cancelled");
    CHECK(trapOf(TrapCode::ResumeNotSuspended).message() == "cannot resume thread which is not suspended");
    CHECK(trapOf(TrapCode::DropUnresolvedSubtask).message()
          == "cannot drop a subtask which has not yet resolved");
    CHECK(trapOf(TrapCode::BackpressureOverflow).message() == "backpressure counter overflow");
    CHECK(trapOf(TrapCode::BackpressureUnderflow).message() == "backpressure counter underflow");
    CHECK(trapOf(TrapCode::SubtaskDelivered).message() == "subtask has already delivered its resolution");
    CHECK(trapOf(TrapCode::CancelRequested).message() == "subtask cancellation was already requested");
    CHECK(trapOf(TrapCode::UnknownThread, 7).message() == "unknown thread index 7");

    // The streams' and futures' rows (P12 Task 6): Wasmtime 51's trap_encoding.rs, handle_table.rs and
    // futures_and_streams.rs texts.
    CHECK(trapOf(TrapCode::StreamOpTooBig).message() == "stream read/write count too large");
    CHECK(trapOf(TrapCode::ConcurrentFutureStreamOp).message()
          == "cannot have concurrent operations active on a future/stream");
    CHECK(trapOf(TrapCode::ReadFromDroppedStream).message()
          == "cannot read from stream after being notified that the writable end dropped");
    CHECK(trapOf(TrapCode::WriteToDroppedStream).message()
          == "cannot write to stream after being notified that the readable end dropped");
    CHECK(trapOf(TrapCode::WriteToDroppedFuture).message()
          == "cannot write to future after previous write succeeded or readable end dropped");
    CHECK(trapOf(TrapCode::ReadFromDoneFuture).message()
          == "cannot read from future after previous read succeeded");
    CHECK(trapOf(TrapCode::IntraComponentNonNumeric).message()
          == "cannot read from and write to intra-component future/stream with non-numeric payload");
    CHECK(trapOf(TrapCode::DropBusyStream).message() == "cannot drop busy stream");
    CHECK(trapOf(TrapCode::DropBusyFuture).message() == "cannot drop busy future");
    CHECK(trapOf(TrapCode::RemoveBusyStream).message() == "cannot remove busy stream");
    CHECK(trapOf(TrapCode::RemoveBusyFuture).message() == "cannot remove busy future");
    CHECK(trapOf(TrapCode::DropUnwrittenFuture).message()
          == "cannot drop future write end without first writing a value");
    CHECK(trapOf(TrapCode::LiftDroppedStream).message()
          == "cannot lift stream after being notified that the writable end dropped");
    CHECK(trapOf(TrapCode::LiftDoneFuture).message() == "cannot lift future after previous read succeeded");
    CHECK(trapOf(TrapCode::LowerWrongEnd, "future").message()
          == "cannot lower future: it is gone, held by an instance, or of another type");
    CHECK(trapOf(TrapCode::LiftInWaitableSet, "stream").message()
          == "cannot lift stream while it's in a waitable set");
    CHECK(trapOf(TrapCode::ForwardBusy, "future").message() == "cannot forward busy future");
    CHECK(trapOf(TrapCode::ForwardInWaitableSet, "stream").message()
          == "cannot forward stream while it's in a waitable set");
    CHECK(trapOf(TrapCode::ForwardAfterWritableDropped).message()
          == "cannot forward stream after being notified that the writable end dropped");
    CHECK(trapOf(TrapCode::ForwardAfterReadableDropped).message()
          == "cannot forward stream after being notified that the readable end dropped");
    CHECK(trapOf(TrapCode::CancelWithoutCopy, "read", "read").message()
          == "stream or future read cancelled when no read is pending");

    // The caps read as their LimitTable rows do.
    CHECK(trapOf(TrapCode::Threads, 3).message() == "threads count exceeds limit of 3");
    CHECK(trapOf(TrapCode::FiberStackBytes, 7).message()
          == isoline::component::limitMessage(ComponentLimit::FiberStackBytes, 7));

    // A core trap stays the last row, so every async row reads its own text, not a core trap's.
    CHECK(TrapCodeTable.back().code == TrapCode::Core);
}

TEST_CASE("Trap.fromCore")
{
    // An interrupt is always the component's Interrupted (R13); every other core trap is Core, carrying
    // the core's code and its spec message.
    CHECK(fromCore(isoline::api::Trap { isoline::api::TrapCode::Interrupted })
          == trapOf(TrapCode::Interrupted));
    auto const unreachable = fromCore(isoline::api::Trap { isoline::api::TrapCode::Unreachable });
    CHECK(unreachable.code == TrapCode::Core);
    CHECK(unreachable.core == isoline::api::TrapCode::Unreachable);
    CHECK(unreachable.message() == "unreachable");
    auto const element = fromCore(isoline::api::Trap { isoline::api::TrapCode::UndefinedElement, 5 });
    CHECK(element.message() == "undefined element 5");
}

TEST_CASE("Trap.checkRange")
{
    CHECK(checkRange(8, 16, 8, 24).has_value());
    CHECK(checkRange(0, 0, 1, 0).has_value());
    CHECK(trapIn(checkRange(4, 8, 8, 4096)) == trapOf(TrapCode::UnalignedPointer, 4, 8));
    CHECK(trapIn(checkRange(4088, 16, 8, 4096)) == outOfBounds(4088, 16, 4096));
    // Alignment is checked first, as definitions.py does.
    CHECK(trapIn(checkRange(4093, 16, 2, 4096)).code == TrapCode::UnalignedPointer);
    // 64-bit arithmetic: a range that would wrap 32 bits is out of bounds, never at a low address.
    CHECK(trapIn(checkRange(0xffff'fff0U, 0x20, 1, uint64_t { 1 } << 32U)).code == TrapCode::OutOfBounds);
}

TEST_CASE("Trap.pendingCrossesCoreFrames")
{
    // A host function raises a component trap: it crosses the core frames as HostTrap, the core call
    // fails with it, and the carrier hands the component trap back exactly once.
    auto pending = PendingTrap {};
    auto imports = isoline::api::Imports {};
    imports.define(
        "env",
        "raise",
        isoline::api::FuncType {},
        isoline::api::makeHostFunction(
            [&](isoline::api::HostContext&,
                std::span<isoline::api::Value const>,
                std::span<isoline::api::Value>) noexcept -> std::expected<void, isoline::api::Abrupt> {
                pending.raise(Trap { .code = TrapCode::UnknownHandle, .arguments = { "5" } });
                return std::unexpected { isoline::api::Abrupt { carrierTrap() } };
            }));
    auto builder = isoline::binary::testing::ModuleBuilder {};
    builder.type(isoline::api::FuncType {})
        .importFunction("env", "raise", 0)
        .function(0, {}, isoline::binary::testing::call(0))
        .exportFunction("run", 1);
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto const module = engine.load(builder.build());
    REQUIRE(module.has_value());
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const run = instance->function("run");
    REQUIRE(run.has_value());

    CHECK_FALSE(pending.isPending());
    auto const called = instance->call(*run, {}, {});
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure() == isoline::api::CallFailure::Trap);
    CHECK(called.error().detail == isoline::api::CallError::Detail { carrierTrap() });
    CHECK(pending.isPending());
    CHECK(pending.take() == Trap { .code = TrapCode::UnknownHandle, .arguments = { "5" } });
    CHECK_FALSE(pending.take().has_value());
    CHECK_FALSE(pending.isPending());
}

TEST_CASE("Trap.firstRaisedWins")
{
    // A trap raised while the first unwinds (a host swallowing it, then failing again) does not replace
    // the first: the first trap is what ended the call.
    auto pending = PendingTrap {};
    pending.raise(trapOf(TrapCode::UnknownHandle, 5));
    pending.raise(trapOf(TrapCode::CannotEnter));
    CHECK(pending.take() == trapOf(TrapCode::UnknownHandle, 5));
    pending.raise(trapOf(TrapCode::CannotEnter));
    CHECK(pending.take() == trapOf(TrapCode::CannotEnter));
}
