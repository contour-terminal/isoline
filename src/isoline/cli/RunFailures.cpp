// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/RunFailures.hpp>

#include <core/Overloaded.hpp>

#include <format>
#include <string_view>
#include <variant>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/cli/Verbs.hpp>

namespace isoline::cli
{

namespace
{
    /// Why a store could not be made, in words.
    /// @param error The refusal.
    /// @return Its reason.
    std::string_view storeReason(api::StoreError error)
    {
        switch (error)
        {
            case api::StoreError::NativeStackTooSmall:
                return "this thread's stack is too small for the store's limits";
            case api::StoreError::StackBoundsUnavailable:
                return "the system does not report where this thread's stack ends";
            case api::StoreError::NoBackendForHost: return "the compiled engine has no backend for this host";
            case api::StoreError::HostMemory:
                return "the host refused the address space of the store's dispatch rows";
            case api::StoreError::DebugCodeMissing: return "a debugger needs an engine of debug code";
            case api::StoreError::DebuggerWithObserver:
                return "a store has a debugger or a poll observer, not both";
            case api::StoreError::DebuggerInUse: return "the debugger is attached to another store";
        }
        return "the store was refused"; // uncovered(exhaustive-switch)
    }

    /// The host out of memory, however the store learnt it.
    /// @param input The input's path.
    /// @return OutOfMemory.
    Failure outOfMemory(std::string_view input)
    {
        return Failure { .refusal = Refusal::OutOfMemory,
                         .message = std::format("{}: error: out of memory", input) };
    }
} // namespace

Failure storeFailure(api::StoreError error, std::string_view input)
{
    return Failure { .refusal = Refusal::EngineRefused,
                     .message = std::format(
                         "{}: error: the engine cannot run here: {}", input, storeReason(error)) };
}

Failure callFailure(api::CallError const& error, std::string_view input)
{
    return std::visit(
        core::Overloaded {
            [input](api::Trap const& trap) {
                return Failure { .refusal = Refusal::Trapped,
                                 .message = std::format("{}: trap: {}", input, api::specMessage(trap)) };
            },
            [input](api::UncaughtException const&) {
                return Failure { .refusal = Refusal::Trapped,
                                 .message = std::format("{}: trap: uncaught exception", input) };
            },
            [input](auto const&) {
                return Failure { .refusal = Refusal::InternalError,
                                 .message =
                                     std::format("{}: error: internal error: the call was refused", input) };
            },
        },
        error.detail);
}

Failure instantiateFailure(api::InstantiateError const& error, std::string_view input)
{
    return std::visit(
        core::Overloaded {
            [input](api::CallError const& call) { return callFailure(call, input); },
            [input](api::LimitExceeded const& exceeded) {
                return Failure { .refusal = Refusal::Trapped,
                                 .message = std::format("{}: trap: {}", input, api::describe(exceeded)) };
            },
            [input](api::AllocationFailure const& failure) {
                // The host's own shortage is no trap of the guest's: it fails as HostMemoryExhausted does.
                if (failure.reason == api::Refusal::HostMemory)
                    return outOfMemory(input);
                return Failure { .refusal = Refusal::Trapped,
                                 .message =
                                     std::format("{}: trap: {}", input, api::describe(failure.reason)) };
            },
            [input](api::HostMemoryExhausted const&) { return outOfMemory(input); },
            [input](api::NativeGrantBelowRequired const& grant) {
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message = std::format("{}: error: the engine cannot run here: the module "
                                                        "needs a native stack grant of {} bytes, not {}",
                                                        input,
                                                        grant.required,
                                                        grant.granted) };
            },
            [input](auto const&) {
                return Failure { .refusal = Refusal::InternalError,
                                 .message =
                                     std::format("{}: error: internal error: instantiation refused", input) };
            },
        },
        error);
}

} // namespace isoline::cli
