// SPDX-License-Identifier: Apache-2.0
#pragma once

// SPIKE (#385), never merged: a typed call of one (i32) -> i32 guest function, through a generated entry.

#include <algorithm>
#include <bit>
#include <cstdint>
#include <expected>
#include <memory>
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

/// What a timing-only call leaves out, to find where the time goes. Never Nothing but in the benchmark.
enum class LeftOut : uint8_t
{
    Nothing,      ///< The call as designed.
    FloatControl, ///< The floating-point control register's read.
    ThreadKey,    ///< The thread key's read.
    Both,         ///< Both reads.
    Admission,    ///< Every condition.
    WholeWord,    ///< Nothing, but the admission word is written a byte at a time, as at first.
};

class TypedCallPrototype
{
  public:
    using Entry = uint32_t (*)(compiler::ExecutionState*,
                               compiler::InstanceContext const*,
                               void const*,
                               uint32_t) noexcept;

    TypedCallPrototype(api::Store& store, api::Function function);

    /// The generated entry alone, on a state left ready: what the C++ around it adds is the rest.
    [[nodiscard, gnu::always_inline]] uint32_t entryAlone(uint32_t argument) noexcept
    {
        return _entry(&_binding->state, _context, _code, argument);
    }

    template <LeftOut Without = LeftOut::Nothing>
    [[nodiscard, gnu::always_inline]] std::expected<uint32_t, api::CallError> call(api::Store& store,
                                                                                  uint32_t argument) noexcept
    {
        // The stack pointer, not the frame's address: what the caller's frame took below that (an alloca) is gone.
        auto stack = std::uintptr_t {};
#if defined(__aarch64__)
        asm volatile("mov %0, sp" : "=r"(stack));
#else
        asm volatile("movq %%rsp, %0" : "=r"(stack));
#endif
        if (store.id().serial() != _serial || !admits<Without>(stack)) [[unlikely]]
            return slow(store, argument, stack);
        auto& runtime = *_runtime;
        auto& binding = *_binding;
        auto& state = binding.state;
        auto& context = runtime._threadContext;
        auto& native = context._native;
        auto const maxSteps = runtime._limits.maxSteps;
        auto const maxValues = runtime._limits.maxStackValues;
        // Nothing is in progress, so every stack value and the whole depth are left, as the last call left them in
        // the state (checked below and by prepare()).
        auto const values = maxValues;
        state.nativeStackFloor = nativeStackFloorOf(stack, _grant, _lowest);
        state.stepsLeft = maxSteps;
        binding.record.lent = runtime::Lease { .steps = maxSteps, .stackValues = values };
        context._invocationDepth = 1;
        native.entries = 1;
        binding.invocations = 1;
        // Deltas alone count, from here on: nothing waits on this stack, its entries being 0.
        native.foreignCallDepth = 0;
        native.foreignStackValues = 0;
        // The whole word: the next call reads it whole, which a store of one of its bytes cannot forward to.
        if constexpr (Without == LeftOut::WholeWord)
            runtime._frameAdmission.budget = runtime::BudgetState::Lent;
        else
            storeAdmission(runtime, runtime::BudgetState::Lent);
        auto result = uint32_t {};
        // The only registration there is (admits()): one store in, one out.
        runtime._exceptionRoots = _registration;
        result = _entry(&state, _context, _code, argument);
        Require(runtime._exceptionRoots == _registration);
        runtime._exceptionRoots = nullptr;
        state.exitFramePointer = 0;
        state.exitReturnAddress = 0;
        binding.invocations = 0;
        native.entries = 0;
        context._invocationDepth = 0;
        Require(runtime._context == &context);
        // Another stack's gains show in the depth, as it has frames in progress: the cold path nets them.
        if (state.pending.kind != compiler::PendingKind::None
            || state.callDepthLeft != runtime._limits.maxCallDepth) [[unlikely]]
            return trapped(store, values, native.foreignStackValues, result);
        Require(state.stepsLeft <= maxSteps && state.stackValuesLeft == maxValues);
        runtime._steps = maxSteps - state.stepsLeft;
        if constexpr (Without == LeftOut::WholeWord)
            runtime._frameAdmission.budget = runtime::BudgetState::Settled;
        else
            storeAdmission(runtime, runtime::BudgetState::Settled);
        // No scope is open outside the call, so its record is the empty one.
        context._growthRecord = runtime::GrowthRecord {};
        return result;
    }

