// SPDX-License-Identifier: Apache-2.0
#include <isoline/debug/Debugger.hpp>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::debug
{

namespace
{
    /// Whether a live store has a debugger.
    enum class Attachment : uint8_t
    {
        Free,     ///< None has.
        Attached, ///< One has.
    };
} // namespace

/// What the engine of a debugger's store tells it. It asks for no stop.
class Debugger::Hook final: public runtime::IDebugHook
{
  public:
    /// Takes the debugger for a store.
    /// @return What it was before: Free where it is the store's now.
    [[nodiscard]] Attachment attach() noexcept
    {
        return _attachment.exchange(Attachment::Attached, std::memory_order_acquire);
    }

    /// Whether a live store has the debugger.
    /// @return Attached while one has.
    [[nodiscard]] Attachment attachment() const noexcept
    {
        return _attachment.load(std::memory_order_acquire);
    }

    /// Frees the debugger, whose store's instances are gone.
    void detach() noexcept
    {
        _modules.clear();
        _attachment.store(Attachment::Free, std::memory_order_release);
    }

    [[nodiscard]] runtime::InstanceDebugState const* stateOf(runtime::ModuleInstance const& instance) override
    {
        auto const [entry, isNew] = _modules.try_emplace(instance.code);
        auto& module = entry->second;
        if (isNew)
        {
            module.breakpoints.resize(instance.code->debugStops().size());
            module.state = { .attention = &_attention, .breakpoints = module.breakpoints.data() };
        }
        return &module.state;
    }

    void entered(runtime::IDebuggedInvocation& /*invocation*/) noexcept override {}

    void left(runtime::IDebuggedInvocation& /*invocation*/) noexcept override {}

    [[nodiscard]] runtime::DebugVerdict onStop(runtime::IDebuggedInvocation& /*invocation*/,
                                               uint32_t /*depth*/) noexcept override
    {
        return runtime::DebugVerdict::Continue;
    }

  private:
    /// One module's breakpoints, which every instance of it in the store shares.
    struct ModuleBreakpoints
    {
        std::vector<uint64_t> breakpoints;    ///< One bit per instruction ordinal; none is set.
        runtime::InstanceDebugState state {}; ///< What its instances read: into breakpoints.
    };

    std::atomic<Attachment> _attachment { Attachment::Free };
    std::atomic<uint32_t> _attention { 0 }; ///< What every instance's stops read: none is asked for.
    /// By the module's code, which each entry keeps alive. A map, whose entries stay where they are.
    std::map<std::shared_ptr<runtime::ModuleCode const>, ModuleBreakpoints> _modules;
};

Debugger::Debugger(IDebugHandler& /*handler*/, DebuggerOptions const& /*options*/):
    _hook { std::make_unique<Hook>() }
{
}

Debugger::~Debugger()
{
    // The store's engine would tell a hook that is gone, and read its breakpoints.
    ISOLINE_PRECONDITION(_hook->attachment() == Attachment::Free);
}

runtime::IDebugHook* Debugger::attach() noexcept
{
    return _hook->attach() == Attachment::Free ? _hook.get() : nullptr;
}

void Debugger::detach() noexcept
{
    _hook->detach();
}

} // namespace isoline::debug
