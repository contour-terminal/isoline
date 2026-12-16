// SPDX-License-Identifier: Apache-2.0
#pragma once

// SPIKE (#385), never merged: a typed call of one (i32) -> i32 guest function, through a generated entry.

#include <algorithm>
#include <bit>
#include <cstdint>
#include <expected>
#include <optional>
#include <utility>

#include <pthread.h>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <core/Assert.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::execution
{

/// The pthread key every thread's threadKey() is kept in (StackBoundsKeyPosix.cpp).
[[nodiscard]] pthread_key_t threadKeySlotForPrototype() noexcept;

class TypedCallPrototype
{
  public:
    using Entry = uint32_t (*)(compiler::ExecutionState*,
                               compiler::InstanceContext const*,
                               void const*,
                               uint32_t) noexcept;

    TypedCallPrototype(api::Store& store, api::Function function);

    [[nodiscard, gnu::always_inline]] std::expected<uint32_t, api::CallError> call(api::Store& store,
                                                                                  uint32_t argument) noexcept
    {
        auto const stack = std::bit_cast<std::uintptr_t>(__builtin_frame_address(0));
        if (store.id().serial() != _serial || !admits(stack)) [[unlikely]]
            return slow(store, argument, stack);
        auto& runtime = *_runtime;
        auto& binding = *_binding;
        auto& state = binding.state;
        auto& context = runtime._threadContext;
        auto& native = context._native;
        auto const maxSteps = runtime._limits.maxSteps;
        auto const maxValues = runtime._limits.maxStackValues;
        auto const values = maxValues - runtime._chargedStackValues;
        state.nativeStackFloor = nativeStackFloorOf(stack, _grant, binding.stack._known->lowest);
        state.callDepthLeft = runtime._limits.maxCallDepth;
        state.stepsLeft = maxSteps;
        state.stackValuesLeft = values;
        binding.record.lent = runtime::Lease { .steps = maxSteps, .stackValues = values };
        context._invocationDepth = 1;
        native.entries = 1;
        binding.invocations = 1;
        auto const foreignDepth = native.foreignCallDepth;
        auto const foreignValues = native.foreignStackValues;
        auto const outer = std::exchange(context._growthRecord, runtime::GrowthRecord {});
        runtime._frameAdmission.budget = runtime::BudgetState::Lent;
        auto result = uint32_t {};
        {
            auto const registration = runtime::ExceptionRootsRegistration { runtime, *_roots };
            result = _entry(&state, _context, _code, argument);
        }
        state.exitFramePointer = 0;
        state.exitReturnAddress = 0;
        binding.invocations = 0;
        native.entries = 0;
        context._invocationDepth = 0;
        Require(runtime._context == &context);
        if (state.pending.kind != compiler::PendingKind::None
            || native.foreignCallDepth != foreignDepth || native.foreignStackValues != foreignValues) [[unlikely]]
            return trapped(store, values, native.foreignStackValues - foreignValues, outer, result);
        Require(state.callDepthLeft == runtime._limits.maxCallDepth && state.stepsLeft <= maxSteps
                && state.stackValuesLeft <= maxValues);
        runtime._steps = maxSteps - state.stepsLeft;
        runtime._chargedStackValues = maxValues - state.stackValuesLeft;
        runtime._frameAdmission.budget = runtime::BudgetState::Settled;
        context._growthRecord = outer;
        return result;
    }

    /// How many calls took the checked path: what the tests and the benchmark check the lane by.
    [[nodiscard]] uint64_t slowCalls() const noexcept { return _slowCalls; }

  private:
    /// Whether every condition of the fast lane holds (the design's table).
    [[nodiscard, gnu::always_inline]] bool admits(std::uintptr_t stack) const noexcept
    {
        auto const& runtime = *_runtime;
        auto const& binding = *_binding;
        auto const& context = runtime._threadContext;
        auto const& known = binding.stack._known;
        auto const key = std::bit_cast<std::uintptr_t>(::pthread_getspecific(_slot));
        if (std::bit_cast<uint16_t>(runtime._frameAdmission) != 0 || runtime._pollObserver != nullptr
            || runtime._context != &context || context._invocationDepth != 0
            || context._heldDepth.has_value() || context._nestingLimit == 0 || runtime.isStepBudgetHeld()
            || binding.invocations != 0 || storeOutgrewHostScratch(binding.record))
            return false;
        if (key == 0 || binding.synchronizedThread != key || !known || known->thread != key
            || stack <= known->lowest || stack > known->highest || !known->settled
            || stack < _grant || stack - _grant < *known->settled)
            return false;
        auto const floor = nativeStackFloorOf(stack, _grant, known->lowest);
        auto const least = _deterministic ? known->lowest + StubReserve + _grant : floor + EntryOverheadBytes;
        if (stack < least)
            return false;
#if defined(__aarch64__)
        auto control = uint64_t {};
        asm volatile("mrs %0, fpcr" : "=r"(control));
#else
        auto const control = uint64_t { runtime::readFloatControl() };
#endif
        return (control & _controlMask) == _controlDefaults;
    }

    [[nodiscard, gnu::noinline]] std::expected<uint32_t, api::CallError> slow(api::Store& store,
                                                                             uint32_t argument,
                                                                             std::uintptr_t stack) noexcept;
    [[nodiscard, gnu::noinline]] std::expected<uint32_t, api::CallError> trapped(
        api::Store& store,
        uint64_t values,
        int64_t foreignValues,
        runtime::GrowthRecord const& outer,
        uint32_t result) noexcept;

    uint64_t _serial;
    runtime::Store* _runtime = nullptr;
    CompiledExecutor::StoreBinding* _binding = nullptr;
    compiler::InstanceContext const* _context = nullptr;
    void const* _code = nullptr;
    Entry _entry = nullptr;
    uint64_t _grant = 0;
    uint64_t _controlMask = 0;
    uint64_t _controlDefaults = 0;
    pthread_key_t _slot {};
    bool _deterministic = false;
    std::optional<CompiledRoots> _roots;
    api::Function _function;
    CompiledModuleCode const* _module = nullptr;
    uint64_t _slowCalls = 0;
};

} // namespace isoline::execution
