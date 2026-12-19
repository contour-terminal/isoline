// SPDX-License-Identifier: Apache-2.0
#pragma once

// Where the fault handler finds the guard-page code a faulting instruction belongs to. A fixed-capacity table
// of slots, written under a mutex when a module's code is sealed or destroyed and read without any lock by
// the handler, from a signal or a vectored exception. Each slot is a seqlock: a writer makes its sequence
// odd, writes the fields, makes it even again; a reader takes the fields between two equal even reads of it,
// at most MaximumSlotReads times, and skips a slot still torn after that. A torn slot belongs to a module
// being loaded or destroyed, which no thread runs; the module a faulting thread runs is in a settled slot, so
// skipping one never loses a guest's fault, while giving up the search would turn it into a crash.
//
// The contract the handler relies on, which every registrant keeps (CompiledModuleCode, Task 16): a module's
// code is registered before it is published to any executor, so no thread can fault in it unregistered, and
// no thread runs it once its removal starts, so a torn or emptied slot is never the faulting thread's own.
// The sites a region names stay alive and unchanged for as long as its registration.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

namespace isoline::execution
{

class FaultHandler;
class CodeRegistry;

namespace testing
{
    class CodeRegistryAccess;
} // namespace testing

/// One module's guard-page code, as the fault handler needs it.
struct CodeRegion
{
    std::uintptr_t begin = 0; ///< Its first byte.
    std::uintptr_t end = 0;   ///< One past its last byte.
    /// Its fault sites, sorted, offsets from begin. The module keeps them alive and unchanged for as long as
    /// its registration, which it takes before publishing the code to any executor and releases only once no
    /// thread runs the code (the registry's contract, above).
    std::span<compiler::FaultSite const> sites {};
    runtime::MemoryLayout layout {}; ///< The layout its code relies on.
    /// Its module's memories' sharing, by memory index, imported ones first; a memory past its end is
    /// unshared. Kept alive and unchanged like the sites. A fault in a shared memory's committed bytes is a
    /// grow another thread raced the access with, and so the guest's trap (classifyFault()).
    std::span<binary::Sharing const> sharing {};

    /// Whether both describe the same code.
    [[nodiscard]] bool operator==(CodeRegion const& other) const noexcept
    {
        return begin == other.begin && end == other.end && sites.data() == other.sites.data()
               && sites.size() == other.sites.size() && layout == other.layout
               && sharing.data() == other.sharing.data() && sharing.size() == other.sharing.size();
    }

    /// Whether memory @p memory is shared.
    /// @param memory The memory's index.
    /// @return Whether sharing names it Shared.
    [[nodiscard]] bool isShared(uint32_t memory) const noexcept
    {
        return memory < sharing.size() && sharing[memory] == binary::Sharing::Shared;
    }
};

/// Whether a registry slot holds a region, as the writers see it.
enum class SlotState : uint8_t
{
    Empty,    ///< It holds none: add() may take it.
    Occupied, ///< A registration holds it.
};

/// Whether @p region is one a registry may hold: non-empty and not at address 0, its sites sorted and unique
/// within it (CodeRegistry::add()'s precondition).
[[nodiscard]] bool isWellFormed(CodeRegion const& region) noexcept;

/// Why CodeRegistry::add() refused a region.
enum class RegistryError : uint8_t
{
    Full, ///< Every slot holds a region.
};

/// A region's place in its registry, for as long as it lives: destroying it removes the region. Move-only.
/// It keeps the fault handler the region's faults go to alive (Task 14), so the handler outlives every module
/// registered with it; the registry must outlive it too, which the handler that owns the registry ensures.
class CodeRegistration
{
  public:
    CodeRegistration(CodeRegistration&& other) noexcept;
    CodeRegistration& operator=(CodeRegistration&& other) noexcept;
    CodeRegistration(CodeRegistration const&) = delete;
    CodeRegistration& operator=(CodeRegistration const&) = delete;
    ~CodeRegistration();

    /// The slot the region holds.
    [[nodiscard]] uint32_t slot() const noexcept { return _slot; }

  private:
    friend class CodeRegistry;

    CodeRegistration(CodeRegistry& registry, uint32_t slot, std::shared_ptr<FaultHandler> owner) noexcept;

    /// Removes the region, if this still holds one.
    void release() noexcept;

