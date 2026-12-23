// SPDX-License-Identifier: Apache-2.0
#pragma once

// core::async coroutines as asynchronous host functions (P12 D11): a body that returns a
// core::async::Task, run to its first suspension when the call starts and settling the call when it ends,
// whichever thread resumes it then. The Task's stop is requested whenever the call ends: on its cancellation,
// on the store's lockdown, at the store's end, and when the call settles otherwise. A header of its own, over
// Typed.hpp's makeTypedAsyncHostFunction(), so that only an embedder that links isoline::component_async_task
// links core::async: the component library itself does not.

#include <core/async/Cancellation.hpp>
#include <core/async/StopToken.hpp>
#include <core/async/Task.hpp>

#include <atomic>
#include <coroutine>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include <isoline/api/Types.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/Typed.hpp>

namespace isoline::component::api::typed
{

/// The code of the HostFailure (kind Embedder) a call of a makeTaskHostFunction() body fails with when its
/// coroutine throws: anything but core::async::OperationCancelled, or that one when the call's caller did
/// not ask for its cancellation.
inline constexpr uint32_t TaskThrewCode = 0xA5;

namespace detail
{
    /// The failure of a call whose coroutine threw.
    [[nodiscard]] inline isoline::api::HostFailure taskThrew() noexcept
    {
        return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                           .code = TaskThrewCode,
                                           .mismatch = std::nullopt };
    }

    /// What @p T yields when it is a core::async::Task: IsTask, and Yield.
    template <typename T>
    struct TaskOf
    {
        static constexpr bool IsTask = false;
    };

    template <typename T>
    struct TaskOf<core::async::Task<T>>
    {
        static constexpr bool IsTask = true;
        using Yield = T;
    };

    /// Whether @p T is a std::expected of a HostFailure.
    template <typename T>
    inline constexpr bool IsHostExpected = false;

    template <typename T>
    inline constexpr bool IsHostExpected<std::expected<T, isoline::api::HostFailure>> = true;

    /// The coroutine that drives one call's Task, detached: it starts at once, so the Task runs to its first
    /// suspension inside the call's start, settles the call when the Task ends, on whichever thread resumes
    /// it, and frees its own frame then. Its promise carries the call's stop token, which the Task it awaits
    /// inherits (core::async::HasStopToken): it is the root of the call's chain. It tells an executor that
    /// holds the chain parked that the chain is not the executor's to free (it carries no
    /// core::async::CarriesUnownedRoot): a chain abandoned so is leaked, never freed under its waker.
    ///
    /// Its destructor is user-provided, and does nothing, on purpose: see ~TaskDriver().
    struct TaskDriver
    {
        TaskDriver() noexcept = default;
        TaskDriver(TaskDriver const&) noexcept = default;
        TaskDriver(TaskDriver&&) noexcept = default;
        TaskDriver& operator=(TaskDriver const&) noexcept = default;
        TaskDriver& operator=(TaskDriver&&) noexcept = default;

        /// Does nothing, and is defaulted out of line to make this type non-trivially destructible, as
        /// core::async::DetachedTask's is (core-cpp#51): a trivial empty class is returned in a register, and
        /// clang-cl without optimisation keeps the ramp's copy of it in the frame and reloads it from there
        /// on its way out, after a Task that ended inside the call's start, or on another thread, has freed
        /// the frame. A non-trivial destructor has every ABI return it through a pointer the caller passes.
        ~TaskDriver();

        // The coroutine protocol names the promise and its hooks, as the standard binds them by spelling.
        struct promise_type // NOLINT(readability-identifier-naming)
        {
            /// Takes the call's stop token, the driver's first parameter.
            /// @param stop The token.
            template <typename... Rest>
            explicit promise_type(core::async::StopToken stop, Rest const&... /*rest*/) noexcept:
                token { std::move(stop) }
            {
            }

            /// The call's: requested whenever the call ends (on cancel, on lockdown, at the store's end, and
            /// when the call settles otherwise).
            core::async::StopToken token;

