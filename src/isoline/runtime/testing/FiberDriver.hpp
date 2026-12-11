// SPDX-License-Identifier: Apache-2.0
#pragma once
// Drives one guest body on a fiber of its own against a core store: the body's calls run on the fiber's
// ExecutionContext, the way P12's scheduler runs a task's (D6). Test support, linked into no shipped binary.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::runtime::testing
{

/// One fiber, its stack and its context in a store. start() runs a body on it up to its first suspend();
/// resume() continues it; suspend(), called on the fiber, hands control back to whoever resumed it.
class FiberDriver
{
  public:
    /// The usable stack a driver's fiber runs on, unless one is given.
    static constexpr auto DefaultStackBytes = uint64_t { 4 } * 1024 * 1024;

    /// How many resumes the destructor gives a suspended fiber to end.
    static constexpr auto MaxResumesAtTheEnd = 16;

    /// A driver of a fiber of @p stackBytes against @p store.
    /// @param store The store the body calls into; must outlive the driver.
    /// @param stacks Where the stack comes from; must outlive the driver.
    /// @param stackBytes The fiber's usable stack.
    FiberDriver(Store& store,
                fiber::testing::SystemFiberStacks& stacks,
                uint64_t stackBytes = DefaultStackBytes):
        _store { &store },
        _stack { stacks.stack(stackBytes) },
        _context { ExecutionContext::ofFiberStack(store, *_stack, std::nullopt) }
    {
    }

    FiberDriver(FiberDriver const&) = delete;
    FiberDriver(FiberDriver&&) = delete;
    FiberDriver& operator=(FiberDriver const&) = delete;
    FiberDriver& operator=(FiberDriver&&) = delete;

    /// Runs a suspended fiber to its end, so that it is never freed with live frames: a body suspends a few
    /// times at most.
    ~FiberDriver()
    {
        for ([[maybe_unused]] auto const attempt: std::views::iota(0, MaxResumesAtTheEnd))
            if (state() == fiber::FiberState::Suspended && _fiber != nullptr)
                std::ignore = resume();
    }

    /// Creates the fiber with @p body and runs it up to its first suspend() or its end.
    /// @param body What runs on the fiber.
    /// @return Whether it suspended or finished.
    fiber::FiberState start(std::function<void()> body)
    {
        REQUIRE(_fiber == nullptr);
        auto created =
            fiber::Fiber::create(std::move(*_stack), [body = std::move(body)](fiber::Fiber&) { body(); });
        REQUIRE(created.has_value());
        _stack.reset();
        _fiber = std::move(*created);
        return resume();
    }

    /// Continues the fiber on its own context (ExecutionContextSwitch) until it suspends or ends.
    /// @return Whether it suspended again or finished.
    fiber::FiberState resume()
    {
        REQUIRE(_fiber != nullptr);
        auto const on = ExecutionContextSwitch { *_store, _context };
        return _fiber->resume(fiber::ResumeSignal::Continue);
    }

    /// Suspends the fiber, called on it.
    void suspend() { std::ignore = _fiber->suspend(); }

    /// Whether the store runs on this driver's fiber now: what a host function asks to know where it runs.
    /// @return Whether the store's current context is the fiber's.
    [[nodiscard]] bool runsTheStore() const noexcept { return &_store->executionContext() == &_context; }

    /// The fiber's context.
    /// @return It.
    [[nodiscard]] ExecutionContext& context() noexcept { return _context; }

    /// Where the fiber stands.
    /// @return Its state; Finished once its body returned.
    [[nodiscard]] fiber::FiberState state() const noexcept
    {
        return _fiber == nullptr ? fiber::FiberState::Suspended : _fiber->state();
    }

  private:
    Store* _store;
    std::optional<fiber::FiberStack> _stack; ///< The stack until start() hands it to the fiber.
    ExecutionContext _context;
    std::unique_ptr<fiber::Fiber> _fiber;
};

} // namespace isoline::runtime::testing
