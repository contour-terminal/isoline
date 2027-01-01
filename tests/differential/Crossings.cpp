// SPDX-License-Identifier: Apache-2.0
#include "Crossings.hpp"

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "DifferentialRunner.hpp"
#include "Observation.hpp"
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::differential
{

namespace
{
    /// The instructions that enter another function.
    constexpr auto CallOpcodes = std::to_array<binary::Opcode>({
        binary::Opcode::Call,
        binary::Opcode::CallIndirect,
        binary::Opcode::CallRef,
        binary::Opcode::ReturnCall,
        binary::Opcode::ReturnCallIndirect,
        binary::Opcode::ReturnCallRef,
    });

    /// Watches one store's guest and counts its crossings: a function that starts right after a call
    /// instruction of another instance.
    class CrossingCounter final: public reference::IInstructionObserver
    {
      public:
        CrossingCounter(std::vector<LoadedModule> modules, std::shared_ptr<Crossings> crossings):
            _modules { std::move(modules) }, _crossings { std::move(crossings) }
        {
        }

        void before(runtime::IDebuggedInvocation& invocation, uint32_t /*depth*/) override
        {
            if (_running.empty() || _running.back().invocation != &invocation)
                _running.push_back(Running { .invocation = &invocation, .last = std::nullopt });
            auto& running = _running.back();
            auto const now = invocation.position(0);
            auto const last = std::exchange(running.last, now);
            if (!last || now.instruction != 0 || now.instance == last->instance)
                return;
            auto const opcode = opcodeAt(*last);
            if (!std::ranges::contains(CallOpcodes, opcode))
                return;
            ++_crossings->calls[opcode];
            if (!waitsBelow(now.instance))
                return;
            ++_crossings->back;
            if (_running.size() > 1)
                ++_crossings->backWithinReentry;
        }

        void ended(runtime::IDebuggedInvocation const& invocation) noexcept override
        {
            if (!_running.empty() && _running.back().invocation == &invocation)
                _running.pop_back();
        }

      private:
        /// An invocation in progress, and the instruction it executed last.
        struct Running
        {
            runtime::IDebuggedInvocation* invocation = nullptr; ///< It.
            std::optional<runtime::DebugPosition> last;         ///< None before its first.
        };

        [[nodiscard]] binary::Opcode opcodeAt(runtime::DebugPosition const& position) const
        {
            // A run's modules are the only ones instantiated in its store, from address 0 on.
            Require(position.instance < _modules.size());
            auto const& code = _modules[position.instance].module->module().code;
            return code[position.codeIndex].body[position.instruction].opcode;
        }

        /// Whether a frame of @p instance is in progress below the newest one, in any invocation.
        [[nodiscard]] bool waitsBelow(uint32_t instance) const
        {
            auto newest = uint32_t { 1 };
            for (auto const& running: _running | std::views::reverse)
            {
                auto const frames = std::views::iota(std::min(newest, running.invocation->frameCount()),
                                                     running.invocation->frameCount());
                if (std::ranges::any_of(frames, [&](uint32_t frame) {
                        return running.invocation->position(frame).instance == instance;
                    }))
                    return true;
                newest = 0;
            }
            return false;
        }

        std::vector<LoadedModule> _modules;
        std::shared_ptr<Crossings> _crossings;
        std::vector<Running> _running; ///< The invocations in progress, the innermost last.
    };

    /// The reference interpreter with a CrossingCounter of its own.
    class CountingExecutor final: public runtime::ICodeExecutor
    {
      public:
        CountingExecutor(std::vector<LoadedModule> modules, std::shared_ptr<Crossings> crossings):
            _counter { std::move(modules), std::move(crossings) }, _inner { _counter }
        {
        }

        [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override { return _inner.engine(); }

        [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
            runtime::Store& store,
            runtime::FuncAddr function,
            std::span<runtime::Value const> const& args,
            std::span<runtime::Value> const& results) override
        {
            return _inner.invoke(store, function, args, results);
        }

      private:
        CrossingCounter _counter;
        reference::ReferenceInterpreter _inner;
    };
} // namespace

Participant crossingsParticipant(std::span<LoadedModule const> modules, std::shared_ptr<Crossings> crossings)
{
    Require(crossings != nullptr);
    return Participant {
        .name = "reference.crossings",
        .makeExecutor =
            [run = std::vector<LoadedModule>(modules.begin(), modules.end()),
             crossings = std::move(crossings)](runtime::StoreLimits const& /*limits*/) {
                return std::make_unique<CountingExecutor>(run, crossings);
            },
        .lowerModule = referenceParticipant().lowerModule,
    };
}

} // namespace isoline::differential