            // NOLINTNEXTLINE(readability-identifier-naming)
            [[nodiscard]] TaskDriver get_return_object() const noexcept { return {}; }

            /// Runs the body at once: the call's start runs the Task to its first suspension.
            // NOLINTNEXTLINE(readability-identifier-naming)
            [[nodiscard]] std::suspend_never initial_suspend() const noexcept { return {}; }

            /// Frees the frame at the end: nobody holds it.
            // NOLINTNEXTLINE(readability-identifier-naming)
            [[nodiscard]] std::suspend_never final_suspend() const noexcept { return {}; }

            void return_void() const noexcept {} // NOLINT(readability-identifier-naming)

            /// Unreachable: the body catches everything.
            // uncovered-begin(unreachable)
            // NOLINTNEXTLINE(readability-identifier-naming)
            void unhandled_exception() const noexcept { std::terminate(); }
            // uncovered-end(unreachable)

            /// @return The call's stop token, which the Task awaited inherits.
            [[nodiscard]] core::async::StopToken const& stopToken() const noexcept { return token; }
        };
    };

    inline TaskDriver::~TaskDriver() = default;

    static_assert(!std::is_trivially_destructible_v<TaskDriver>,
                  "a trivial TaskDriver is one clang-cl at -O0 reads back from a freed frame (core-cpp#51)");

    /// Whether a call's caller asked for its cancellation.
    enum class CancelAsked : uint8_t
    {
        No,  ///< It did not: a stop of the Task is the store's letting go of the call.
        Yes, ///< It did.
    };

    /// The stop of one call's Task, which the call's cancel callback holds (IHostCompletion::onCancel()). It
    /// requests the stop when the caller asks for the call's cancellation (cancel()), and when the store lets
    /// go of the callback unrun: the call's end, the store's lockdown, or its end (HostSettlement::end()),
    /// as Wasmtime drops a func_wrap_concurrent future with its store. A Task that learns of the latter so
    /// ends unheard: whatever settles the call then does nothing.
    class TaskStop
    {
      public:
        /// @param source The Task's stop source.
        /// @param asked Where cancel() marks the caller's request, which the driver reads.
        TaskStop(core::async::StopSource source, std::shared_ptr<std::atomic<CancelAsked>> asked) noexcept:
            _source { std::move(source) }, _asked { std::move(asked) }
        {
        }
        TaskStop(TaskStop const&) = delete;
        TaskStop& operator=(TaskStop const&) = delete;
        TaskStop(TaskStop&&) = delete;
        TaskStop& operator=(TaskStop&&) = delete;

        /// The store let go of the callback: the stop, unless it was requested.
        ~TaskStop() { _source.request_stop(); }

        /// The caller asked for the call's cancellation: marks it asked, then requests the stop.
        void cancel() noexcept
        {
            _asked->store(CancelAsked::Yes, std::memory_order_release);
            _source.request_stop();
        }

      private:
        core::async::StopSource _source;
        std::shared_ptr<std::atomic<CancelAsked>> _asked;
    };

