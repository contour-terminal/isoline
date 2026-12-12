// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/AsyncBuiltins.hpp>

#include <core/Assert.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/GuestMemory.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/validate/Subtyping.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::TrapCode;
using canonical::trapOf;

namespace
{

    /// The function type `func(v: result)` of a `task.return` of @p result, whose lowering is its core type.
    [[nodiscard]] types::FunctionTypeInfo taskReturnType(std::optional<types::TypeId> result)
    {
        auto type = types::FunctionTypeInfo {};
        if (result)
            type.params.emplace_back(types::SharedName { std::string { "v" } }, *result);
        return type;
    }

    /// Whether `task.return`'s options @p given are the task's @p task (definitions.py's LiftOptions.equal):
    /// the string encoding, and the memory when `task.return` names one. One that names none needs none (its
    /// result holds no pointer), as Wasmtime 51 rules (concurrent.rs, task_return), so a lift with a memory
    /// may return a scalar result through a `task.return` without one (cross-abi-calls).
    [[nodiscard]] bool sameLiftOptions(ResolvedOptions const& given, ResolvedOptions const& task) noexcept
    {
        if (given.encoding != task.encoding)
            return false;
        return !given.memory || (task.memory && given.memory->address() == task.memory->address());
    }

    /// Whether `task.return`'s result type @p given is the task's @p task (definitions.py compares them
    /// structurally): equal ids are equal types; two definitions of one structure are two ids, compared by
    /// the validator's equality (Wasmtime 51 compares interned type indices, structural too).
    [[nodiscard]] bool sameResult(types::TypeArena const& arena,
                                  std::optional<types::TypeId> given,
                                  std::optional<types::TypeId> task)
    {
        if (given == task)
            return true;
        if (!given || !task)
            return false;
        auto const none = validate::ResourceMapping {};
        auto relation = validate::TypeRelation { arena, arena, none, ComponentLimits {} };
        return relation.isEqual(*given, *task).has_value();
    }

    /// The abrupt end of a built-in's core call that failed with @p error: a trap crosses the core frames as
    /// the carrier, which the call that sees it fail takes back (A4); a host failure stays one.
    [[nodiscard]] isoline::api::Abrupt abruptOf(IBuiltinHost& host, CallError error)
    {
        if (auto* trap = std::get_if<Trap>(&error))
        {
            host.pendingTrap().raise(std::move(*trap));
            return isoline::api::Abrupt { canonical::carrierTrap() };
        }
        return isoline::api::Abrupt { std::get<isoline::api::HostFailure>(std::move(error)) };
    }

    /// `task.return`'s core function.
    class TaskReturn final: public isoline::api::IHostFunction
    {
      public:
        explicit TaskReturn(BuiltinBinding binding): _binding { std::move(binding) } {}

        [[nodiscard]] std::expected<void, isoline::api::Abrupt> call(
            isoline::api::HostContext& /*context*/,
            std::span<isoline::api::Value const> args,
            std::span<isoline::api::Value> /*results*/) noexcept override
        {
            auto returned = taskReturn(_binding, args);
            if (returned)
                return {};
            return std::unexpected { abruptOf(_binding.host, std::move(returned.error())) };
        }

      private:
        BuiltinBinding _binding;
    };

    /// What an async built-in's core function runs: its core arguments in, its one result (an i32's or an
    /// i64's bits) out if it has one.
    using AsyncOperation = std::function<std::expected<std::optional<uint64_t>, CallError>(
        std::span<isoline::api::Value const>)>;

    /// The core function of a task, subtask, waitable, context or thread built-in: runs its operation and
    /// writes its result as its core type says.
    class AsyncBuiltin final: public isoline::api::IHostFunction
    {
      public:
        AsyncBuiltin(IBuiltinHost& host, isoline::api::ValueKind result, AsyncOperation operation) noexcept:
            _host { &host }, _result { result }, _operation { std::move(operation) }
        {
        }

