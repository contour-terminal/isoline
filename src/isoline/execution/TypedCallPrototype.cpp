// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/TypedCallPrototype.hpp>

#include <array>
#include <span>
#include <variant>

namespace isoline::execution
{

TypedCallPrototype::TypedCallPrototype(api::Store& store, api::Function function):
    _serial { store.id().serial() }, _slot { threadKeySlotForPrototype() }, _function { std::move(function) }
{
    _runtime = &api::testing::RuntimeAccess::runtimeOf(store);
    auto& executor = static_cast<CompiledExecutor&>(api::testing::RuntimeAccess::executorOf(store));
    _binding = &executor.bindingOf(*_runtime);
    auto const& callee = _runtime->function(_function.address());
    Require(!callee.isHost());
    auto const& instance = *_binding->instances[callee.moduleInstance];
    _module = instance.code.get();
    _context = &instance.context;
    _code = _module->function(callee.codeIndex);
    _entry = std::bit_cast<Entry>(_module->at(_module->compiled().frames.back().functionOffset));
    _grant = executor.config().nativeStackBytes;
    _deterministic = executor.config().mode == runtime::ExecutionMode::Deterministic;
    auto const& layout = runtime::hostFloatControlLayout();
    _controlMask = layout.cleared | layout.set;
    _controlDefaults = layout.set;
    // The roots of an invocation at depth 1 on the thread's stack: the only ones the lane opens.
    auto& native = _runtime->_threadContext._native;
    auto const entries = std::exchange(native.entries, 1);
    _roots = std::make_unique<CompiledRoots>(_binding->codeIndex, _binding->state, native);
    auto* const outer = _runtime->_exceptionRoots;
    _registration = new runtime::ExceptionRootsRegistration { *_runtime, *_roots }; // SPIKE: never freed
    _runtime->_exceptionRoots = outer;
    if (outer != nullptr)
        outer->_previous = nullptr;
    _registration->_next = nullptr;
    native.entries = entries;
}

std::expected<uint32_t, api::CallError> TypedCallPrototype::slow(api::Store& store,
                                                                 uint32_t argument,
                                                                 std::uintptr_t stack) noexcept
{
    ++_slowCalls;
    auto const arguments = std::array { api::Value { api::I32 { argument } } };
    auto results = std::array { api::Value { api::I32 {} } };
    auto const called = store.call(_function, arguments, results);
    if (store.id().serial() == _serial && _binding->invocations == 0)
    {
        // Readies the lane for this thread: its stack known from the caller's frame on, its instructions coherent.
        prepare(stack);
    }
    if (!called)
        return std::unexpected { called.error() };
    return std::get<api::I32>(results[0]).bits;
}

void TypedCallPrototype::prepare(std::uintptr_t stack) noexcept
{
    _thread = 0;
    if (_runtime->_pollObserver != nullptr || _runtime->_threadContext._nestingLimit == 0)
        return;
    std::ignore = _binding->stack.lowestUsableAddress(stack, _grant);
    auto const& known = _binding->stack._known;
    if (!known || !known->settled)
        return;
    // The generation before the synchronization: code added in between leaves the count behind.
    _generation = _runtime->_callableGeneration;
    if (storeOutgrewHostScratch(_binding->record))
        return;
    // What a call relies on the state holding: every stack value and the whole depth, nothing being in progress.
    if (_binding->state.stackValuesLeft != _runtime->_limits.maxStackValues
        || _binding->state.callDepthLeft != _runtime->_limits.maxCallDepth || _runtime->_chargedStackValues != 0)
    {
        if (_runtime->_chargedStackValues != 0)
            return;
        _binding->state.stackValuesLeft = _runtime->_limits.maxStackValues;
        _binding->state.callDepthLeft = _runtime->_limits.maxCallDepth;
    }
    _module->synchronizeThisThread();
    _lowest = known->lowest;
    // From the window's low end up, the grant's end is settled, and the entry's overhead fits above the floor, or
    // the whole grant where the mode is Deterministic.
    auto const overhead = _deterministic ? _grant : StubReserve + EntryOverheadBytes;
    _window = std::max(static_cast<std::uintptr_t>(*known->settled + _grant),
                       static_cast<std::uintptr_t>(_lowest + StubReserve + overhead));
    if (known->highest < _window)
        return;
    _windowBytes = known->highest - _window;
    _thread = known->thread;
}

std::expected<uint32_t, api::CallError> TypedCallPrototype::trapped(api::Store& /*store*/,
                                                                    uint64_t values,
                                                                    int64_t foreignValues,
                                                                    uint32_t result) noexcept
{
    auto& runtime = *_runtime;
    auto& state = _binding->state;
    auto& context = runtime._threadContext;
    auto const maxValues = runtime._limits.maxStackValues;
    auto const pending = std::exchange(state.pending, compiler::PendingAbrupt {});
    if (pending.kind != compiler::PendingKind::None)
        state.stackValuesLeft = static_cast<uint64_t>(static_cast<int64_t>(values) - foreignValues);
    runtime._steps = runtime._limits.maxSteps - state.stepsLeft;
    runtime._chargedStackValues = maxValues - state.stackValuesLeft;
    runtime._frameAdmission.budget = runtime::BudgetState::Settled;
    state.callDepthLeft = runtime._limits.maxCallDepth;
    Require(state.stackValuesLeft == maxValues); // SPIKE: no fiber gains any in the cases here
    auto const grown = std::exchange(context._growthRecord, runtime::GrowthRecord {});
    if (pending.kind == compiler::PendingKind::None)
        return result;
    if (pending.kind == compiler::PendingKind::Trap)
    {
        auto const subject = pending.subject == compiler::SubjectPresence::Present
                                 ? std::optional { static_cast<int64_t>(pending.subjectBits) }
                                 : std::nullopt;
        return std::unexpected { api::CallError { .detail = runtime::Trap { pending.code, subject },
                                                  .refusedGrowth = grown } };
    }
    auto const abrupt = *std::exchange(_binding->record.abrupt, std::nullopt);
    Require(std::holds_alternative<runtime::Trap>(abrupt)); // SPIKE: a host failure or an exception is not mapped
    return std::unexpected { api::CallError { .detail = std::get<runtime::Trap>(abrupt),
                                              .refusedGrowth = grown } };
}

} // namespace isoline::execution