    /// Drives the Task @p body makes of @p values and settles @p completion with how it ends: resolved with
    /// what it yields, failed with the HostFailure it yields, cancelled when it threw
    /// core::async::OperationCancelled after the caller asked for the cancellation (@p asked), failed
    /// taskThrew() when it threw anything else, or that one unasked.
    /// @param stop The call's stop token, which the promise takes.
    /// @param asked Whether the caller asked for the call's cancellation, as TaskStop::cancel() marks it.
    /// @param body The body; the frame keeps it, as a coroutine body may refer to itself while suspended.
    /// @param completion The call's end.
    /// @param values The arguments, which the frame keeps while the Task runs.
    template <typename Result, typename F, typename... Params>
    TaskDriver drive(core::async::StopToken /*stop*/,
                     std::shared_ptr<std::atomic<CancelAsked> const> asked,
                     std::shared_ptr<F> body,
                     TypedCompletion<Result> completion,
                     Params... values)
    {
        using Yield = TaskOf<std::invoke_result_t<F&, Params...>>::Yield;
        try
        {
            if constexpr (std::is_void_v<Yield>)
            {
                co_await std::invoke(*body, std::move(values)...);
                completion.resolve();
            }
            else
            {
                auto yielded = co_await std::invoke(*body, std::move(values)...);
                if constexpr (IsHostExpected<Yield>)
                {
                    if (!yielded)
                        completion.fail(yielded.error());
                    else if constexpr (std::is_void_v<typename Yield::value_type>
                                       || !TypedCompletion<Result>::HasResult)
                        completion.resolve();
                    else
                        completion.resolve(std::move(*yielded));
                }
                else if constexpr (TypedCompletion<Result>::HasResult)
                    completion.resolve(std::move(yielded));
                else
                    completion.resolve();
            }
        }
        catch (core::async::OperationCancelled const&)
        {
            // Read before the settlement: the stop of a call the store let go of was not asked for, and
            // its cancelled() would break IHostCompletion's precondition.
            if (asked->load(std::memory_order_acquire) == CancelAsked::Yes)
                completion.cancelled();
            else
                completion.fail(taskThrew());
        }
        catch (...)
        {
            completion.fail(taskThrew());
        }
    }

    template <typename Signature>
    struct TaskSignature;

    /// The bodies makeTaskHostFunction() takes for a function type `Result(Params...)`, and the host
    /// function it makes of one.
    template <typename Result, typename... Params>
    struct TaskSignature<Result(Params...)>
    {
        /// Whether @p Yield is what a body's Task may yield: the result, or it or a HostFailure.
        template <typename Yield>
        static constexpr bool IsYield =
            std::is_same_v<Yield, Result>
            || std::is_same_v<Yield, std::expected<Result, isoline::api::HostFailure>>;

        /// Whether @p F takes the call's HostComponentContext before the parameters.
        template <typename F>
        static constexpr bool TakesContext = std::is_invocable_v<F&, HostComponentContext&, Params...>;

        /// A body that takes the context, bound to one call's: what drive() calls with the parameters alone.
        /// The context holds only while the Task runs inside the call's start, to its first suspension.
        template <typename F>
        struct ContextBody
        {
            std::shared_ptr<F> body;       ///< The body.
            HostComponentContext* context; ///< The call's context.

            auto operator()(Params... values) { return std::invoke(*body, *context, std::move(values)...); }
        };

        /// Whether @p F, called with the parameters (optionally preceded by the context), makes a Task of
        /// what a body yields.
        template <typename F>
        [[nodiscard]] static consteval bool isBody() noexcept
        {
            if constexpr (TakesContext<F>)
                return isBody<ContextBody<F>>();
            else if constexpr (std::is_invocable_v<F&, Params...>)
            {
                using Made = std::invoke_result_t<F&, Params...>;
                if constexpr (TaskOf<Made>::IsTask)
                    return IsYield<typename TaskOf<Made>::Yield>;
                else
                    return false;
            }
            else
                return false;
        }

        /// The asynchronous host function running @p body.
        template <typename F>
        [[nodiscard]] static std::shared_ptr<IAsyncHostComponentFunction> make(std::shared_ptr<F> body)
        {
            if constexpr (TakesContext<F>)
                return makeTypedAsyncHostFunction<Result(Params...)>(
                    [body = std::move(body)](HostComponentContext& context,
                                             Params... values,
                                             TypedCompletion<Result> completion) noexcept
                        -> std::expected<void, isoline::api::HostFailure> {
                        try
                        {
                            return start(std::make_shared<ContextBody<F>>(ContextBody<F> { body, &context }),
                                         std::move(completion),
                                         std::move(values)...);
                        }
                        catch (...)
                        {
                            // uncovered-begin(host-memory)
                            return std::unexpected { taskThrew() };
                        }
                        // uncovered-end(host-memory)
                    });
            else
                return makeTypedAsyncHostFunction<Result(Params...)>(
                    [body = std::move(body)](Params... values, TypedCompletion<Result> completion) noexcept
                        -> std::expected<void, isoline::api::HostFailure> {
                        try
                        {
                            return start(body, std::move(completion), std::move(values)...);
                        }
                        catch (...)
                        {
                            // uncovered-begin(host-memory)
                            return std::unexpected { taskThrew() };
                        }
                        // uncovered-end(host-memory)
                    });
        }