    CodeRegistry* _registry;              ///< The registry; null once moved from.
    uint32_t _slot;                       ///< The slot.
    std::shared_ptr<FaultHandler> _owner; ///< The handler the region's faults go to.
};

/// The guard-page code regions of a process, looked up by program counter without a lock.
class CodeRegistry
{
  public:
    /// How many times find() reads a slot whose sequence changed under it before it skips the slot.
    static constexpr auto MaximumSlotReads = 4U;

    /// A registry of @p capacity slots, all empty.
    /// @param capacity How many regions it holds at most (FaultHandlerConfig::maxCodeRegions); at least 1.
    explicit CodeRegistry(uint32_t capacity);

    CodeRegistry(CodeRegistry const&) = delete;
    CodeRegistry(CodeRegistry&&) = delete;
    CodeRegistry& operator=(CodeRegistry const&) = delete;
    CodeRegistry& operator=(CodeRegistry&&) = delete;
    ~CodeRegistry() = default;

    /// Registers @p region in the lowest empty slot.
    /// @param region The code (Require: begin < end, the sites sorted and within it).
    /// @param owner The handler the region's faults go to, which the registration keeps alive.
    /// @return The registration; or Full when every slot holds a region.
    [[nodiscard]] std::expected<CodeRegistration, RegistryError> add(CodeRegion const& region,
                                                                     std::shared_ptr<FaultHandler> owner);

    /// The region whose code holds @p pc, in [begin, end). Async-signal-safe: no lock, no allocation, a
    /// bounded number of reads; a slot still torn after MaximumSlotReads reads is skipped and the search goes
    /// on.
    /// @param pc A program counter.
    /// @return The region; or std::nullopt when no settled slot covers @p pc.
    [[nodiscard]] std::optional<CodeRegion> find(std::uintptr_t pc) const noexcept;

    /// How many regions it holds at most.
    [[nodiscard]] uint32_t capacity() const noexcept { return static_cast<uint32_t>(_slots.size()); }

  private:
    friend class CodeRegistration;
    friend class testing::CodeRegistryAccess;

    /// One region's fields, each atomic, under a sequence that is odd while a writer changes them.
    struct Slot
    {
        std::atomic<uint32_t> sequence { 0 };                      ///< Even when settled.
        std::atomic<std::uintptr_t> begin { 0 };                   ///< CodeRegion::begin; 0 when empty.
        std::atomic<std::uintptr_t> end { 0 };                     ///< CodeRegion::end; 0 when empty.
        std::atomic<compiler::FaultSite const*> sites { nullptr }; ///< CodeRegion::sites' data.
        std::atomic<std::size_t> siteCount { 0 };                  ///< CodeRegion::sites' size.
        std::atomic<uint64_t> reservationBytes { 0 };              ///< CodeRegion::layout's.
        std::atomic<uint64_t> guardBytes { 0 };                    ///< CodeRegion::layout's.
        std::atomic<binary::Sharing const*> sharing { nullptr };   ///< CodeRegion::sharing's data.
        std::atomic<std::size_t> sharingCount { 0 };               ///< CodeRegion::sharing's size.
    };

    // find() runs in a signal handler: every field it reads is a lock-free atomic.
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    static_assert(std::atomic<std::uintptr_t>::is_always_lock_free);
    static_assert(std::atomic<compiler::FaultSite const*>::is_always_lock_free);
    static_assert(std::atomic<std::size_t>::is_always_lock_free);
    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    static_assert(std::atomic<binary::Sharing const*>::is_always_lock_free);

    /// Writes @p region into slot @p index, the writers' mutex held: an empty region (CodeRegion {}) empties
    /// it.
    void write(uint32_t index, CodeRegion const& region) noexcept;

    /// Removes the region of slot @p index.
    void remove(uint32_t index) noexcept;

    /// @p slot's region: its fields between two equal even reads of its sequence, at most MaximumSlotReads
    /// times. An empty slot's region is empty (begin == end == 0).
    /// @return The region; or std::nullopt when the slot is still torn.
    [[nodiscard]] static std::optional<CodeRegion> read(Slot const& slot) noexcept;

    std::vector<Slot> _slots;       ///< The slots; never resized, so find() never sees a reallocation.
    std::vector<SlotState> _states; ///< Per slot, whether it holds a region; the writers' alone.
    std::atomic<uint32_t> _slotsInUse { 0 }; ///< One past the highest slot ever written: what find() scans.
    std::mutex _writers;                     ///< Serializes add() and removal.
};

} // namespace isoline::execution
