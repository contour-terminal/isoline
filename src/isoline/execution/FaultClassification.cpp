// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/FaultClassification.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <type_traits>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::execution
{

namespace
{
    using compiler::ExecutionState;
    using compiler::InstanceContext;

    // What applyTrap() writes from a signal handler: plain stores of trivially copyable fields, never an
    // assignment that runs code.
    static_assert(std::is_trivially_copyable_v<compiler::PendingAbrupt>
                  && std::is_trivially_copyable_v<decltype(ExecutionState::stepsLeft)>);

    /// The pointer the context's general register @p number holds.
    template <typename T>
    [[nodiscard]] T* pointerIn(platform::IFaultContext const& context, uint8_t number) noexcept
    {
        return reinterpret_cast<T*>(context.generalRegister(number));
    }

    /// a + b, or the largest value where it overflows.
    [[nodiscard]] constexpr uint64_t saturatingSum(uint64_t a, uint64_t b) noexcept
    {
        return a > std::numeric_limits<uint64_t>::max() - b ? std::numeric_limits<uint64_t>::max() : a + b;
    }

    /// Whether @p address lies in what memory @p view's code may fault on under @p layout: past its
    /// accessible bytes, up to max(reservation, bytes) + guard. A fault anywhere else is no out-of-bounds
    /// access the site may make. A fault inside the accessible bytes is not the guest's either (a truncated
    /// file behind a provided memory, a host's own write tracking by page protection), so it chains. The
    /// slack of MaximumAccessBytes − 1 below the end admits an access that straddles it, whose fault address
    /// may be its first byte (arm64 reports a straddling access imprecisely).
    [[nodiscard]] bool isWithinReach(std::uintptr_t address,
                                     runtime::MemoryView const& view,
                                     runtime::MemoryLayout const& layout) noexcept
    {
        // view.bytes is a plain read of a field a grow writes. Exact because guard mode admits no shared
        // memory that another thread grows: the faulting thread is the only one that grows this memory, and
        // it is not growing it while it faults. Shared growable memories (the threads proposal) must revisit
        // this.
        auto const base = reinterpret_cast<std::uintptr_t>(view.base);
        if (view.base == nullptr || address < base)
            return false;
        auto const reach = saturatingSum(std::max(layout.reservationBytes, view.bytes), layout.guardBytes);
        auto const offset = uint64_t { address - base };
        auto const firstFaultable = view.bytes > runtime::MaximumAccessBytes - 1U
                                        ? view.bytes - (runtime::MaximumAccessBytes - 1U)
                                        : uint64_t { 0 };
        return offset >= firstFaultable && offset < reach;
    }

    /// The site of @p region at @p pc, if one starts there.
    [[nodiscard]] compiler::FaultSite const* siteAt(CodeRegion const& region, std::uintptr_t pc) noexcept
    {
        auto const offset = pc - region.begin;
        if (offset > std::numeric_limits<uint32_t>::max())
            return nullptr;
        auto const site = std::ranges::lower_bound(
            region.sites, static_cast<uint32_t>(offset), {}, &compiler::FaultSite::codeOffset);
        return site != region.sites.end() && site->codeOffset == offset ? &*site : nullptr;
    }

    /// The 64-bit slot at @p displacement from the faulting frame's frame pointer: a plain read, wherever the
    /// displacement puts it.
    [[nodiscard]] uint64_t frameSlotOf(platform::IFaultContext const& context,
                                       compiler::machine::RegisterRoles roles,
                                       int32_t displacement) noexcept
    {
        auto const slot = context.generalRegister(roles.framePointer)
                          + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(displacement));
        auto value = uint64_t { 0 };
        std::memcpy(&value, reinterpret_cast<void const*>(slot), sizeof(value));
        return value;
    }

    /// The step countdown at @p site, read from where it records it.
    [[nodiscard]] uint64_t countdownAt(compiler::FaultSite const& site,
                                       platform::IFaultContext const& context,
                                       ExecutionState const& state,
                                       compiler::machine::RegisterRoles roles) noexcept
    {
        auto const& location = site.stepCountdown;
        switch (location.kind)
        {
            case compiler::machine::FaultSiteLocationKind::ExecutionState: return state.stepsLeft;
            case compiler::machine::FaultSiteLocationKind::Register:
                return context.generalRegister(location.registerNumber);
            case compiler::machine::FaultSiteLocationKind::FrameSlot:
                return frameSlotOf(context, roles, location.frameDisplacement);
        }
        return state.stepsLeft; // uncovered(location-without-case)
    }
} // namespace

FaultDecision classifyFault(platform::IFaultContext const& context,
                            CodeRegistry const& registry,
                            compiler::machine::RegisterRoles roles) noexcept
{
    // A signal another thread or process sent carries no fault address worth reading.
    if (context.origin() != platform::FaultOrigin::Kernel || context.kind() == platform::FaultKind::Other)
        return ChainFault {};
    auto const pc = context.programCounter();
    auto const region = registry.find(pc);
    if (!region)
        return ChainFault {};
    auto const* const site = siteAt(*region, pc);
    if (site == nullptr)
        return ChainFault {};
    auto const* const instance = pointerIn<InstanceContext const>(context, roles.instanceContext);
    auto const* const state = pointerIn<ExecutionState const>(context, roles.executionState);
    if (instance == nullptr || state == nullptr || instance->memories == nullptr || state->faultResume == 0)
        return ChainFault {};
    // Unchecked: InstanceContext holds no memory count to check it against. The site's memory index is the
    // compiler's, for the module whose code holds the site, and the pinned instance register names an
    // instance of that module whenever its code runs, so the index is within its memories. An instance
    // register that is not that module's would be a compiler or trampoline bug this read does not catch.
    auto const* const view = instance->memories[site->memory];
    if (view == nullptr || !isWithinReach(context.faultAddress(), *view, region->layout))
        return ChainFault {};
    return TrapAtFault { .resume = state->faultResume,
                         .trap = site->trap,
                         .stepsLeft = countdownAt(*site, context, *state, roles) };
}

void applyTrap(platform::IFaultContext& context,
               TrapAtFault const& trap,
               compiler::machine::RegisterRoles roles) noexcept
{
    auto* const state = pointerIn<ExecutionState>(context, roles.executionState);
    state->stepsLeft = trap.stepsLeft;
    // What a trap site writes (kind, code, no subject), field by field.
    state->pending.kind = compiler::PendingKind::Trap;
    state->pending.code = trap.trap;
    state->pending.subject = compiler::SubjectPresence::Absent;
    // A return the shadow stack holds, not a jump: Windows admits no other continuation under enforced CET.
    context.redirect(trap.resume);
}

} // namespace isoline::execution