        /// Starts one call: its stop, its cancellation, and the driver of @p body's Task.
        /// @throws std::bad_alloc When the call's records cannot be stored.
        template <typename F>
        static std::expected<void, isoline::api::HostFailure> start(std::shared_ptr<F> body,
                                                                    TypedCompletion<Result> completion,
                                                                    Params... values)
        {
            auto source = core::async::StopSource {};
            auto token = source.get_token();
            auto asked = std::make_shared<std::atomic<CancelAsked>>(CancelAsked::No);
            completion.onCancel(
                [stop = std::make_shared<TaskStop>(std::move(source), asked)]() noexcept { stop->cancel(); });
            drive<Result>(std::move(token),
                          std::move(asked),
                          std::move(body),
                          std::move(completion),
                          std::move(values)...);
            return {};
        }
    };
} // namespace detail

/// Whether makeTaskHostFunction<Signature>() takes @p F: a callable, called with the parameters (by value,
/// as rvalues), optionally preceded by the call's HostComponentContext& (good until the Task's first
/// suspension only, as the call's start returns then), that makes a core::async::Task of the result type, or
/// of it or a HostFailure (std::expected<Result, isoline::api::HostFailure>); void for no result.
template <typename Signature, typename F>
concept canMakeTaskHostFunction = detail::TaskSignature<Signature>::template isBody<F>();

/// An asynchronous host function of @p Signature, `Result(Params...)`, whose body is a core::async coroutine,
/// for Linker::defineAsyncFunction() with asyncFunctionType<Signature>(). Each call reads the arguments as
/// makeTypedAsyncHostFunction() does and runs the Task @p function makes of them to its first suspension;
/// the call resolves with what it yields, or fails with the HostFailure it yields, once it ends, on
/// whichever thread resumes it then (an executor's, a waker's). The call's cancellation, which its caller
/// asks for, requests the stop of the Task's token (core::async::thisCoroStopToken()), as Wasmtime 51 drops a
/// func_wrap_concurrent future: the call is cancelled when the Task then throws
/// core::async::OperationCancelled, and resolves when it returns anyway. Anything else the Task throws, or
/// that one unasked, fails the call HostFailure{Embedder, TaskThrewCode} and locks the store down. The
/// store's letting go of the call (its lockdown, or its end) requests the stop too, as Wasmtime drops the
/// future with its store; how the Task ends then is not heard. A Task that never ends keeps the call
/// outstanding while its frame lives, as Wasmtime's never-ending future does: a guest waiting on it waits
/// (a synchronous call blocks until interrupted) rather than traps `deadlock detected`, and an executor that
/// drops the frame parked leaks it, with the call's end.
/// @param function The body (canMakeTaskHostFunction); the calls share it, and each keeps it while its Task
///        runs, so a coroutine lambda's captures outlive the host function's definition.
/// @return The host function.
/// @throws std::bad_alloc When it cannot be stored.
template <typename Signature, typename F>
    requires canMakeTaskHostFunction<Signature, F>
[[nodiscard]] std::shared_ptr<IAsyncHostComponentFunction> makeTaskHostFunction(F function)
{
    return detail::TaskSignature<Signature>::make(std::make_shared<F>(std::move(function)));
}

/// A Task that yields @p failure at once: what a generated binding's asynchronous body returns when the call
/// fails before its body runs (a handle naming no host object).
template <typename R>
[[nodiscard]] core::async::Task<std::expected<R, isoline::api::HostFailure>> failedTask(
    isoline::api::HostFailure failure)
{
    co_return std::unexpected { failure };
}

} // namespace isoline::component::api::typed