        [[nodiscard]] std::expected<void, isoline::api::Abrupt> call(
            isoline::api::HostContext& /*context*/,
            std::span<isoline::api::Value const> args,
            std::span<isoline::api::Value> results) noexcept override
        {
            auto outcome = _operation(args);
            if (!outcome)
                return std::unexpected { abruptOf(*_host, std::move(outcome.error())) };
            // The store checked the results' count against the function's type.
            auto const produced = outcome->has_value();
            ISOLINE_PRECONDITION(results.size() == (produced ? 1U : 0U));
            if (!*outcome)
                return {};
            if (_result == isoline::api::ValueKind::I64)
                results[0] = isoline::api::I64 { .bits = **outcome };
            else
                results[0] = isoline::api::I32 { .bits = static_cast<uint32_t>(**outcome) };
            return {};
        }

      private:
        IBuiltinHost* _host;
        isoline::api::ValueKind _result; ///< The core type of its result, if it has one.
        AsyncOperation _operation;
    };

    /// The bits of an i32 or an i64 core argument.
    [[nodiscard]] uint64_t bitsOf(isoline::api::Value const& value) noexcept
    {
        if (auto const* const wide = std::get_if<isoline::api::I64>(&value))
            return wide->bits;
        ISOLINE_PRECONDITION(std::holds_alternative<isoline::api::I32>(value));
        if (auto const* const narrow = std::get_if<isoline::api::I32>(&value))
            return narrow->bits;
        return 0; // uncovered(defence)
    }

    /// The core i32 type.
    constexpr auto CoreI32 = isoline::api::ValueType { .kind = isoline::api::ValueKind::I32 };

    /// A built-in's core function of type @p type running @p operation.
    [[nodiscard]] BuiltinFunction asyncBuiltin(BuiltinBinding const& binding,
                                               isoline::api::FuncType type,
                                               AsyncOperation operation)
    {
        auto const result = type.results.empty() ? isoline::api::ValueKind::I32 : type.results.front().kind;
        return BuiltinFunction { .type = std::move(type),
                                 .function = std::make_shared<AsyncBuiltin>(
                                     binding.host, result, std::move(operation)) };
    }

    /// Nothing, as an operation without a result returns it.
    [[nodiscard]] std::expected<std::optional<uint64_t>, CallError> noResult(
        std::expected<void, Trap> outcome)
    {
        if (!outcome)
            return std::unexpected { CallError { std::move(outcome.error()) } };
        return std::optional<uint64_t> {};
    }

    /// An operation's one result, or its error.
    template <typename T, typename E>
    [[nodiscard]] std::expected<std::optional<uint64_t>, CallError> oneResult(std::expected<T, E> outcome)
    {
        if (!outcome)
            return std::unexpected { CallError { std::move(outcome.error()) } };
        return std::optional<uint64_t> { static_cast<uint64_t>(*outcome) };
    }

    /// The trap of an instance that may not leave now.
    [[nodiscard]] std::expected<void, Trap> checkMayLeave(IBuiltinHost& host, uint32_t instance)
    {
        if (host.resources().instances()[instance].mayLeave == MayLeave::No)
            return std::unexpected { trapOf(TrapCode::CannotLeave) };
        return {};
    }

    /// The current thread: what a built-in reading or blocking its thread needs.
    /// @return It; or BlockSync off one (a start function), where nothing runs on a thread.
    [[nodiscard]] std::expected<std::reference_wrapper<Thread>, Trap> currentThreadOf(IBuiltinHost& host)
    {
        auto* const thread = host.currentThread();
        if (thread == nullptr)
            return std::unexpected { trapOf(TrapCode::BlockSync) };
        return std::ref(*thread);
    }

} // namespace

