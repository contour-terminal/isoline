// SPDX-License-Identifier: Apache-2.0
#pragma once

// The alternate signal stack guard mode prepares a thread with (spec §7, "prepare before lock-down"): mapped
// with an inaccessible guard below it, installed on the thread that maps it, and taken down only there and
// only while it is still the one installed. A thread that already has a large enough one (a sanitizer's, a
// host runtime's) keeps it, and nothing is mapped; a smaller one (Rust's std installs about 8 KiB) is
// replaced for as long as Isoline's lives, then put back exactly. Tokens nest: AlternateSignalStacks hands
// every preparation of a thread the stack the first one installed, which stays until the last of them goes.

#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <vector>

#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace isoline::execution
{

/// Why an alternate signal stack could not be set up.
enum class AlternateSignalStackError : uint8_t
{
    MapRefused,     ///< Its memory could not be reserved or committed.
    InstallRefused, ///< The system refused to install it (sigaltstack).
};

/// One thread's alternate signal stack, which Isoline mapped and installed, in place of none or of one too
/// small for a signal frame, which it puts back exactly when it goes.
class AlternateSignalStack
{
    /// Lets create() construct one through std::make_unique, and nothing else.
    struct ConstructionKey
    {
    };

  public:
    /// The smallest alternate signal stack, in multiples of the system's minimum: a fault's signal frame
    /// with AVX-512 or AMX state takes several KiB, and the handler runs on it. A thread's own stack of at
    /// least this is kept; a smaller one is replaced.
    static constexpr auto MinimumMultiple = uint64_t { 4 };

    /// Maps and installs an alternate signal stack on the calling thread: max(@p bytes, MinimumMultiple ×
    /// stacks->minimumBytes()) rounded up to whole pages, above an inaccessible guard of the platform row's
    /// alternateStackGuardBytes (at least a page). The stack the thread had, if any, is kept to be put back.
    /// Precondition (checked): @p memory's page size and allocation granularity are powers of two.
    /// @param stacks The calling thread's alternate signal stack, which the result co-owns.
    /// @param memory Where its memory comes from, which the result co-owns.
    /// @param bytes The size asked for (EngineConfig::alternateSignalStackBytes).
    /// @return The stack; or MapRefused (its size is no u64 in whole pages, or the memory was refused), or
    ///         InstallRefused, either with nothing left mapped.
    [[nodiscard]] static std::expected<std::unique_ptr<AlternateSignalStack>, AlternateSignalStackError>
    create(std::shared_ptr<platform::IAlternateStack> stacks,
           std::shared_ptr<platform::IVirtualMemory> memory,
           uint64_t bytes);

    /// For create() alone (ConstructionKey is private).
    AlternateSignalStack(ConstructionKey key,
                         std::shared_ptr<platform::IAlternateStack> stacks,
                         std::shared_ptr<platform::IVirtualMemory> memory,
                         platform::Region region,
                         platform::StackArea area,
                         platform::AlternateStackSetting replaced) noexcept;

    AlternateSignalStack(AlternateSignalStack const&) = delete;
    AlternateSignalStack(AlternateSignalStack&&) = delete;
    AlternateSignalStack& operator=(AlternateSignalStack const&) = delete;
    AlternateSignalStack& operator=(AlternateSignalStack&&) = delete;

    /// If the stack is still the thread's installed one (another may have replaced it since), puts back the
    /// one it replaced, or disables it where there was none; then releases its memory. Where the system
    /// refuses either, the memory stays mapped, leaked: the kernel would still deliver signals onto it.
    /// Requires the thread that created it (checked): another thread's sigaltstack is not this one's.
    ~AlternateSignalStack();

    /// Where the stack is: above the guard.
    [[nodiscard]] platform::StackArea area() const noexcept { return _area; }

    /// The thread it belongs to (IAlternateStack::currentThread()).
    [[nodiscard]] std::uintptr_t owner() const noexcept { return _owner; }

    /// The stack it replaced, which it puts back; an empty area where the thread had none.
    [[nodiscard]] platform::AlternateStackSetting replaced() const noexcept { return _replaced; }

  private:
    std::shared_ptr<platform::IAlternateStack> _stacks; ///< The thread's alternate signal stack.
    std::shared_ptr<platform::IVirtualMemory> _memory;  ///< Where its memory comes from.
    platform::Region _region;                           ///< The whole reservation, the guard included.
    platform::StackArea _area;                          ///< The stack, above the guard.
    platform::AlternateStackSetting _replaced;          ///< The thread's stack before; empty for none.
    std::uintptr_t _owner;                              ///< The thread that installed it.
};

/// The alternate signal stacks Isoline installed, one per thread at most, shared by every preparation of
/// that thread: what makes nested ThreadPreparation tokens keep the stack until the last one goes.
class AlternateSignalStacks
{
  public:
    /// The process's: a thread's sigaltstack is the process's state, whichever fault handler or engine
    /// prepared it, so the registry of the stacks Isoline installed is too. A fault handler re-created while
    /// a token of the previous one lives shares that token's stack instead of mistaking it for a foreign
    /// one. Never destroyed, so that a token released during exit still finds it.
    /// @throws std::bad_alloc The first call, when it cannot be allocated.
    [[nodiscard]] static AlternateSignalStacks& process();

    /// The stack the calling thread runs guard-mode code with: the one a live preparation of it installed;
    /// none where the system needs none or the thread has a large enough one of its own (MinimumMultiple ×
    /// minimumBytes()); else a new one (AlternateSignalStack::create()), in place of a smaller own one.
    /// @param stacks The calling thread's alternate signal stack, which a new stack co-owns.
    /// @param memory Where a new stack's memory comes from, which a new stack co-owns.
    /// @param bytes A new stack's size asked for.
    /// @return The shared stack, or null where nothing needs to be set up; or why a new one could not be.
    [[nodiscard]] std::expected<std::shared_ptr<AlternateSignalStack>, AlternateSignalStackError> prepare(
        std::shared_ptr<platform::IAlternateStack> const& stacks,
        std::shared_ptr<platform::IVirtualMemory> const& memory,
        uint64_t bytes);

  private:
    /// One installed stack, by its thread and area, which are read without taking a reference to it.
    struct LiveStack
    {
        std::uintptr_t owner = 0;                  ///< The thread it belongs to.
        platform::StackArea area {};               ///< Where it is.
        std::weak_ptr<AlternateSignalStack> stack; ///< It, while any preparation holds it.
    };

    std::mutex _mutex;            ///< Serializes prepare().
    std::vector<LiveStack> _live; ///< The stacks installed; expired ones pruned.
};

/// Whether the calling thread may run guard-mode code: the system needs no alternate signal stack, or the
/// thread has one large enough for a signal frame (MinimumMultiple × minimumBytes()): Isoline's, which a live
/// Engine::prepareThread() token installed, or its own. What compiled code resumed on another thread requires
/// (P12 reconciliation item 21: preparing the thread stays the embedder's contract).
/// @param stacks The calling thread's alternate signal stack.
/// @return Whether it is prepared.
[[nodiscard]] bool isThreadPrepared(platform::IAlternateStack const& stacks) noexcept;

} // namespace isoline::execution
