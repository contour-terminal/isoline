// SPDX-License-Identifier: Apache-2.0
#pragma once
// Where fiber stacks come from (P12 D4): the system, through the injected virtual memory and shadow-stack
// allocator, and a pool in front of it that keeps a few exited fibers' stacks for reuse.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <vector>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace isoline::fiber
{

/// Allocates and releases fiber stacks.
class IFiberStackAllocator
{
  public:
    virtual ~IFiberStackAllocator() = default;

    /// A stack of at least @p config's usable size.
    /// @param config What it is asked for.
    /// @return The stack; or why it could not be made.
    [[nodiscard]] virtual std::expected<FiberStack, FiberError> allocate(FiberStackConfig config) = 0;

    /// Takes a stack back: it is released, or kept for reuse.
    /// @param stack The stack, which no fiber runs on.
    virtual void release(FiberStack stack) noexcept = 0;
};

/// Fresh stacks from the system, placed as configured. An Isoline-placed stack is a reservation of
/// FiberGuardBytes plus the usable size, rounded up to the allocation granularity; the usable part made
/// ReadWrite (the OS commits its pages as they are touched); and a shadow stack as large as the usable stack
/// where the process runs on one (D5: as the kernel sizes a thread's, so that it holds every return address
/// and a signal frame). A system-placed stack is only the size asked for: the backend's OS call reserves it,
/// rounded up to the allocation granularity, with its own guard page and shadow stack (WindowsFiber's
/// CreateFiberEx, D5).
class SystemFiberStackAllocator final: public IFiberStackAllocator
{
  public:
    /// @param memory The address space stacks are reserved in; must outlive this and every stack it makes.
    /// @param shadowStacks Where shadow stacks come from; must outlive this and every stack it makes.
    /// @param placement Who places the stacks: the backend's (FiberBackendRow::stackPlacement).
    SystemFiberStackAllocator(platform::IVirtualMemory& memory,
                              IShadowStackAllocator& shadowStacks,
                              StackPlacement placement) noexcept:
        _memory { &memory }, _shadowStacks { &shadowStacks }, _placement { placement }
    {
    }

    /// @copydoc IFiberStackAllocator::allocate
    /// A refused reservation is OutOfAddressSpace, a refused commit CommitRefused, a refused shadow stack
    /// ShadowStackUnavailable; a refusal after the reservation releases it. A system-placed stack is never
    /// refused.
    [[nodiscard]] std::expected<FiberStack, FiberError> allocate(FiberStackConfig config) override;

    /// @copydoc IFiberStackAllocator::release
    void release(FiberStack stack) noexcept override;

  private:
    /// An Isoline-placed stack of @p usableBytes.
    [[nodiscard]] std::expected<FiberStack, FiberError> reserve(uint64_t usableBytes);

    platform::IVirtualMemory* _memory;    ///< The address space.
    IShadowStackAllocator* _shadowStacks; ///< Where shadow stacks come from.
    StackPlacement _placement;            ///< Who places the stacks.
};

/// How many stacks a PooledFiberStackAllocator keeps.
struct FiberPoolConfig
{
    uint32_t capacity = 16;     ///< At most this many stacks are pooled; a release past it goes upstream.
    uint32_t residentLimit = 4; ///< The pooled stacks beyond this many are decommitted when pooled.
};

/// A pool in front of another allocator: a released stack is kept, up to the capacity, and a later allocation
/// of exactly its size takes the most recently released one back. Stacks pooled beyond the resident limit are
/// decommitted (D4: a stack's committed pages are its high-water mark). A reused stack gets a fresh shadow
/// stack, since its last fiber consumed the old one's token (D5). Pooled stacks are never zeroed: no guest
/// sees them.
class PooledFiberStackAllocator final: public IFiberStackAllocator
{
  public:
    /// @param upstream Where stacks come from and go back to; must outlive this.
    /// @param config How many stacks it keeps.
    PooledFiberStackAllocator(IFiberStackAllocator& upstream, FiberPoolConfig config) noexcept:
        _upstream { &upstream }, _config { config }
    {
    }

    PooledFiberStackAllocator(PooledFiberStackAllocator const&) = delete;
    PooledFiberStackAllocator(PooledFiberStackAllocator&&) = delete;
    PooledFiberStackAllocator& operator=(PooledFiberStackAllocator const&) = delete;
    PooledFiberStackAllocator& operator=(PooledFiberStackAllocator&&) = delete;
    /// Hands every pooled stack back upstream.
    ~PooledFiberStackAllocator() override;

    /// @copydoc IFiberStackAllocator::allocate
    /// A pooled stack whose shadow stack cannot be renewed goes back upstream, and the error is returned.
    [[nodiscard]] std::expected<FiberStack, FiberError> allocate(FiberStackConfig config) override;

    /// @copydoc IFiberStackAllocator::release
    void release(FiberStack stack) noexcept override;

    /// How many stacks it keeps now.
    /// @return Their number.
    [[nodiscard]] std::size_t pooled() const noexcept { return _pool.size(); }

  private:
    IFiberStackAllocator* _upstream; ///< Where stacks come from and go back to.
    FiberPoolConfig _config;         ///< How many stacks it keeps.
    std::vector<FiberStack> _pool;   ///< The pooled stacks, the most recently released last.
};

/// A budget in front of another allocator: each stack it takes from upstream charges a fixed amount, before
/// the stack is mapped, until it goes back upstream (D4: a pool in front of it keeps its pooled stacks
/// charged until it releases them to the system). Past the budget an allocation is BudgetSpent, and nothing
/// is mapped.
class BudgetedFiberStackAllocator final: public IFiberStackAllocator
{
  public:
    /// @param upstream Where stacks come from and go back to; must outlive this.
    /// @param budgetBytes The most the stacks it holds out may charge together.
    /// @param chargePerStack What each charges (a component store's fiberHostReserveBytes).
    BudgetedFiberStackAllocator(IFiberStackAllocator& upstream,
                                uint64_t budgetBytes,
                                uint64_t chargePerStack) noexcept:
        _upstream { &upstream }, _budgetBytes { budgetBytes }, _chargePerStack { chargePerStack }
    {
    }

    /// @copydoc IFiberStackAllocator::allocate
    /// BudgetSpent when the charge would pass the budget; an upstream refusal gives the charge back.
    [[nodiscard]] std::expected<FiberStack, FiberError> allocate(FiberStackConfig config) override;

    /// @copydoc IFiberStackAllocator::release
    /// Gives the stack's charge back. Precondition: it handed @p stack out. Checked only as far as the charge
    /// goes: it holds at least one stack's charge, so a foreign stack is caught only while none is held out.
    void release(FiberStack stack) noexcept override;

    /// What the stacks it holds out charge now.
    /// @return The bytes.
    [[nodiscard]] uint64_t charged() const noexcept { return _charged; }

  private:
    IFiberStackAllocator* _upstream; ///< Where stacks come from and go back to.
    uint64_t _budgetBytes;           ///< The most they may charge.
    uint64_t _chargePerStack;        ///< What each charges.
    uint64_t _charged = 0;           ///< What they charge now.
};

} // namespace isoline::fiber