std::expected<void, CallError> taskReturn(BuiltinBinding const& binding,
                                          std::span<isoline::api::Value const> flatArgs)
{
    auto& host = binding.host;
    if (host.resources().instances()[binding.instance].mayLeave == MayLeave::No)
        return std::unexpected { CallError { trapOf(TrapCode::CannotLeave) } };
    // definitions.py's current_task(): the innermost call's. A task lifted without `async` returns its
    // results itself, and one on its caller's stack has no function of its own to return from.
    auto* const task = host.currentTask();
    auto const* const function = task != nullptr ? task->function() : nullptr;
    if (function == nullptr || function->options.abi == canonical::AsyncOption::Sync)
        return std::unexpected { CallError { trapOf(TrapCode::TaskSynchronous, "task.return") } };
    // Another component's arena is another component's task.
    auto const& type = (*function->side.arena)[function->type];
    if (binding.side.arena != function->side.arena
        || !sameResult(*binding.side.arena, binding.valueType, type.result)
        || !sameLiftOptions(binding.options, function->options))
        return std::unexpected { CallError { trapOf(TrapCode::TaskReturnMismatch) } };
    return host.returnFromTask(*task, binding, flatArgs);
}

std::expected<void, CallError> deliverTaskReturn(ComponentStore& store,
                                                 Task& task,
                                                 BuiltinBinding const& binding,
                                                 std::span<isoline::api::Value const> flatArgs)
{
    auto const* const function = task.function();
    Require(function != nullptr);
    auto const& type = (*function->side.arena)[function->type];
    auto& resources = store.resources();
    auto handles = ResourceOperations { resources, binding.instance, *binding.side.bindings, task.id() };
    auto memory = std::optional<GuestMemory> {};
    if (binding.options.memory)
        memory.emplace(store,
                       *binding.options.memory,
                       binding.options.realloc,
                       binding.options.pointer,
                       store.instanceState(binding.instance),
                       MemoryViewing::None);
    auto context = canonical::LiftContext { .arena = *binding.side.arena,
                                            .layouts = binding.side.layouts->all(),
                                            .memory = memory ? &*memory : nullptr,
                                            .encoding = binding.options.encoding,
                                            .budget = store.liveBytes(),
                                            .handles = handles,
                                            .scratch = store.scratch(),
                                            .pointer = binding.options.pointer };
    auto const results =
        type.result ? std::vector<types::TypeId> { *type.result } : std::vector<types::TypeId> {};
    auto lifted = canonical::liftFlat(context, results, flatArgs, canonical::MaxFlatParams);
    if (!lifted)
    {
        // The owns lifted before the failure left the callee's table: they go back, as liftedCall()'s do.
        store.undeliver(handles.takeLiftedOwns(), OwnHolder::Guest);
        return std::unexpected { CallError { std::move(lifted.error()) } };
    }
    return returnToCaller(store, task, std::move(*lifted), type.handles);
}

BuiltinFunction makeTaskReturn(BuiltinBinding const& binding)
{
    auto const signature = canonical::flattenFunction(*binding.side.layouts,
                                                      taskReturnType(binding.valueType),
                                                      binding.options.abiOptions(),
                                                      canonical::FlattenContext::Lower);
    return BuiltinFunction { .type = coreFunctionType(signature),
                             .function = std::make_shared<TaskReturn>(binding) };
}

std::expected<void, Trap> backpressureInc(IBuiltinHost& host, uint32_t instance)
{
    auto& state = host.resources().instances()[instance];
    Require(state.backpressure < MaxBackpressure);
    if (state.backpressure + 1 == MaxBackpressure)
        return std::unexpected { trapOf(TrapCode::BackpressureOverflow) };
    ++state.backpressure;
    return {};
}

std::expected<void, Trap> backpressureDec(IBuiltinHost& host, uint32_t instance)
{
    auto& state = host.resources().instances()[instance];
    if (state.backpressure == 0)
        return std::unexpected { trapOf(TrapCode::BackpressureUnderflow) };
    --state.backpressure;
    return {};
}

