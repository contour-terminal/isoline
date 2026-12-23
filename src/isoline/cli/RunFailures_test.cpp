// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/cli/RunFailures.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::cli::Failure;
using isoline::cli::Refusal;
namespace api = isoline::api;

namespace
{
/// A call that ended with @p detail.
api::CallError callEndedWith(api::CallError::Detail detail)
{
    return api::CallError { .detail = std::move(detail), .refusedGrowth = {} };
}

/// Checks a failure's refusal and message.
void requireFailure(Failure const& failure, Refusal refusal, std::string const& message)
{
    CHECK(failure.refusal == refusal);
    CHECK(failure.message == message);
}
} // namespace

TEST_CASE("RunFailures.storeRefusalsNameTheirReason")
{
    using isoline::cli::storeFailure;
    requireFailure(
        storeFailure(api::StoreError::NativeStackTooSmall, "a.wasm"),
        Refusal::EngineRefused,
        "a.wasm: error: the engine cannot run here: this thread's stack is too small for the store's limits");
    requireFailure(storeFailure(api::StoreError::StackBoundsUnavailable, "a.wasm"),
                   Refusal::EngineRefused,
                   "a.wasm: error: the engine cannot run here: the system does not report where this "
                   "thread's stack ends");
    requireFailure(
        storeFailure(api::StoreError::NoBackendForHost, "a.wasm"),
        Refusal::EngineRefused,
        "a.wasm: error: the engine cannot run here: the compiled engine has no backend for this host");
    requireFailure(storeFailure(api::StoreError::HostMemory, "a.wasm"),
                   Refusal::EngineRefused,
                   "a.wasm: error: the engine cannot run here: the host refused the address space of the "
                   "store's dispatch rows");
    requireFailure(storeFailure(api::StoreError::DebugCodeMissing, "a.wasm"),
                   Refusal::EngineRefused,
                   "a.wasm: error: the engine cannot run here: a debugger needs an engine of debug code");
    requireFailure(
        storeFailure(api::StoreError::DebuggerWithObserver, "a.wasm"),
        Refusal::EngineRefused,
        "a.wasm: error: the engine cannot run here: a store has a debugger or a poll observer, not both");
    requireFailure(storeFailure(api::StoreError::DebuggerInUse, "a.wasm"),
                   Refusal::EngineRefused,
                   "a.wasm: error: the engine cannot run here: the debugger is attached to another store");
}

TEST_CASE("RunFailures.callsEndInATrapOrAnInternalError")
{
    using isoline::cli::callFailure;
    SECTION("a trap, by its specification message")
    {
        requireFailure(
            callFailure(callEndedWith(api::Trap { isoline::runtime::TrapCode::Unreachable }), "a.wasm"),
            Refusal::Trapped,
            "a.wasm: trap: unreachable");
    }
    SECTION("an exception nothing caught")
    {
        requireFailure(callFailure(callEndedWith(api::UncaughtException {}), "a.wasm"),
                       Refusal::Trapped,
                       "a.wasm: trap: uncaught exception");
    }
    SECTION("what the tool never causes")
    {
        auto const internal = std::string { "a.wasm: error: internal error: the call was refused" };
        requireFailure(
            callFailure(callEndedWith(api::HostFailure {}), "a.wasm"), Refusal::InternalError, internal);
        requireFailure(
            callFailure(callEndedWith(api::ValueMismatch {}), "a.wasm"), Refusal::InternalError, internal);
        requireFailure(
            callFailure(callEndedWith(api::ForeignHandle {}), "a.wasm"), Refusal::InternalError, internal);
        requireFailure(
            callFailure(callEndedWith(api::StoreDeleted {}), "a.wasm"), Refusal::InternalError, internal);
    }
}

TEST_CASE("RunFailures.instantiationsEndInATrapOrARefusal")
{
    using isoline::cli::instantiateFailure;
    SECTION("its start function's trap, as a call's")
    {
        requireFailure(instantiateFailure(
                           callEndedWith(api::Trap { isoline::runtime::TrapCode::Unreachable }), "a.wasm"),
                       Refusal::Trapped,
                       "a.wasm: trap: unreachable");
    }
    SECTION("an exhausted limit and a refused allocation trap")
    {
        auto const exceeded = api::LimitExceeded {};
        requireFailure(instantiateFailure(exceeded, "a.wasm"),
                       Refusal::Trapped,
                       "a.wasm: trap: " + api::describe(exceeded));
        auto const refused = api::AllocationFailure { .kind = isoline::binary::ExternKind::Memory,
                                                      .reason = api::Refusal::Limit };
        requireFailure(instantiateFailure(refused, "a.wasm"),
                       Refusal::Trapped,
                       "a.wasm: trap: " + std::string { api::describe(refused.reason) });
    }
    SECTION("the host out of memory")
    {
        requireFailure(instantiateFailure(api::HostMemoryExhausted {}, "a.wasm"),
                       Refusal::OutOfMemory,
                       "a.wasm: error: out of memory");
    }
    SECTION("a native stack grant below the wide figure, as the engine's refusal")
    {
        requireFailure(instantiateFailure(
                           api::NativeGrantBelowRequired { .required = 65536, .granted = 4096 }, "a.wasm"),
                       Refusal::EngineRefused,
                       "a.wasm: error: the engine cannot run here: the module needs a native stack grant of "
                       "65536 bytes, not "
                       "4096");
    }
    SECTION("an allocation the host had no memory for, as the host out of memory, no trap")
    {
        auto const refused = api::AllocationFailure { .kind = isoline::binary::ExternKind::Memory,
                                                      .reason = api::Refusal::HostMemory };
        requireFailure(
            instantiateFailure(refused, "a.wasm"), Refusal::OutOfMemory, "a.wasm: error: out of memory");
    }
    SECTION("what a module without imports in its own engine's store never meets")
    {
        auto const internal = std::string { "a.wasm: error: internal error: instantiation refused" };
        requireFailure(
            instantiateFailure(api::EngineMismatch {}, "a.wasm"), Refusal::InternalError, internal);
        requireFailure(
            instantiateFailure(api::ImportCountMismatch {}, "a.wasm"), Refusal::InternalError, internal);
        requireFailure(instantiateFailure(api::ForeignImport {}, "a.wasm"), Refusal::InternalError, internal);
        requireFailure(instantiateFailure(
                           api::LinkError { isoline::runtime::LinkErrorCode::UnknownImport, 0 }, "a.wasm"),
                       Refusal::InternalError,
                       internal);
    }
}
