// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/AsyncBuiltins.hpp>

#include <core/Assert.hpp>

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/validate/Subtyping.hpp>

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
            if (auto* trap = std::get_if<Trap>(&returned.error()))
            {
                // The trap crosses the core frames as the carrier; the call that sees it fail takes it back.
                _binding.host.pendingTrap().raise(std::move(*trap));
                return std::unexpected { isoline::api::Abrupt { canonical::carrierTrap() } };
            }
            return std::unexpected { isoline::api::Abrupt {
                std::get<isoline::api::HostFailure>(returned.error()) } };
        }

      private:
        BuiltinBinding _binding;
    };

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

} // namespace isoline::component::runtime