std::expected<void, CallError> taskCancel(IBuiltinHost& host, uint32_t instance)
{
    if (auto left = checkMayLeave(host, instance); !left)
        return std::unexpected { CallError { std::move(left.error()) } };
    // definitions.py's trap_if(not task.opts.async_): only a task lifted `async` resolves itself.
    auto* const task = host.currentTask();
    auto const* const function = task != nullptr ? task->function() : nullptr;
    if (function == nullptr || function->options.abi == canonical::AsyncOption::Sync)
        return std::unexpected { CallError { trapOf(TrapCode::TaskSynchronous, "task.cancel") } };
    return task->cancel();
}

std::expected<uint64_t, Trap> contextGet(IBuiltinHost& host, uint32_t slot)
{
    return currentThreadOf(host).transform([slot](Thread& thread) noexcept {
        auto const& storage = thread.storage();
        ISOLINE_PRECONDITION(slot < storage.size());
        return storage[slot];
    });
}

std::expected<void, Trap> contextSet(IBuiltinHost& host, uint32_t slot, uint64_t value)
{
    return currentThreadOf(host).transform([slot, value](Thread& thread) noexcept {
        auto& storage = thread.storage();
        ISOLINE_PRECONDITION(slot < storage.size());
        storage[slot] = value;
    });
}

namespace
{

    /// The core type of a built-in taking @p params i32s and returning @p results.
    [[nodiscard]] isoline::api::FuncType i32Type(std::size_t params, std::size_t results)
    {
        return isoline::api::FuncType { .params = std::vector(params, CoreI32),
                                        .results = std::vector(results, CoreI32) };
    }

    /// The core type of a `context.get` or `context.set`: its first immediate, i32 or i64 (validated).
    [[nodiscard]] isoline::api::ValueType contextTypeOf(BuiltinBinding const& binding) noexcept
    {
        ISOLINE_PRECONDITION(binding.immediates.size() == 2);
        return static_cast<binary::CoreValueKind>(binding.immediates[0]) == binary::CoreValueKind::I64
                   ? isoline::api::ValueType { .kind = isoline::api::ValueKind::I64 }
                   : CoreI32;
    }

    /// The slot of a `context.get` or `context.set`: its second immediate, 0 or 1 (validated).
    [[nodiscard]] uint32_t contextSlotOf(BuiltinBinding const& binding) noexcept
    {
        ISOLINE_PRECONDITION(binding.immediates.size() == 2);
        return binding.immediates[1];
    }

} // namespace

BuiltinFunction makeBackpressureInc(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding, i32Type(0, 0), [&host = binding.host, instance = binding.instance](auto) {
        return noResult(backpressureInc(host, instance));
    });
}

BuiltinFunction makeBackpressureDec(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding, i32Type(0, 0), [&host = binding.host, instance = binding.instance](auto) {
        return noResult(backpressureDec(host, instance));
    });
}

BuiltinFunction makeTaskCancel(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding,
                        i32Type(0, 0),
                        [&host = binding.host, instance = binding.instance](
                            auto) -> std::expected<std::optional<uint64_t>, CallError> {
                            if (auto cancelled = taskCancel(host, instance); !cancelled)
                                return std::unexpected { std::move(cancelled.error()) };
                            return std::optional<uint64_t> {};
                        });
}

BuiltinFunction makeContextGet(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding,
                        isoline::api::FuncType { .params = {}, .results = { contextTypeOf(binding) } },
                        [&host = binding.host, slot = contextSlotOf(binding)](auto) {
                            return oneResult(contextGet(host, slot));
                        });
}

BuiltinFunction makeContextSet(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding,
        isoline::api::FuncType { .params = { contextTypeOf(binding) }, .results = {} },
        [&host = binding.host, slot = contextSlotOf(binding)](std::span<isoline::api::Value const> args) {
            return noResult(contextSet(host, slot, bitsOf(args[0])));
        });
}

} // namespace isoline::component::runtime