    /// How many calls took the checked path: what the tests and the benchmark check the lane by.
    [[nodiscard]] uint64_t slowCalls() const noexcept { return _slowCalls; }

  private:
    static void storeAdmission(runtime::Store& store, runtime::BudgetState budget) noexcept
    {
        auto const word = std::bit_cast<uint16_t>(
            runtime::FrameAdmission { .budget = budget, .observation = runtime::PollObservation::Idle });
        __atomic_store_n(reinterpret_cast<uint16_t*>(&store._frameAdmission), word, __ATOMIC_RELAXED);
    }

    /// Whether every condition of the fast lane holds (the design's table). What cannot change is checked when the
    /// handle is made: that the store has no observer, and admits an invocation. What holds for a thread for good,
    /// once its stack is settled, is prepared by its first call: the window of addresses a call may come from. And
    /// that this thread has synchronized with, and the scratch covers, all the store holds is one count compared.
    template <LeftOut Without>
    [[nodiscard, gnu::always_inline]] bool admits(std::uintptr_t stack) const noexcept
    {
        if constexpr (Without == LeftOut::Admission)
            return true;
        auto const& runtime = *_runtime;
        auto const& context = runtime._threadContext;
        auto key = _thread;
        if constexpr (Without != LeftOut::ThreadKey && Without != LeftOut::Both)
            key = std::bit_cast<std::uintptr_t>(::pthread_getspecific(_slot));
        if (key != _thread || stack - _window > _windowBytes || runtime._callableGeneration != _generation)
            return false;
        if (std::bit_cast<uint16_t>(runtime._frameAdmission) != 0 || runtime._context != &context
            || context._invocationDepth != 0 || context._heldDepth.has_value() || runtime.isStepBudgetHeld()
            || _binding->invocations != 0 || runtime._exceptionRoots != nullptr)
            return false;
        if constexpr (Without == LeftOut::FloatControl || Without == LeftOut::Both)
            return true;
#if defined(__aarch64__)
        auto control = uint64_t {};
        asm volatile("mrs %0, fpcr" : "=r"(control));
#else
        auto word = uint32_t {};
        asm volatile("stmxcsr %0" : "=m"(word));
        auto const control = uint64_t { word };
#endif
        return (control & _controlMask) == _controlDefaults;
    }

    /// Prepares the window for the calling thread, whose frames reach up to @p stack: none where its stack is not
    /// settled (the window stays shut).
    void prepare(std::uintptr_t stack) noexcept;

    [[nodiscard, gnu::noinline]] std::expected<uint32_t, api::CallError> slow(api::Store& store,
                                                                             uint32_t argument,
                                                                             std::uintptr_t stack) noexcept;
    [[nodiscard, gnu::noinline]] std::expected<uint32_t, api::CallError> trapped(
        api::Store& store,
        uint64_t values,
        int64_t foreignValues,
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
    uint64_t _thread = 0;             ///< The thread the window is for (threadKey()); 0 for none, which none has.
    std::uintptr_t _window = 0;       ///< The lowest frame address a call may come from.
    std::uintptr_t _windowBytes = 0;  ///< How far up from it the window reaches.
    std::uintptr_t _lowest = 0;       ///< The thread's lowest usable address.
    uint64_t _generation = 0;         ///< The store's callable generation at the last checked call.
    std::unique_ptr<CompiledRoots> _roots;
    /// The one registration of _roots, kept off the store's list between calls. Neither moves with the handle.
    std::unique_ptr<runtime::ExceptionRootsRegistration, void (*)(runtime::ExceptionRootsRegistration*)> _node {
        nullptr, [](runtime::ExceptionRootsRegistration*) {} };
    runtime::ExceptionRootsRegistration* _registration = nullptr;
    api::Function _function;
    CompiledModuleCode const* _module = nullptr;
    uint64_t _slowCalls = 0;
};

} // namespace isoline::execution
