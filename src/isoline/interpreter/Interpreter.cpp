// SPDX-License-Identifier: Apache-2.0
#include <isoline/interpreter/Interpreter.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/Bounds.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Context.hpp>
#include <isoline/interpreter/DispatchAvailability.hpp>
#include <isoline/interpreter/SlotCodec.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/AtomicExecution.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/HostCall.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/ListCapacity.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Unwinding.hpp>
#include <isoline/runtime/ValueWords.hpp>

namespace isoline::interpreter
{

namespace
{
    using runtime::Abrupt;
    using runtime::ExnAddr;
    using runtime::FuncAddr;
    using runtime::FunctionInstance;
    using runtime::ModuleInstance;
    using runtime::PollSite;
    using runtime::Store;
    using runtime::Trap;
    using runtime::TrapCode;
    using runtime::Value;

    /// What runs code of each dispatch, indexed by the dispatch. The State by reference: by value it is
    /// passed in memory (six words), which the caller fills field by field and then copies sixteen bytes at a
    /// time, three loads no store forwards to, a stall of every entry that callgrind does not count.
    using Runner = Exit (*)(State const&) noexcept;
    inline constexpr auto Runners = std::to_array<Runner>({ &runSwitch, &runThreaded, &runTailCall });

    /// Runs debug code from @p state with @p code, telling the store's debugger of the invocation, where the
    /// store has one (Invocation::runDebugged()).
    [[nodiscard]] Exit runDebugCode(State const& state, Runner code) noexcept;

    /// runDebugCode() with @p Code, as a Runner: an invocation calls its runner the same way for production
    /// and for debug code, and tests for neither.
    template <Runner Code>
    [[nodiscard]] Exit runDebugCodeWith(State const& state) noexcept
    {
        return runDebugCode(state, Code);
    }

    /// What runs debug code of each dispatch: Runners' twins, but TailCall's, whose handlers run both.
    inline constexpr auto DebugRunners = std::to_array<Runner>({ &runDebugCodeWith<&runSwitchDebug>,
                                                                 &runDebugCodeWith<&runThreadedDebug>,
                                                                 &runDebugCodeWith<&runTailCall> });

    static_assert(Runners.size() == std::to_underlying(LastDispatch) + 1, "a runner per Dispatch");
    static_assert(DebugRunners.size() == Runners.size(), "a debug runner per Dispatch");

    /// What runs code of @p dispatch, which must be available (checked), and of @p debugCode.
    [[nodiscard]] Runner runnerOf(Dispatch dispatch, runtime::DebugCode debugCode)
    {
        Require(isAvailable(dispatch));
        auto const& runners = debugCode == runtime::DebugCode::Emitted ? DebugRunners : Runners;
        return runners[std::to_underlying(dispatch)];
    }

    /// The code of @p instance, which must be interpreter code of @p kind (checked): lowered for the
    /// interpreter's dispatch, and production or debug code as its runner runs.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY LoweredModule const& loweredModuleOf(
        ModuleInstance const& instance, CodeKind kind)
    {
        Require(instance.code != nullptr && instance.code->engine() == runtime::ExecutionEngine::Interpreter);
        auto const& lowered = static_cast<LoweredModule const&>(*instance.code);
        Require(lowered.kind() == kind);
        return lowered;
    }

    /// The body set @p store runs (D10): the observed one where it has a poll observer, which it has for its
    /// lifetime, so that every frame of an invocation runs bodies of the one set.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY BodySet bodySetOf(runtime::Store const& store) noexcept
    {
        return store.isObserved() ? BodySet::Observed : BodySet::Production;
    }

    /// The most slots a move or a zeroing of a call's slots below runs one by one, rather than through
    /// memmove or memset: as many as a call's arguments, results and runs of locals mostly are, which a
    /// library call costs more than.
    inline constexpr auto ShortSlotRun = std::size_t { 4 };

    /// Moves exactly @p Count slots from @p source to @p destination, which may overlap: every slot read
    /// before any is written, in straight-line code, as both compilers expand a memmove of a constant size.
    /// Not through an array of the values: GCC keeps such an array in the frame, and so gives the function
    /// that inlines it a stack protector, paid on every call and return.
    template <std::size_t Count>
    ISOLINE_INTERPRETER_BODY void moveShortRun(Slot* destination, Slot const* source) noexcept
    {
        std::memmove(destination, source, Count * sizeof(Slot));
    }

    /// Sets exactly @p Count slots, @p slots, to zero, in straight-line code.
    template <std::size_t Count>
    ISOLINE_INTERPRETER_BODY void zeroShortRun(std::span<Slot, Count> slots) noexcept
    {
        std::ranges::fill(slots, Slot { 0 });
    }

    /// runShortRun() for the counts from @p Count on: a comparison each, its straight-line code inline. A
    /// function, not a lambda over an index sequence: a lambda is not forced inline
    /// (ISOLINE_INTERPRETER_BODY), and GCC kept one out of line, taking the address of its captures, which
    /// gave every caller a stack protector and a frame of spilled registers.
    template <std::size_t Count, typename Run>
    ISOLINE_INTERPRETER_BODY void runShortRunFrom(std::size_t count, Run const& run) noexcept
    {
        if constexpr (Count <= ShortSlotRun)
        {
            if (count == Count)
            {
                run.template operator()<Count>();
                return;
            }
            runShortRunFrom<Count + 1>(count, run);
        }
    }

    /// Runs @p run<N>() for N == @p count, which is at most ShortSlotRun: one comparison chain the compiler
    /// turns into a jump to the straight-line code of that count, where a loop of guarded steps kept every
    /// guard (GCC does not unroll it), even for a count of zero.
    template <typename Run>
    ISOLINE_INTERPRETER_BODY void runShortRun(std::size_t count, Run const& run) noexcept
    {
        // None and one, the counts most calls have, are tested first, ahead of the jump to the others.
        if (count == 0)
            return;
        runShortRunFrom<1>(count, run);
    }

    /// Moves @p count slots from @p source to @p destination, which may overlap: in straight-line code where
    /// they are few (ShortSlotRun), through memmove otherwise.
    ISOLINE_INTERPRETER_BODY void moveSlots(Slot* destination, Slot const* source, std::size_t count) noexcept
    {
        if (count > ShortSlotRun) [[unlikely]]
        {
            std::memmove(destination, source, count * sizeof(Slot));
            return;
        }
        runShortRun(count, [destination, source]<std::size_t Count>() noexcept {
            moveShortRun<Count>(destination, source);
        });
    }

    /// The most slots zeroSlots() sets in straight-line code, as two overlapping runs of half as many: the
    /// locals of most functions, whose entry a library call would cost more than the zeroing itself.
    inline constexpr auto ShortZeroRun = 4 * ShortSlotRun;

    /// Sets @p slots to zero: in straight-line code where they are few (ShortZeroRun), through memset
    /// otherwise.
    ISOLINE_INTERPRETER_BODY void zeroSlots(std::span<Slot> slots) noexcept
    {
        if (slots.size() <= ShortSlotRun)
        {
            runShortRun(slots.size(), [slots]<std::size_t Count>() noexcept {
                zeroShortRun(slots.template first<Count>());
            });
            return;
        }
        // The first and the last half-run, which overlap where the slots are fewer than both together.
        auto const zeroEnds = [slots]<std::size_t Count>() noexcept {
            zeroShortRun(slots.template first<Count>());
            zeroShortRun(slots.template last<Count>());
        };
        if (slots.size() <= 2 * ShortSlotRun)
            zeroEnds.template operator()<ShortSlotRun>();
        else if (slots.size() <= ShortZeroRun)
            zeroEnds.template operator()<ShortZeroRun / 2>();
        else [[unlikely]]
            std::ranges::fill(slots, Slot { 0 });
    }

    /// Fills @p slots, pair by pair, with @p pair: a run of reference locals with their null.
    void fillPairs(std::span<Slot> slots, std::array<Slot, 2> pair) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, slots.size() / 2))
            std::ranges::copy(pair, slots.subspan(2 * index, 2).begin());
    }

    /// Decodes the values of @p types from consecutive slots from @p slots into @p values.
    ISOLINE_INTERPRETER_BODY void loadValues(std::span<binary::ValueType const> types,
                                             Slot const* slots,
                                             std::span<Value> values) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, types.size()))
        {
            // A number is its one slot, written in place (runtime::assignNumber()) without the codec's call.
            if (runtime::isNumber(types[index].kind))
            {
                runtime::assignNumber(values[index], types[index].kind, *slots);
                ++slots;
                continue;
            }
            auto const width = slotWidth(slotClassOf(types[index]));
            values[index] = loadValue(types[index], std::span { slots, width });
            slots += width;
        }
    }

    /// Encodes @p values, of @p types, into consecutive slots from @p slots.
    /// @return The slot after the last value's.
    ISOLINE_INTERPRETER_BODY Slot* storeValues(std::span<binary::ValueType const> types,
                                               std::span<Value const> values,
                                               Slot* slots) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, types.size()))
        {
            // A number is its one slot (runtime::numberBits()), written here without the codec's call.
            if (runtime::isNumber(types[index].kind))
            {
                *slots++ = runtime::numberBits(values[index]);
                continue;
            }
            auto const width = slotWidth(slotClassOf(types[index]));
            storeValue(values[index], std::span { slots, width });
            slots += width;
        }
        return slots;
    }

    /// Appends the values of @p types from consecutive slots from @p slots to @p values.
    /// @param values A vector of Value, of any allocator.
    /// @return The slot after the last value's.
    template <typename Values>
    Slot const* appendValues(std::span<binary::ValueType const> types, Slot const* slots, Values& values)
    {
        for (auto const& type: types)
        {
            auto const width = slotWidth(slotClassOf(type));
            values.push_back(loadValue(type, std::span { slots, width }));
            slots += width;
        }
        return slots;
    }

    /// The site of @p function whose operation starts at code offset @p offset, which must be one (checked).
    [[nodiscard]] SiteRecord const& siteAt(LoweredFunction const& function, std::size_t offset)
    {
        auto const site = std::ranges::lower_bound(function.sites, offset, {}, &SiteRecord::codeOffset);
        Require(site != function.sites.end() && site->codeOffset == offset);
        return *site;
    }

    /// The site of @p function a frame of it is in while a callee runs: the call whose operation ends at code
    /// offset @p returnOffset, where the caller goes on, the last site before it (checked).
    [[nodiscard]] SiteRecord const& siteBefore(LoweredFunction const& function, std::size_t returnOffset)
    {
        auto const after =
            std::ranges::upper_bound(function.sites, returnOffset - 1, {}, &SiteRecord::codeOffset);
        Require(after != function.sites.begin());
        return *std::prev(after);
    }

    /// A run of slots from a memory resource, given back when it ends; empty until assigned one.
    class SlotChunk
    {
      public:
        /// @p count slots, uninitialized, from @p memory.
        SlotChunk(std::pmr::memory_resource* memory, uint64_t count):
            _memory { memory },
            _count { count },
            _slots { static_cast<Slot*>(memory->allocate(count * sizeof(Slot), alignof(Slot))) }
        {
        }

        SlotChunk(SlotChunk const&) = delete;
        SlotChunk& operator=(SlotChunk const&) = delete;

        SlotChunk(SlotChunk&& other) noexcept:
            _memory { std::exchange(other._memory, nullptr) },
            _count { std::exchange(other._count, 0) },
            _slots { std::exchange(other._slots, nullptr) }
        {
        }

        SlotChunk& operator=(SlotChunk&&) = delete;

        ~SlotChunk() { release(); }

        /// Its first slot; null when empty.
        [[nodiscard]] Slot* slots() const noexcept { return _slots; }

        /// The slots it holds.
        [[nodiscard]] uint64_t count() const noexcept { return _count; }

      private:
        void release() noexcept
        {
            if (_slots != nullptr)
                _memory->deallocate(_slots, _count * sizeof(Slot), alignof(Slot));
            _slots = nullptr;
        }

        std::pmr::memory_resource* _memory = nullptr;
        uint64_t _count = 0;
        Slot* _slots = nullptr;
    };

    /// The index of the chunk before the first: where the arguments of the invocation's own function are,
    /// which come from the embedder, not from a slot.
    inline constexpr auto NoChunk = std::numeric_limits<std::size_t>::max();

    /// What memory.grow returns where the grow was refused: -1, of the memory's address type once narrowed.
    inline constexpr auto RefusedGrowth = std::numeric_limits<uint64_t>::max();

    /// Where a frame's results go when it returns (Invocation::enterFrame()).
    enum class FrameResults : uint8_t
    {
        ToCaller,   ///< To its caller's arguments: a call's frame, and a tail call's below another frame.
        InOwnSlots, ///< To its own first slot: the invocation's own function's, and its tail callees'.
    };

    /// Where an invocation's newest frame stands while the invocation is away from its code
    /// (Invocation::forEachFrameSite()): what an exception sweep reads it at.
    enum class NewestFrameAt : uint8_t
    {
        Running, ///< It never went away: no sweep reaches it (it has no frame yet, or it runs).
        Site,    ///< At the site at the offset: a throw allocating its exception, or a host function's call.
        CallBefore, ///< At the call whose operation ends at the offset: where a host function's tail call
                    ///< left it.
        Trapped,    ///< At the debug stop come past last (Context::lastStop), whose instruction trapped and
                    ///< may have used its operands: they are no roots. The offset is unused.
        CalleeGone, ///< At the call at the offset, whose callee's frame ended ahead of the trap that ends the
                    ///< invocation: the operands below the call's arguments are as they were. Noted for a
                    ///< debugger alone (Invocation::standAt()).
    };

    /// What a trap leaves of the operands of the frame it leaves newest.
    enum class OperandsLeft : uint8_t
    {
        Unknown, ///< What the instruction that trapped, or a catch clause taken, made of them.
        Intact,  ///< Those below its call's arguments: the trap arose as its callee's frame was gone.
    };

    /// Where the newest frame stood when its invocation last went away from its code, and its code offset.
    struct NewestFrameSite
    {
        NewestFrameAt at = NewestFrameAt::Running; ///< How the offset names its site.
        std::size_t offset = 0;                    ///< The code offset, of the newest frame's function.
    };

    /// The function a call resolved to: a host function, or a module function with its code.
    struct Callee
    {
        FunctionInstance const* host = nullptr;   ///< The host function; null for a module function.
        ModuleInstance const* instance = nullptr; ///< A module function's instance.
        uint32_t instanceAddress = 0;             ///< Its address in the store.
        /// Its module's body set (LoweredModule::bodies()) for the store, by code index.
        LoweredFunction const* const* bodies = nullptr;
        LoweredFunction const* function = nullptr; ///< Its own code.
    };

    /// One active Wasm frame of an invocation.
    struct Frame
    {
        LoweredFunction const* function = nullptr; ///< Its code.
        /// Its module's body set for the store, by code index, which a call by code index reaches.
        LoweredFunction const* const* bodies = nullptr;
        ModuleInstance const* instance = nullptr; ///< Its instance.
        uint32_t instanceAddress = 0;             ///< The instance's address: the caller of a host callee.
        Slot* fp = nullptr;                       ///< Its first slot.
        /// Where its results go when it returns: its caller's arguments, in a chunk below its own that no
        /// tail call replaces; for the invocation's own function, its own first slot.
        Slot* results = nullptr;
        Word const* returnPc = nullptr; ///< Where its caller goes on; null for the invocation's own function.
        std::size_t chunk = 0;          ///< The chunk its slots are in.
    };

    static_assert(sizeof(Frame) <= FrameRecordBytes, "heapBytesBound() counts a frame record's bytes");
    static_assert(sizeof(SlotChunk) + sizeof(void*) <= ChunkListBytes,
                  "heapBytesBound() counts a chunk's entry in its list");

    /// The frame records of an invocation, a stack in blocks of FrameBlockSize: a push never copies the
    /// records already there, as a growing vector would (64 MiB at once, unpolled, a million frames deep),
    /// and a record stays where it is until it is popped. The blocks are kept for the frames entered later
    /// until the invocation goes away from its code (trim()), and freed when the stack ends. A block is
    /// small, as every nested invocation holds one (docs/interpreter.md). It is allocated, not initialized: a
    /// record is constructed where it is pushed, so an invocation's start writes one record, not a whole
    /// block of defaults. The newest record's address is kept: a call and a return read the newest several
    /// times, which would otherwise find its block each time.
    class FrameStack
    {
      public:
        /// The records of one block.
        static constexpr auto FrameBlockSize = std::size_t { FrameBlockRecords };

        // A record is only ever overwritten or dropped, never destroyed: a block is freed as storage.
        static_assert(std::is_trivially_copyable_v<Frame> && std::is_trivially_destructible_v<Frame>);

        [[nodiscard]] bool empty() const noexcept { return _size == 0; }

        [[nodiscard]] std::size_t size() const noexcept { return _size; }

        /// The newest record. Precondition: the stack is not empty.
        [[nodiscard]] Frame& back() noexcept { return *_newest; }

        /// The record @p index from the oldest.
        [[nodiscard]] Frame& at(std::size_t index) noexcept
        {
            return _blocks[index / FrameBlockSize][index % FrameBlockSize];
        }

        /// Pushes a record, the newest now, and returns its storage, for the caller to construct the record
        /// in: beside the one below, unless it begins a block (firstOfNextBlock()), as every invocation's
        /// first frame does.
        [[nodiscard]] ISOLINE_INTERPRETER_BODY Frame* push()
        {
            if (_size % FrameBlockSize == 0)
                _newest = firstOfNextBlock();
            else
                ++_newest;
            ++_size;
            return _newest;
        }

        /// Pops the newest record. Precondition: the stack is not empty.
        void pop() noexcept
        {
            --_size;
            // The record below the popped one is beside it, unless the popped one began its block.
            if (_size % FrameBlockSize != 0)
                --_newest;
            else
                _newest = _size == 0 ? nullptr : &at(_size - 1);
        }

        /// Frees the blocks past the newest record's, but for the first.
        void trim() noexcept
        {
            if (_blocks.size() * FrameBlockSize < _size + FrameBlockSize || _blocks.size() == 1) [[likely]]
                return;
            _blocks.resize(std::max((_size + FrameBlockSize - 1) / FrameBlockSize, std::size_t { 1 }));
            runtime::dropSpareCapacity(_blocks);
        }

        /// Drops every record, and frees every block but the first, which the next frames pushed reuse.
        void clear() noexcept
        {
            _blocks.resize(std::min(_blocks.size(), std::size_t { 1 }));
            _size = 0;
            _newest = nullptr;
        }

      private:
        /// The storage of the first record of the block after the newest record's: an invocation's first
        /// frame's, or one past a full block's; the block is allocated where it is not kept from before
        /// (grow()).
        [[nodiscard]] ISOLINE_INTERPRETER_BODY Frame* firstOfNextBlock()
        {
            if (_size == _blocks.size() * FrameBlockSize) [[unlikely]]
                grow();
            return _blocks[_size / FrameBlockSize].get();
        }

        /// Starts a block, for a push into a full newest one.
        ISOLINE_INTERPRETER_COLD void grow()
        {
            _blocks.push_back(Block { std::allocator<Frame> {}.allocate(FrameBlockSize) });
        }

        /// Gives a block's storage back.
        struct BlockDeleter
        {
            void operator()(Frame* block) const noexcept
            {
                std::allocator<Frame> {}.deallocate(block, FrameBlockSize);
            }
        };

        /// FrameBlockSize records' storage, those below the stack's size constructed.
        using Block = std::unique_ptr<Frame[], BlockDeleter>;

        std::vector<Block> _blocks;
        std::size_t _size = 0;
        Frame* _newest = nullptr; ///< The newest record; null while the stack is empty.
    };
} // namespace

/// What an invocation keeps its frame records, slot chunks and host-call buffers in. Between invocations it
/// is the interpreter's spare (Interpreter::_spare), empty of records, with the first block of records, at
/// most the first chunk, and the buffers' capacity: the next outermost invocation runs in it as it is, so
/// that entering and leaving the guest moves none of it. An invocation nested in another has one of its own,
/// a member of it (Invocation::_nested), so that a host's call into the guest allocates no storage object on
/// the noexcept path that invokes it. Its frame records and slot chunks it allocates as its frames enter, as
/// every invocation beyond the spare's capacity does: running out of host memory for them terminates, as it
/// does anywhere in runtime::invokeChecked().
class InvocationStorage
{
  public:
    /// The slot chunks, in the order the frames reached them; between invocations, at most the first, of
    /// FirstChunkSlots, for the next invocation's first frames.
    std::vector<SlotChunk> chunks;
    FrameStack frames;                ///< The active frames, the invocation's own function first.
    std::vector<Value> hostArguments; ///< A host call's arguments, reused by every host call.
    std::vector<Value> hostResults;   ///< A host call's results, reused by every host call.
};

void InvocationStorageDeleter::operator()(InvocationStorage* storage) const noexcept
{
    std::default_delete<InvocationStorage> {}(storage);
}

/// One invocation's execution: its context, its frames and its slot chunks.
///
/// Frame records live in a FrameStack, never on the host stack: a call pushes one, a return pops one, and
/// lowered code runs on in the same dispatch loop, so no depth of Wasm calls recurses on the host stack. A
/// frame's slots are in a chunk: a callee's frame begins at its arguments, in its caller's chunk, where the
/// whole frame fits there, and at the start of the next chunk otherwise, its arguments copied there once (a
/// tail callee alone in its chunk takes that chunk). A chunk holds the frame's slots and at least
/// chunkSlotsAt() its index, and is freed when the invocation ends (the first, of FirstChunkSlots, is kept
/// for the next invocation that takes the spare storage). A chunk no active frame is in is kept for the
/// frames entered later, but only while the invocation runs its own code: its frames gave their stack charge
/// back, which other guest code of the store may then spend. What keeps the memory within heapBytesBound():
///
/// - A chunk but the last is one the next chunk's first frame did not fit in. A callee starts a chunk only
///   then, and a tail callee that would be alone in one goes back to its caller's where it fits
///   (tailCall()).
/// - A chunk is at most twice what its first frame needs (slotsNeeded()): one that is too small for the
///   frame, or far larger than it needs (isOversized()), is replaced, and every chunk after it freed.
/// - Before the invocation goes away from its code to where other guest code may run, a host call, a wait,
///   or a stop or trap its debugger is told of, it frees what no active frame is in (trimStorage(),
///   trimHostBuffers(), resultsWithoutFrame()).
///
/// Every frame it entered is given back when it ends, however execution stopped: the depth and the stack
/// charge of each (~Invocation()).
class Invocation final: public garbagecollection::IRootSource
{
  public:
    /// @param store The store to execute on.
    /// @param interpreter The interpreter: what a host function it calls re-enters the guest through, the
    ///        depth over every invocation in progress and the memory refreshes it keeps up to date, the
    ///        dispatch the code was lowered for, the slot memory, and the spare storage the invocation
    ///        takes, where there is one, and gives back when it ends.
    ISOLINE_INTERPRETER_BODY Invocation(Store& store, Interpreter& interpreter):
        _interpreter { &interpreter },
        _taken { std::move(interpreter._spare) },
        _nested {},
        _storage { _taken != nullptr ? _taken.get() : &_nested.emplace() },
        _context { store, *this },
        _stepsLeft { _context.gate.reload() },
        _bodySet { bodySetOf(store) },
        _rootsRegistration { store.rootSources(), *this, garbagecollection::InlineLink }
    {
    }

    Invocation(Invocation const&) = delete;
    Invocation(Invocation&&) = delete;
    Invocation& operator=(Invocation const&) = delete;
    Invocation& operator=(Invocation&&) = delete;

    /// Gives back the depth and the stack charges of the frames a trap left behind.
    ISOLINE_INTERPRETER_BODY ~Invocation() override
    {
        _interpreter->_depth -= static_cast<uint32_t>(_storage->frames.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, _storage->frames.size()))
            _context.store.releaseFrame(_storage->frames.at(index).function->frameCost);
        if (_taken == nullptr)
            return;
        // The first chunk stays for the next invocation where it is of the first chunk's size: a host's every
        // call into the guest would otherwise allocate and free it (2 KiB at most is kept).
        auto const keep = std::size_t {
            !_storage->chunks.empty() && _storage->chunks.front().count() == FirstChunkSlots ? 1U : 0U
        };
        while (_storage->chunks.size() > keep)
            _storage->chunks.pop_back();
        _storage->frames.clear();
        trimHostBuffers();
        _interpreter->_spare = std::move(_taken);
    }

    /// Invokes @p function, of @p type, with @p args and writes its results to @p results: a module
    /// function's code runs from its frame, which enters as every frame does; a host function runs through
    /// runtime::callHostFunction(), after its FunctionEntry poll, the embedder its caller.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY std::expected<void, Abrupt> run(FuncAddr function,
                                                                           binary::FuncType const& type,
                                                                           std::span<Value const> const& args,
                                                                           std::span<Value> const& results)
    {
        auto const callee = entryCalleeAt(function);
        if (auto const polled = _context.gate.poll(PollSite::FunctionEntry, _stepsLeft); !polled)
            return stop(polled.error());
        if (callee.host != nullptr)
        {
            // Committed first: the host call charges, polls and may invoke the guest through the store.
            _context.gate.commit(_stepsLeft);
            return runtime::callHostFunction(
                _context.store, *_interpreter, *callee.host, std::nullopt, args, results);
        }
        auto const entered =
            enterFrame(callee, nullptr, NoChunk, 0, nullptr, FrameResults::InOwnSlots, nullptr);
        if (!entered)
            return stop(entered.error());
        storeValues(type.params, args, *entered);
        auto state = State { .pc = callee.function->code.data(),
                             .fp = *entered,
                             .context = &_context,
                             .memory0 = nullptr,
                             .memory0Size = 0,
                             .stepsLeft = _stepsLeft };
        loadMemory0(state);
        if (_interpreter->_runner(state) == Exit::Trapped)
            return std::unexpected { *_context.abrupt };
        loadValues(type.results, _context.results, results);
        return {};
    }

    /// Runs debug code from @p state with @p code: what the interpreter's runner does for run(), told to the
    /// store's debugger (runtime::IDebugHook), where it has one, as the invocation begins and ends, which may
    /// end it with Trap{Interrupted} whatever its code did.
    [[nodiscard]] Exit runDebugged(State const& state, Runner code) noexcept
    {
        auto* const hook = _context.store.debugHook();
        if (hook == nullptr)
            return code(state);
        auto view = DebuggedInvocation { *this };
        _context.debugged = &view;
        hook->entered(view);
        auto const exit = code(state);
        if (exit == Exit::Trapped)
            if (auto const* const trap = std::get_if<Trap>(&*_context.abrupt))
                reportTrap(*hook, *trap);
        if (hook->left(view) == runtime::DebugVerdict::Continue)
            return exit;
        // Its code committed the countdown on every way out. Results stay unread, and an exception it ended
        // with is referred to by nothing any more: a later sweep takes it.
        _context.abrupt = Abrupt { Trap { TrapCode::Interrupted } };
        return Exit::Trapped;
    }

    /// Tells the store's debugger @p hook of @p trap, which ended the invocation's code, while the frames it
    /// left behind stand. The code committed the countdown on its way out.
    void reportTrap(runtime::IDebugHook& hook, Trap const& trap) noexcept
    {
        auto& store = _context.store;
        // Said anew, unless the trap's way out just did (standAt()): a site noted before, such as a host
        // function's tail call's, is of an instruction the frame is past.
        if (_newestSite.at != NewestFrameAt::CalleeGone)
            _newestSite = NewestFrameSite { .at = NewestFrameAt::Trapped };
        // The debugger's client may call the guest, as at a stop. Where no frame is left, the first chunk
        // holds none either.
        trimStorage();
        if (_storage->frames.empty())
            freeChunksFrom(0);
        trimHostBuffers();
        {
            auto const scope = runtime::HostCallScope { store, runtime::HostOrigin::Embedder };
            hook.onTrap(*_context.debugged, trap);
        }
        // As after a stop (stopFrom()). Where it pauses again, the invocation ends no less, and by its own
        // trap.
        std::ignore = store.completePausedCollection(garbagecollection::PollMode::Polls);
    }

    /// Hands the debug stop at the pc to the store's debugger (debugStop()).
    [[nodiscard]] Flow stopFrom(State& state) noexcept
    {
        auto& store = _context.store;
        _newestSite = NewestFrameSite { .at = NewestFrameAt::Site,
                                        .offset = static_cast<std::size_t>(state.pc - _context.code) };
        _context.gate.commit(state.stepsLeft);
        // The debugger's client may call the guest while this invocation is stopped, as a host function may.
        trimStorage();
        trimHostBuffers();
        auto const verdict = [&] {
            auto const scope = runtime::HostCallScope { store, runtime::HostOrigin::Embedder };
            return store.debugHook()->onStop(*_context.debugged, _interpreter->_depth);
        }();
        // An interrupt may have paused a collection during the stop: completed before the guest reads the
        // heap again, since it goes on without a poll. For either verdict, as at a host function's return
        // (runtime::callHostFunction()), whose call ends too.
        auto const completed = store.completePausedCollection(garbagecollection::PollMode::Polls);
        state.stepsLeft = _context.gate.reload();
        reloadHeap(_context);
        refreshMemory0(state);
        if (!completed)
            return leaveTrapped(_context, state.stepsLeft, completed.error());
        if (verdict == runtime::DebugVerdict::Terminate)
            return leaveTrapped(_context, state.stepsLeft, Trap { TrapCode::Interrupted });
        return Flow::Continue;
    }

    /// Visits the values the frames hold where a collection reads them: at a throw allocating its exception
    /// (Store::addException()), at a GC operation's allocation (allocateFrom()), or at a call while its
    /// callee runs, frame by frame, the oldest first: every local, then every operand its site's operand
    /// tree names (OperandNode), the throwing frame's below the payload, every other frame's below its call's
    /// arguments. A reference is visited in its slots (garbagecollection::RootEncoding::SlotPair), which a
    /// moving collection rewrites in place; every other value (a number, a vector, a constant) holds no
    /// reference, so it is only counted (garbagecollection::RootVisitor::visitOpaque()).
    /// @param visitor Receives the references and the count of the rest.
    /// @return Stop once a visit answered Stop.
    [[nodiscard]] garbagecollection::RootWalk visitRoots(garbagecollection::RootVisitor& visitor) override
    {
        // A collection runs only within a throw, an allocation or a host function (or a wait), on this stack
        // or another: the invocation is away from its code then, at its newest frame's site, or has no frame
        // left (a host function's tail call of its last).
        if (_storage->frames.empty())
            return garbagecollection::RootWalk::Continue;
        Require(_newestSite.at != NewestFrameAt::Running);
        return forEachFrameSite([&](Frame const& frame, SiteRecord const& site) {
            if (visitLocals(frame, visitor) == garbagecollection::RootWalk::Stop)
                return garbagecollection::RootWalk::Stop;
            return visitOperands(frame, site, visitor);
        });
    }

    /// Whether one of the invocation's slot chunks overlaps @p bytes: its frames' cells, which visitRoots()
    /// reports. No allocation of the interpreter hands the store a span over them (allocateFrom() passes no
    /// pending values: the operands stay in their slots, which the site roots), and the store checks it
    /// (D18).
    [[nodiscard]] bool holdsCellIn(std::span<std::byte const> bytes) const noexcept override
    {
        return std::ranges::any_of(_storage->chunks, [bytes](SlotChunk const& chunk) {
            return garbagecollection::overlaps(
                std::span<Slot const> { chunk.slots(), static_cast<std::size_t>(chunk.count()) }, bytes);
        });
    }

    /// Allocates what @p request names from the current frame (allocateObject()).
    [[nodiscard]] std::expected<runtime::Ref, Trap> allocateFrom(State& state,
                                                                 ObjectRequest const& request) noexcept
    {
        auto& store = _context.store;
        // Committed first: the allocation polls through the store, and a collection it runs reads this frame
        // at the operation's site, its operands there.
        _newestSite = NewestFrameSite { .at = NewestFrameAt::Site,
                                        .offset = static_cast<std::size_t>(state.pc - _context.code) };
        _context.gate.commit(state.stepsLeft);
        auto made = std::holds_alternative<binary::StructType>(store.subType(request.type).composite)
                        ? store.allocateDefaultStruct(request.type)
                        : store.allocateArray(request.type, request.length, runtime::ArrayInit {}, {});
        state.stepsLeft = _context.gate.reload();
        // The allocation may have grown the heap or collected it: every object may be elsewhere now.
        reloadHeap(_context);
        return made;
    }

    /// Runs throw from the current frame (throwException()).
    [[nodiscard]] Flow throwFrom(State& state, uint32_t payloadSlot, uint32_t tag) noexcept
    {
        auto& store = _context.store;
        auto const address = _context.instance->tags[tag];
        auto const& params = store.type(store.tag(address).typeId).params;
        auto payload = std::vector<Value> {};
        payload.reserve(params.size());
        appendValues(params, state.fp + payloadSlot, payload);
        auto const offset = static_cast<std::size_t>(state.pc - _context.code);
        // Committed first: a full arena collects, which polls through the store; its roots read this frame at
        // the throw's site.
        _context.gate.commit(state.stepsLeft);
        _newestSite = NewestFrameSite { .at = NewestFrameAt::Site, .offset = offset };
        auto const exception = store.addException(address, std::move(payload));
        state.stepsLeft = _context.gate.reload();
        // A full arena collects the GC heap with it (D8).
        reloadHeap(_context);
        if (!exception)
            return leaveTrapped(_context, state.stepsLeft, exception.error());
        return unwind(
            state, *exception, siteAt(*_storage->frames.back().function, offset), _storage->frames.size());
    }

    /// Runs throw_ref from the current frame (throwReference()).
    [[nodiscard]] Flow throwReferenceFrom(State& state, uint32_t referenceSlot) noexcept
    {
        if (isNullReference(state.fp[referenceSlot]))
            return leaveTrapped(_context, state.stepsLeft, Trap { TrapCode::NullExceptionReference });
        auto const reference = loadReference(std::span<Slot const, 2> { state.fp + referenceSlot, 2 });
        // Validation typed it an exnref, and every exnref from a host is checked.
        ISOLINE_INVARIANT(reference.kind == runtime::RefKind::Exn);
        auto const offset = static_cast<std::size_t>(state.pc - _context.code);
        return unwind(state,
                      reference.address,
                      siteAt(*_storage->frames.back().function, offset),
                      _storage->frames.size());
    }

    /// Calls what @p site names from the current frame (callFunction()). A call of a function of the frame's
    /// own module by code index, the common case, builds its callee from the frame's record where it enters
    /// it, not ahead of the poll: read there, the record's fields take no registers across the call's other
    /// steps, which would otherwise spill them; every other is resolved apart (callThrough()), so that the
    /// common path carries none of the resolution's state, nor the stack it takes.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow call(State& state, CallSite const& site) noexcept
    {
        if (site.callee != CalleeKind::Internal) [[unlikely]]
            return callThrough(state, site);
        return callResolved(state, site, [this, &site]() noexcept {
            auto const& frame = _storage->frames.back();
            return Callee { .instance = frame.instance,
                            .instanceAddress = frame.instanceAddress,
                            .bodies = frame.bodies,
                            .function = frame.bodies[site.index] };
        });
    }

    /// call() of a callee the store names (an import, a table element, a reference): resolved, and its traps
    /// raised, before anything else: before the frame a tail call replaces ends, and before the FunctionEntry
    /// poll.
    [[nodiscard]] ISOLINE_INTERPRETER_APART Flow callThrough(State& state, CallSite const& site) noexcept
    {
        auto const callee = resolve(state, site);
        if (!callee)
            return leaveTrapped(_context, state.stepsLeft, callee.error());
        return callResolved(state, site, [&callee]() noexcept { return *callee; });
    }

    /// call() of the callee @p calleeOf() names, which it reads where the call needs it: before a tail call
    /// ends the current frame, after the FunctionEntry poll otherwise. Its result does not change between
    /// the two: the poll enters no frame and changes no record.
    template <typename CalleeOf>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow callResolved(State& state,
                                                             CallSite const& site,
                                                             CalleeOf const& calleeOf) noexcept
    {
        auto* const arguments = state.fp + site.argumentSlot;
        if (site.mode == CallMode::Tail)
            return tailCall(state, calleeOf(), arguments);
        if (auto const polled = _context.gate.poll(PollSite::FunctionEntry, state.stepsLeft); !polled)
            return leaveTrapped(_context, state.stepsLeft, polled.error());
        auto const callee = calleeOf();
        if (callee.host != nullptr)
            return callHostFrom(state, *callee.host, site, arguments);
        // What the call needs of the caller's record, read before entering the callee's frame pushes one.
        auto const callerChunk = _storage->frames.back().chunk;
        auto const* const callerInstance = _storage->frames.back().instance;
        auto const entered = enterFrame(callee,
                                        arguments,
                                        callerChunk,
                                        callerChunk + 1,
                                        state.pc + site.words,
                                        FrameResults::ToCaller,
                                        arguments);
        if (!entered)
            return leaveTrapped(_context, state.stepsLeft, entered.error());
        state.pc = callee.function->code.data();
        state.fp = *entered;
        switchMemory0(state, callerInstance);
        return Flow::Continue;
    }

    /// Calls the host function @p host from the current frame, @p site's call, its arguments (and results) at
    /// @p arguments: apart from call(), so that a call of a Wasm callee does not reserve the host call's
    /// state on the host stack.
    [[nodiscard]] ISOLINE_INTERPRETER_APART Flow callHostFrom(State& state,
                                                              FunctionInstance const& host,
                                                              CallSite const& site,
                                                              Slot* arguments) noexcept
    {
        auto const& caller = _storage->frames.back();
        // A sweep the host function runs, or one on another stack while it is suspended there, reads the
        // caller at the call's site.
        _newestSite = NewestFrameSite { .at = NewestFrameAt::Site,
                                        .offset = static_cast<std::size_t>(state.pc - _context.code) };
        if (auto const called = callHost(state.stepsLeft, host, caller.instanceAddress, arguments, arguments);
            !called)
        {
            // An exception the host threw goes on in the caller, from the call's site.
            if (auto const* thrown = std::get_if<runtime::Thrown>(&called.error()))
                return unwind(state,
                              thrown->exception,
                              siteAt(*caller.function, static_cast<std::size_t>(state.pc - _context.code)),
                              _storage->frames.size());
            return leaveAbruptly(_context, state.stepsLeft, called.error());
        }
        // The host may have grown a memory, directly or through a guest it invoked.
        refreshMemory0(state);
        state.pc += site.words;
        return Flow::Continue;
    }

    /// Returns from the current frame (returnFromFunction()).
    [[nodiscard]] Flow returnFrom(State& state, uint32_t resultSlot) noexcept
    {
        auto const* const results = state.fp + resultSlot;
        if (_storage->frames.size() == 1)
            return leaveReturning(_context, state.stepsLeft, results);
        // Read before leaveFrame() pops the record.
        auto const& ending = _storage->frames.back();
        moveSlots(ending.results, results, ending.function->resultSlots);
        auto const* const returnPc = ending.returnPc;
        auto const* const from = ending.instance;
        leaveFrame();
        return resumeCaller(state, returnPc, from);
    }

    /// Runs a checked and polled memory.atomic.wait from the current frame (waitOnStore()).
    [[nodiscard]] Flow waitFrom(State& state, uint32_t resultSlot, AtomicWaitRequest const& request) noexcept
    {
        // A wait under WaitPolicy::Suspend may suspend this fiber while other fibers of the store run guest
        // code: they count the store's steps, so the countdown is the store's again meanwhile; a sweep one of
        // them runs reads this frame at the wait's site; and a memory.grow of theirs may move memory 0. As
        // across a host call (callHostFrom()).
        _newestSite = NewestFrameSite { .at = NewestFrameAt::Site,
                                        .offset = static_cast<std::size_t>(state.pc - _context.code) };
        _context.gate.commit(state.stepsLeft);
        trimStorage();
        trimHostBuffers();
        // Masked here, as late as it can be: the mask then feeds the wait's address in a register, which
        // check-spectre-select follows, as a plain access's does (runtime::maskedAtomicAddress()).
        auto const address = runtime::maskedAtomicAddress(
            request.effective, request.checkedLength, request.expected.widthBytes);
        auto const outcome =
            _context.store.atomicWait(*request.memory, address, request.expected, request.timeoutNanoseconds);
        state.stepsLeft = _context.gate.reload();
        // Another fiber of the store may have allocated or collected meanwhile.
        reloadHeap(_context);
        if (!outcome) [[unlikely]]
            return leaveTrapped(_context, state.stepsLeft, outcome.error());
        refreshMemory0(state);
        state.fp[resultSlot] = runtime::WaitOutcomeTable[std::to_underlying(*outcome)].resultCode;
        return Flow::Continue;
    }

    /// Runs memory.grow from the current frame (growMemory()).
    [[nodiscard]] Flow grow(State& state, uint32_t resultSlot, uint32_t deltaSlot, uint32_t memory) noexcept
    {
        auto const address = _context.instance->memories[memory];
        auto const addressType = _context.store.memory(address).type.limits.addressType;
        // An i32 delta is read as 32 bits, whatever the slot's high bits hold, as every i32 operand of a
        // memory is (narrowToAddressType()); the result is written zero-extended, as an access that takes it
        // for its address relies on (accessMemory()): memory.grow's -1 is all ones of the address type.
        auto const grown =
            _context.store.growMemory(address, narrowToAddressType(state.fp[deltaSlot], addressType))
                .value_or(RefusedGrowth);
        state.fp[resultSlot] = narrowToAddressType(grown, addressType);
        // Whatever grew, memory 0 may be the memory that did, under another index too.
        refreshMemory0(state);
        return Flow::Continue;
    }

    /// The current frame's instance, as the store holds it: what a drop changes.
    [[nodiscard]] ModuleInstance& currentInstance() noexcept
    {
        return _context.store.moduleInstance(_storage->frames.back().instanceAddress);
    }

  private:
    /// The invocation as a debugger sees it: an object apart, so that an invocation of production code pays
    /// for none of it.
    class DebuggedInvocation final: public runtime::IDebuggedInvocation
    {
      public:
        /// @param invocation The invocation; must outlive this.
        explicit DebuggedInvocation(Invocation const& invocation) noexcept: _invocation { invocation } {}

        [[nodiscard]] uint32_t frameCount() const noexcept override
        {
            // At most StoreLimits::maxCallDepth, a uint32_t.
            return static_cast<uint32_t>(_invocation._storage->frames.size());
        }

        [[nodiscard]] runtime::DebugPosition position(uint32_t frame) const override
        {
            auto const index = indexOf(frame);
            auto& frames = _invocation._storage->frames;
            auto const& record = frames.at(index);
            auto const* const stop =
                frame == 0 ? newestStop(record) : stopBeforeCall(record, frames.at(index + 1).returnPc);
            // The stop's one immediate, after its header word: it has no slots.
            static_assert(operationRow(OperationId::DebugStop).slots == 0);
            return { .instance = record.instanceAddress,
                     .codeIndex = record.function->codeIndex,
                     .instruction = firstIndexOf(stop[1]) };
        }

        [[nodiscard]] std::optional<runtime::TagAddr> thrownTag() const override
        {
            auto const& frame = _invocation._storage->frames.back();
            auto const& instruction = sourceOf(frame).body[position(0).instruction];
            if (instruction.opcode == binary::Opcode::Throw)
                return frame.instance->tags[instruction.a];
            if (instruction.opcode != binary::Opcode::ThrowRef)
                return std::nullopt;
            // The operation follows its stop at once, as the stop left the reference in a slot of its own
            // (SiteRecord::operands), and names that slot in the low half of the word after its header.
            auto const* const operation = newestStop(frame) + operationRow(OperationId::DebugStop).words;
            auto const slots = std::span<Slot const, 2> { frame.fp + firstIndexOf(operation[1]), 2 };
            if (isNullReference(slots[0]))
                return std::nullopt;
            return _invocation._context.store.exception(loadReference(slots).address).tag;
        }

        void readLocals(uint32_t frame, std::vector<Value>& into) const override
        {
            auto const& record = _invocation._storage->frames.at(indexOf(frame));
            auto const& source = sourceOf(record);
            into.clear();
            auto const* slots =
                appendValues(record.instance->module->funcType(source.typeIndex).params, record.fp, into);
            for (auto const& run: source.locals)
                for ([[maybe_unused]] auto const local: std::views::iota(uint32_t { 0 }, run.count))
                    slots = appendValues(std::span { &run.type, 1 }, slots, into);
        }

        [[nodiscard]] bool hasOperands(uint32_t frame) const override
        {
            // Whether the frame is one is checked for either answer.
            return indexOf(frame) + 1 != _invocation._storage->frames.size()
                   || _invocation._newestSite.at != NewestFrameAt::Trapped;
        }

        void readOperands(uint32_t frame, std::vector<Value>& into) const override
        {
            Require(hasOperands(frame));
            auto const index = indexOf(frame);
            auto const& record = _invocation._storage->frames.at(index);
            auto const& function = *record.function;
            // The tree names the top first.
            auto nodes = std::vector<OperandNode const*> {};
            auto node = _invocation.siteOf(index).operands;
            while (node != NoNode)
            {
                nodes.push_back(&function.operands[node]);
                node = nodes.back()->parent;
            }
            into.clear();
            for (auto const* const operand: nodes | std::views::reverse)
                appendOperands(record, *operand, into);
        }

        void writeLocal(uint32_t frame, uint32_t local, Value const& value) override
        {
            storeValue(value, slotsOfLocal(_invocation._storage->frames.at(indexOf(frame)), local));
        }

      private:
        /// The place of frame @p frame, which must be one (checked), from the oldest.
        [[nodiscard]] std::size_t indexOf(uint32_t frame) const
        {
            Require(frame < frameCount());
            return _invocation._storage->frames.size() - 1 - frame;
        }

        /// The slots of the local @p local of @p frame, which its function must have (checked).
        [[nodiscard]] static std::span<Slot> slotsOfLocal(Frame const& frame, uint32_t local)
        {
            auto const widthOf = [](binary::ValueType const& type) {
                return std::size_t { slotWidth(slotClassOf(type)) };
            };
            auto const& source = sourceOf(frame);
            auto const params = std::span { frame.instance->module->funcType(source.typeIndex).params };
            Require(local < params.size() + source.localCount);
            auto* first = frame.fp;
            for (auto const& type: params.first(std::min(params.size(), std::size_t { local })))
                first += widthOf(type);
            if (local < params.size())
                return { first, widthOf(params[local]) };
            auto const declared = local - static_cast<uint32_t>(params.size());
            auto before = declared;
            for (auto const& run: source.locals)
            {
                auto const passed = std::min(before, run.count);
                first += passed * widthOf(run.type);
                before -= passed;
            }
            return { first, widthOf(binary::localType(source, declared).value()) };
        }

        /// Appends the values of the operand stack entry @p node of @p frame, which debug code keeps in slots
        /// of its own (SiteRecord::operands), to @p into, the lowest first.
        static void appendOperands(Frame const& frame, OperandNode const& node, std::vector<Value>& into)
        {
            Require(node.kind != OperandNodeKind::Local && node.kind != OperandNodeKind::Constant);
            auto const* const slots = frame.fp + node.source;
            if (node.kind == OperandNodeKind::Slot)
            {
                auto const type =
                    binary::ValueType { .kind = static_cast<binary::ValueKind>(node.typeOrSignature) };
                appendValues(std::span { &type, 1 }, slots, into);
                return;
            }
            auto const& signature = frame.instance->module->funcType(node.typeOrSignature);
            auto const& types = node.kind == OperandNodeKind::Results ? signature.results : signature.params;
            appendValues(std::span { types }.first(node.count), slots, into);
        }

        /// The debug stop the newest frame, @p frame, stands at: the last one the invocation came past, but
        /// where a host function's tail call left the frame (tailCall()), as that stop is then the function's
        /// that is gone. Read while the invocation is stopped, in a host function or trapped, each of which
        /// says where the frame is as it begins (_newestSite), so an earlier tail call's is never read here.
        [[nodiscard]] Word const* newestStop(Frame const& frame) const
        {
            auto const& site = _invocation._newestSite;
            return site.at == NewestFrameAt::CallBefore
                       ? stopBeforeCall(frame, frame.function->code.data() + site.offset)
                       : _invocation._context.lastStop;
        }

        /// The debug stop before the call @p frame is in, whose callee returns to @p returnPc: the last site
        /// before the call's own, as a stop comes before every instruction and is a site.
        [[nodiscard]] static Word const* stopBeforeCall(Frame const& frame, Word const* returnPc)
        {
            auto const* const code = frame.function->code.data();
            auto const& call = siteBefore(*frame.function, static_cast<std::size_t>(returnPc - code));
            return code + siteBefore(*frame.function, call.codeOffset).codeOffset;
        }

        Invocation const& _invocation;
    };

    /// The callee of a function address: a host function, or a module function and its code. Out of line
    /// where a call resolves it (an import, a table element, a reference), whose paths the Spectre check
    /// traces within its budget; inline at the entry (entryCalleeAt()).
    [[nodiscard]] Callee calleeAt(FuncAddr address) const { return entryCalleeAt(address); }

    /// calleeAt(), inline: out of line, the callee comes back through memory, on every entry.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Callee entryCalleeAt(FuncAddr address) const
    {
        auto const& function = _context.store.function(address);
        if (function.isHost())
            return Callee { .host = &function };
        auto const& instance = _context.store.moduleInstance(function.moduleInstance);
        auto const bodies = loweredModuleOf(instance, _interpreter->_codeKind).bodies(_bodySet);
        return Callee { .instance = &instance,
                        .instanceAddress = function.moduleInstance,
                        .bodies = bodies.data(),
                        .function = bodies[function.codeIndex] };
    }

    /// The callee @p site names in the current frame through the store: an import, a table element or a
    /// reference; a table element and a reference are checked as the reference interpreter checks them, in
    /// its order. Precondition: @p site's callee is not CalleeKind::Internal, which call() builds itself.
    /// @return The callee, or the trap: UndefinedElement and UninitializedElement naming the element,
    ///         IndirectCallTypeMismatch, or NullFunctionReference.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY std::expected<Callee, Trap> resolve(State const& state,
                                                                               CallSite const& site) const
    {
        auto const& instance = *_storage->frames.back().instance;
        switch (site.callee)
        {
            case CalleeKind::Import: return calleeAt(instance.functions[site.index]);
            case CalleeKind::Table: {
                auto const& table = _context.store.table(instance.tables[site.table]);
                // A table of i32 addresses reads its index as 32 bits, whatever the slot's high bits hold.
                auto const index =
                    narrowToAddressType(state.fp[site.operandSlot], table.type.limits.addressType);
                // Spectre: the element is read at the masked index (elementChecked()), not at the guest's,
                // and here, not in a call of TableInstance::element(): scripts/check-spectre-select.py proves
                // the mask reaches the read by tracing it within this code.
                auto const checked = elementChecked(index, table.size());
                if (!checked)
                    return std::unexpected { Trap { TrapCode::UndefinedElement,
                                                    std::bit_cast<int64_t>(index) } };
                auto const element = table.slots()[*checked].ref();
                if (element.kind == runtime::RefKind::Null)
                    return std::unexpected { Trap { TrapCode::UninitializedElement,
                                                    std::bit_cast<int64_t>(index) } };
                // The function's type is the instruction's (the fast path, TypeId equality), or declared
                // below it (Wasm 3.0), which the display decides (D11); a call of the very type never reads
                // it.
                auto const actual = _context.store.function(element.address).typeId;
                auto const required = instance.types[site.index];
                if (actual != required && !runtime::isSubtypeByDisplay(_context.displays, actual, required))
                    return std::unexpected { Trap { TrapCode::IndirectCallTypeMismatch } };
                return calleeAt(element.address);
            }
            // call() builds an internal callee itself, and resolves only the others here.
            case CalleeKind::Internal: // uncovered(internal-callee-resolved)
            case CalleeKind::Reference: break;
        }
        // A reference's slots are its tag word, then its address (storeValue()).
        if (isNullReference(state.fp[site.operandSlot]))
            return std::unexpected { Trap { TrapCode::NullFunctionReference } };
        auto const address = static_cast<FuncAddr>(state.fp[site.operandSlot + 1]);
        // No type check: validation typed the reference (ref null $t), and every reference from a host is
        // checked against its type, so the function's type is $t or declared below it (Wasm 3.0's call_ref
        // has no dynamic check; its type need not equal $t).
        return calleeAt(address);
    }

    /// Enters the Wasm frame of @p callee: the one routine every Wasm frame goes through, right after the
    /// FunctionEntry poll its caller took (a call polls before it tells a host callee from a Wasm one). It
    /// checks StoreLimits::maxCallDepth (one count over every invocation in progress), then charges the
    /// frame's static cost (Store::chargeFrame()), which leaveFrame() or ~Invocation() gives back; only then
    /// does it place the frame's slots and initialize its declared locals, so a frame refused at its entry
    /// allocates nothing.
    /// @param callee The module function.
    /// @param arguments Its arguments, in consecutive slots of @p argumentsChunk; null for the invocation's
    ///        own function, whose arguments the caller stores into the frame.
    /// @param argumentsChunk The chunk of @p arguments; NoChunk for the invocation's own function.
    /// @param target The chunk the frame takes where it does not fit after its arguments (place()).
    /// @param returnPc Where the caller goes on; null for the invocation's own function.
    /// @param resultsAt Where its results go when it returns: to @p results, or to its own first slot.
    /// @param results Its caller's slots its results go to (FrameResults::ToCaller); null otherwise.
    /// @return The frame's first slot; or Trap{CallStackExhausted}, past the depth or the stack budget.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY std::expected<Slot*, Trap> enterFrame(Callee const& callee,
                                                                                 Slot* arguments,
                                                                                 std::size_t argumentsChunk,
                                                                                 std::size_t target,
                                                                                 Word const* returnPc,
                                                                                 FrameResults resultsAt,
                                                                                 Slot* results) noexcept
    {
        if (_interpreter->_depth >= _context.store.limits().maxCallDepth)
            return std::unexpected { Trap { TrapCode::CallStackExhausted } };
        auto const& function = *callee.function;
        if (auto const charged = _context.store.chargeFrame(function.frameCost); !charged)
            return std::unexpected { charged.error() };
        auto const [fp, chunk] = place(function, arguments, argumentsChunk, target);
        std::construct_at(_storage->frames.push(),
                          Frame { .function = &function,
                                  .bodies = callee.bodies,
                                  .instance = callee.instance,
                                  .instanceAddress = callee.instanceAddress,
                                  .fp = fp,
                                  .results = resultsAt == FrameResults::ToCaller ? results : fp,
                                  .returnPc = returnPc,
                                  .chunk = chunk });
        ++_interpreter->_depth;
        initializeLocals(function, fp);
        _context.instance = callee.instance;
        _context.code = function.code.data();
        return fp;
    }

    /// Copies a callee's @p count argument slots from @p arguments to @p destination. The invocation's own
    /// function has none to copy: its arguments (@p arguments null) are stored into its frame afterwards.
    ISOLINE_INTERPRETER_BODY static void copyArguments(Slot const* arguments,
                                                       std::size_t count,
                                                       Slot* destination) noexcept
    {
        if (arguments == nullptr)
            return;
        moveSlots(destination, arguments, count);
    }

    /// Where the frame of @p function goes, its arguments at @p arguments in @p argumentsChunk: there, where
    /// the whole frame fits in the chunk; else at the start of chunk @p target, which is reused where it is
    /// large enough and replaced (every chunk after it freed) where it is not, the arguments copied there
    /// first. A new chunk holds the frame's slots, and at least chunkSlotsAt(@p target).
    /// @param target The chunk after the arguments' (a call), or theirs where no other frame is left in it
    ///        (a tail call), or 0 for the invocation's own function.
    /// @return The frame's first slot, and its chunk.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY std::pair<Slot*, std::size_t> place(
        LoweredFunction const& function,
        Slot* arguments,
        std::size_t argumentsChunk,
        std::size_t target) noexcept
    {
        if (argumentsChunk != NoChunk)
        {
            auto const& chunk = _storage->chunks[argumentsChunk];
            auto const offset = static_cast<uint64_t>(arguments - chunk.slots());
            if (chunk.count() - offset >= function.frameSlots)
                return { arguments, argumentsChunk };
        }
        auto const needed = slotsNeeded(function, target);
        if (target < _storage->chunks.size() && _storage->chunks[target].count() >= needed
            && !isOversized(_storage->chunks[target].count(), needed))
        {
            // Only a call reuses a chunk: its arguments are in the chunk before, and a tail callee alone in a
            // chunk large enough fits after its arguments, at the chunk's start, already.
            auto* const fp = _storage->chunks[target].slots();
            copyArguments(arguments, function.paramSlots, fp);
            return { fp, target };
        }
        return placeInNewChunk(function, arguments, argumentsChunk, target, needed);
    }

    /// place() where no chunk holds the frame: chunk @p target is replaced by one of @p needed slots, every
    /// chunk after it freed. Out of line, as the frames of most calls fit where they are: inline, its
    /// allocation's and its list's code took registers every call and entry saved.
    /// @return The frame's first slot, and its chunk.
    [[nodiscard]] ISOLINE_INTERPRETER_COLD std::pair<Slot*, std::size_t> placeInNewChunk(
        LoweredFunction const& function,
        Slot* arguments,
        std::size_t argumentsChunk,
        std::size_t target,
        uint64_t needed) noexcept
    {
        // No chunk after the arguments' holds an active frame, so they go before the new one is allocated:
        // only a tail callee's arguments may be in the chunk it replaces, which is freed once they are
        // copied.
        auto const keep = argumentsChunk == target ? target + 1 : target;
        while (_storage->chunks.size() > keep)
            _storage->chunks.pop_back();
        auto replacement = SlotChunk { _interpreter->_slotMemory, needed };
        copyArguments(arguments, function.paramSlots, replacement.slots());
        while (_storage->chunks.size() > target)
            _storage->chunks.pop_back();
        _storage->chunks.push_back(std::move(replacement));
        runtime::dropSpareCapacity(_storage->chunks);
        return { _storage->chunks.back().slots(), target };
    }

    /// The slots chunk @p target needs for @p function's frame at its start.
    [[nodiscard]] uint64_t slotsNeeded(LoweredFunction const& function, std::size_t target) const noexcept
    {
        return std::max(chunkSlotsAt(target), uint64_t { function.frameSlots });
    }

    /// Whether a chunk of @p count slots is too large to keep for a first frame that needs @p needed: more
    /// than twice as large, so that frames of about one size do not replace each other's chunks.
    [[nodiscard]] static bool isOversized(uint64_t count, uint64_t needed) noexcept
    {
        return count > 2 * needed;
    }

    /// Frees the slot chunks, but for a next one of at most SpareChunkSlots, and the blocks of frame records
    /// no active frame is in. Before the invocation goes away from its code to where other guest code of the
    /// store may run (a host call, a wait, a debugger's stop): their charge was given back, so the stack
    /// budget would not count them while others spend it. The chunks are compared by address, as their count
    /// takes a division.
    ISOLINE_INTERPRETER_BODY void trimStorage() noexcept
    {
        auto const used = _storage->frames.empty() ? std::size_t { 1 } : _storage->frames.back().chunk + 1;
        auto const* const next = _storage->chunks.data() + used;
        auto const* const end = std::to_address(_storage->chunks.end());
        if (next != end && (next + 1 != end || next->count() > SpareChunkSlots))
            freeChunksFrom(used);
        _storage->frames.trim();
    }

    /// Frees the chunks from @p first, which exists, but for that one where it holds at most SpareChunkSlots.
    ISOLINE_INTERPRETER_COLD void freeChunksFrom(std::size_t first) noexcept
    {
        auto const keep = first + (_storage->chunks[first].count() <= SpareChunkSlots ? 1 : 0);
        while (_storage->chunks.size() > keep)
            _storage->chunks.pop_back();
        runtime::dropSpareCapacity(_storage->chunks);
    }

    /// Makes the host-call buffer @p buffer hold @p count values, and keep room for few more. One of that
    /// size already stays as it is, as it was made by this.
    ISOLINE_INTERPRETER_BODY static void sizeHostBuffer(std::vector<Value>& buffer,
                                                        std::size_t count) noexcept
    {
        if (buffer.size() == count)
            return;
        buffer.resize(count);
        runtime::dropSpareCapacity(buffer);
    }

    /// Frees what the host-call buffers keep for the next host call, but for runtime::SpareListCapacity
    /// values each: the last call's charge (hostFrameCost()), which counted them, was given back.
    void trimHostBuffers() noexcept
    {
        sizeHostBuffer(_storage->hostArguments, 0);
        sizeHostBuffer(_storage->hostResults, 0);
    }

    /// The slots a new chunk @p index holds at least: FirstChunkSlots for an invocation's first, twice the
    /// chunk before for every later one, up to MaximumGrownChunkSlots. So an invocation that calls little
    /// (a host re-entry, say) holds a small chunk, and one that recurses deep grows to large ones quickly.
    [[nodiscard]] uint64_t chunkSlotsAt(std::size_t index) const noexcept
    {
        if (index == 0)
            return FirstChunkSlots;
        return std::min(MaximumGrownChunkSlots, 2 * _storage->chunks[index - 1].count());
    }

    /// Sets @p function's declared locals to their defaults: a Zero run's slots to zero, a Null run's
    /// pairs to the null of its heap, a bottom (nullSlots()).
    ISOLINE_INTERPRETER_BODY static void initializeLocals(LoweredFunction const& function, Slot* fp)
    {
        for (auto const& run: function.localInit)
        {
            auto const slots = std::span { fp + run.slotBase, run.slotCount };
            switch (run.kind)
            {
                case LocalInit::Zero: zeroSlots(slots); break;
                case LocalInit::Null: fillPairs(slots, nullSlots(run.heap)); break;
            }
        }
    }

    /// Ends the current frame: gives back its depth and its stack charge.
    ISOLINE_INTERPRETER_BODY void leaveFrame() noexcept
    {
        _context.store.releaseFrame(_storage->frames.back().function->frameCost);
        _storage->frames.pop();
        --_interpreter->_depth;
    }

    /// Goes on in the frame now current at @p returnPc, after the call that left it, whose registers held
    /// the memory 0 of @p from, current (switchMemory0()): memory 0 is the caller's again.
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow resumeCaller(State& state,
                                                             Word const* returnPc,
                                                             ModuleInstance const* from) noexcept
    {
        auto const& caller = _storage->frames.back();
        state.pc = returnPc;
        state.fp = caller.fp;
        _context.instance = caller.instance;
        _context.code = caller.function->code.data();
        switchMemory0(state, from);
        return Flow::Continue;
    }

    /// Reads memory 0 of the current frame's instance into the registers @p state: its bytes and size, or
    /// none where it has no memory or a shared one, whose every access lowering sends through the store
    /// (LoadShared, StoreShared), as its length is another agent's to change; and records the generation they
    /// are of. Inline: called out of line from a return's cross-instance path, it kept the return's own
    /// registers in the argument registers, which every return then saved and restored around the move of
    /// its results.
    ISOLINE_INTERPRETER_BODY void loadMemory0(State& state) noexcept
    {
        _context.memoryGeneration = _context.store.memoryGeneration();
        auto const& memories = _context.instance->memories;
        auto* const memory = memories.empty() ? nullptr : &_context.store.memory(memories.front());
        if (memory == nullptr || memory->shared())
        {
            state.memory0 = nullptr;
            state.memory0Size = 0;
            return;
        }
        auto const bytes = memory->unsharedBytes();
        state.memory0 = bytes.data();
        state.memory0Size = bytes.size();
    }

    /// Reads memory 0 into the registers @p state again where a memory grew since they were read
    /// (Store::memoryGeneration()), as code the executor does not see may have grown it: a host function, or
    /// a memory.grow of another index. Counted (Interpreter::memoryRefreshes()).
    void refreshMemory0(State& state) noexcept
    {
        if (_context.store.memoryGeneration() == _context.memoryGeneration)
            return;
        ++_interpreter->_memoryRefreshes;
        loadMemory0(state);
    }

    /// Makes the registers @p state hold the current frame's memory 0, where they held @p from's: read
    /// afresh where the frame is another instance's (a call into, or a return from, another instance),
    /// refreshed where it is the same instance's.
    void enterMemory0(State& state, ModuleInstance const* from) noexcept
    {
        if (_context.instance != from)
            loadMemory0(state);
        else
            refreshMemory0(state);
    }

    /// Makes the registers @p state hold the current frame's memory 0, where they held @p from's, current:
    /// read afresh where the frame is another instance's, and kept where it is the same instance's. Current,
    /// because every memory.grow, host call and change of instance since they were read read them again, so
    /// a Wasm call's entry and its return, which only Wasm code ran before, check no generation.
    ISOLINE_INTERPRETER_BODY void switchMemory0(State& state, ModuleInstance const* from) noexcept
    {
        if (_context.instance != from)
            loadMemory0(state);
    }

    /// tailCall() of the host function @p host, which runs once the current frame ended, and whose results
    /// are the frame's. A function of its own, and called before tailCall() does anything: what it keeps
    /// across the host's call would else cost a register, or a spill, in every tail call of a module's
    /// function, which loops are made of.
    /// @param state The registers.
    /// @param host The callee.
    /// @param arguments The arguments, in the current frame's slots.
    /// @return Flow::Continue in the frame's caller, or how execution stops.
    [[nodiscard]] ISOLINE_INTERPRETER_APART Flow tailCallHost(State& state,
                                                              FunctionInstance const& host,
                                                              Slot* arguments) noexcept
    {
        auto const ending = _storage->frames.back();
        leaveFrame();
        if (auto const polled = _context.gate.poll(PollSite::FunctionEntry, state.stepsLeft); !polled)
            return leaveAtCall(state, ending.returnPc, Abrupt { polled.error() });
        // A host callee is called by the instance whose frame it replaces; a sweep meanwhile reads the
        // frame left newest at the call the ending frame was to return after.
        if (!_storage->frames.empty())
            _newestSite =
                NewestFrameSite { .at = NewestFrameAt::CallBefore,
                                  .offset = static_cast<std::size_t>(
                                      ending.returnPc - _storage->frames.back().function->code.data()) };
        if (auto const called =
                callHost(state.stepsLeft, host, ending.instanceAddress, arguments, ending.results);
            !called)
        {
            // The tail-calling frame is gone: an exception the host threw goes on in its caller, from the
            // call it went on after, or ends the invocation where there is none.
            auto const* thrown = std::get_if<runtime::Thrown>(&called.error());
            if (thrown == nullptr || _storage->frames.empty())
                return leaveAtCall(state, ending.returnPc, called.error());
            auto const& caller = *_storage->frames.back().function;
            return unwind(state,
                          thrown->exception,
                          siteBefore(caller, static_cast<std::size_t>(ending.returnPc - caller.code.data())),
                          _storage->frames.size() + 1);
        }
        if (_storage->frames.empty())
            return leaveReturning(_context, state.stepsLeft, _storage->chunks.front().slots());
        // The host may have grown a memory, directly or through a guest it invoked.
        refreshMemory0(state);
        return resumeCaller(state, ending.returnPc, ending.instance);
    }

    /// Whether the frame of @p function fits at @p slot, in the newest frame's chunk.
    [[nodiscard]] bool fitsAt(Slot const* slot, LoweredFunction const& function) const noexcept
    {
        auto const& chunk = _storage->chunks[_storage->frames.back().chunk];
        return chunk.count() - static_cast<uint64_t>(slot - chunk.slots()) >= function.frameSlots;
    }

    /// Tail-calls @p callee, whose arguments are at @p arguments: the current frame ends first, its charge
    /// given back, and the callee enters in its place. A Wasm callee's frame replaces it, at its first slot,
    /// so neither the depth nor the slots grow; a host callee runs, and its results are the frame's.
    [[nodiscard]] Flow tailCall(State& state, Callee callee, Slot* arguments) noexcept
    {
        auto const ending = _storage->frames.back();
        if (callee.host != nullptr)
            return tailCallHost(state, *callee.host, arguments);
        moveSlots(ending.fp, arguments, callee.function->paramSlots);
        leaveFrame();
        if (auto const polled = _context.gate.poll(PollSite::FunctionEntry, state.stepsLeft); !polled)
            return leaveAtCall(state, ending.returnPc, Abrupt { polled.error() });
        // Where no other frame is left in the ending frame's chunk, the callee takes that chunk, replacing it
        // where it is too small: a chain of ever larger tail-called frames holds one chunk, not one each.
        auto const alone = _storage->frames.empty() || _storage->frames.back().chunk != ending.chunk;
        auto const target = alone ? ending.chunk : ending.chunk + 1;
        // It goes back to its caller's chunk where it fits there, as a callee called from there does: every
        // chunk but the last is then one the next chunk's first frame did not fit in, which bounds them.
        auto const back = alone && !_storage->frames.empty() && fitsAt(ending.results, *callee.function);
        auto* placedArguments = ending.fp;
        if (back)
        {
            moveSlots(ending.results, ending.fp, callee.function->paramSlots);
            placedArguments = ending.results;
        }
        else if (alone)
        {
            // In a chunk far larger than it needs, it gets one of its size: its small charge would otherwise
            // hold the ended frame's slots. Here, not in place(), whose first test every call takes; so this
            // chunk alone may be replaced for a frame that is then refused.
            auto const needed = slotsNeeded(*callee.function, target);
            if (isOversized(_storage->chunks[target].count(), needed)) [[unlikely]]
                placedArguments =
                    placeInNewChunk(*callee.function, ending.fp, ending.chunk, target, needed).first;
        }
        // The invocation's own frame keeps its results in its own slots, which the replaced chunk may hold:
        // its callee's go to the callee's own first slot, wherever that lands. Any other frame's go to its
        // caller's arguments, in a chunk below, which no tail call replaces.
        auto const resultsAt = _storage->frames.empty() ? FrameResults::InOwnSlots : FrameResults::ToCaller;
        auto const entered = enterFrame(callee,
                                        placedArguments,
                                        back ? _storage->frames.back().chunk : ending.chunk,
                                        target,
                                        ending.returnPc,
                                        resultsAt,
                                        ending.results);
        if (!entered)
            return leaveAtCall(state, ending.returnPc, Abrupt { entered.error() });
        state.pc = callee.function->code.data();
        state.fp = *entered;
        switchMemory0(state, ending.instance);
        return Flow::Continue;
    }

    /// Runs the host function @p function, its arguments in slots from @p arguments, its results to slots
    /// from @p results, through runtime::callHostFunction(), @p caller its caller: the countdown committed
    /// before, since the host frame charges, polls and may invoke the guest through the store, and reloaded
    /// after.
    /// @return Nothing, or how the call ended abruptly.
    [[nodiscard]] std::expected<void, Abrupt> callHost(uint64_t& stepsLeft,
                                                       FunctionInstance const& function,
                                                       uint32_t caller,
                                                       Slot const* arguments,
                                                       Slot* results) noexcept
    {
        auto const& type = _context.store.type(function.typeId);
        sizeHostBuffer(_storage->hostArguments, type.params.size());
        sizeHostBuffer(_storage->hostResults, type.results.size());
        loadValues(type.params, arguments, _storage->hostArguments);
        trimStorage();
        if (_storage->frames.empty())
            results = resultsWithoutFrame(type.results.size());
        _context.gate.commit(stepsLeft);
        auto const done = runtime::callHostFunction(
            _context.store, *_interpreter, function, caller, _storage->hostArguments, _storage->hostResults);
        stepsLeft = _context.gate.reload();
        // The host, or a guest it invoked, may have allocated or collected: the heap may be elsewhere now.
        reloadHeap(_context);
        if (!done)
            return done;
        storeValues(type.results, _storage->hostResults, results);
        return {};
    }

    /// Where the @p count results of a host function go that the invocation's last frame tail-called: the
    /// start of the first chunk, as the frame's own would, which is replaced where it is far larger than they
    /// need.
    [[nodiscard]] Slot* resultsWithoutFrame(std::size_t count) noexcept
    {
        auto const needed = std::max(FirstChunkSlots, uint64_t { 2 } * count);
        if (isOversized(_storage->chunks.front().count(), needed))
        {
            _storage->chunks.clear();
            _storage->chunks.emplace_back(_interpreter->_slotMemory, needed);
        }
        return _storage->chunks.front().slots();
    }

    /// Leaves with @p abrupt where the frame it arose in is gone: the newest left stands at the call that
    /// frame was to return after, to @p returnPc, which debug code notes for its debugger (standAt()).
    [[nodiscard]] ISOLINE_INTERPRETER_COLD Flow leaveAtCall(State const& state,
                                                            Word const* returnPc,
                                                            Abrupt const& abrupt) noexcept
    {
        if (!_storage->frames.empty())
        {
            auto const& caller = *_storage->frames.back().function;
            standAt(siteBefore(caller, static_cast<std::size_t>(returnPc - caller.code.data())),
                    OperandsLeft::Intact);
        }
        return leaveAbruptly(_context, state.stepsLeft, abrupt);
    }

    /// leaveTrapped() by @p trap, which arose with the newest frame at the call or throw @p site, and left
    /// @p operands of its operands (standAt()).
    [[nodiscard]] ISOLINE_INTERPRETER_COLD Flow leaveTrappedAt(State const& state,
                                                               SiteRecord const& site,
                                                               OperandsLeft operands,
                                                               Trap trap) noexcept
    {
        standAt(site, operands);
        return leaveTrapped(_context, state.stepsLeft, trap);
    }

    /// Notes that the newest frame stands at its call or throw @p site, where the debug stop the invocation
    /// came past last (Context::lastStop) is of a frame that is gone: as if it had come past that call's stop
    /// last. Its operands below the call's arguments, where @p operands left them, are the debugger's to
    /// read, and so roots. Nothing in an invocation without a debugger, whose code may have no stops.
    void standAt(SiteRecord const& site, OperandsLeft operands) noexcept
    {
        if (_context.debugged == nullptr)
            return;
        auto const& function = *_storage->frames.back().function;
        // A stop comes before every instruction, and is a site.
        _context.lastStop = function.code.data() + siteBefore(function, site.codeOffset).codeOffset;
        // reportTrap() comes next, and notes the frame as Trapped otherwise.
        _newestSite = operands == OperandsLeft::Intact
                          ? NewestFrameSite { .at = NewestFrameAt::CalleeGone, .offset = site.codeOffset }
                          : NewestFrameSite { .at = NewestFrameAt::Trapped };
    }

    // --- Exceptions ---

    /// Unwinds @p exception from @p site of the current frame, frame by frame, as the reference interpreter
    /// does, in a loop: the labels of a frame from its site out, the try_tables among them found through
    /// their parent links, and the clauses of each until one catches; then the frame itself, ended, and its
    /// caller's labels from its call's site. Every label, every clause tried and every frame left counts an
    /// item, the count starting at this throw, and a poll at runtime::PollSite::Unwind comes at every
    /// runtime::UnwindPollItems of them, in their order: runtime::UnwindItems, the count the compiled
    /// unwinder shares.
    /// @param throwing How many frames stood as the instruction that throws began: more than now where it was
    ///        a tail call.
    /// @return The registers where the catching clause goes on; or how execution stops: a poll's trap, or the
    ///         exception, uncaught by every frame of the invocation (runtime::Thrown).
    [[nodiscard]] Flow unwind(State& state,
                              ExnAddr exception,
                              SiteRecord const& site,
                              std::size_t throwing) noexcept
    {
        auto const tag = _context.store.exception(exception).tag;
        // The instance whose memory 0 the registers hold, which the catching frame's replaces.
        auto const* const from = _context.instance;
        auto items = runtime::UnwindItems { _context.gate };
        auto const pass = [&](uint64_t count) noexcept {
            return items.pass(count, state.stepsLeft);
        };
        // What a poll's trap leaves of the newest frame's operands: those of the throwing instruction's own
        // frame are the instruction's.
        auto const operandsLeft = [&]() noexcept {
            return _storage->frames.size() < throwing ? OperandsLeft::Intact : OperandsLeft::Unknown;
        };
        auto const* current = &site;
        while (true)
        {
            auto const& frame = _storage->frames.back();
            auto const& function = *frame.function;
            auto depth = current->labelDepth;
            auto handler = current->innermostHandler;
            while (handler != NoHandler)
            {
                auto const& record = function.handlers[handler];
                // The labels out to the try_table's, its own included.
                if (auto const passing = pass(depth - record.labelDepth + 1); !passing)
                    return leaveTrappedAt(state, *current, operandsLeft(), passing.error());
                auto const clauses =
                    std::span { function.catches }.subspan(record.clausesBegin, record.clausesCount);
                for (auto const& clause: clauses)
                {
                    if (auto const passing = pass(1); !passing)
                        return leaveTrappedAt(state, *current, operandsLeft(), passing.error());
                    if (!binary::catchesByTag(clause.kind) || frame.instance->tags[clause.tag] == tag)
                        return takeCatch(state, clause, *current, exception, from);
                }
                depth = record.labelDepth - 1;
                handler = record.parent;
            }
            // The rest of its labels, then the frame, which ends.
            if (auto const passing = pass(uint64_t { depth } + 1); !passing)
                return leaveTrappedAt(state, *current, operandsLeft(), passing.error());
            // Alone, not with a copy of the frame, which a deep unwind would pay for at each.
            auto const* const returnPc = frame.returnPc;
            leaveFrame();
            if (_storage->frames.empty())
                return leaveAbruptly(
                    _context, state.stepsLeft, Abrupt { runtime::Thrown { .exception = exception } });
            auto const& caller = *_storage->frames.back().function;
            current = &siteBefore(caller, static_cast<std::size_t>(returnPc - caller.code.data()));
        }
    }

    /// Takes @p clause of the current frame, at its call or throw @p site, for @p exception: hands its label
    /// the payload and the exnref the clause's kind gives it, in the label's slots, makes the registers the
    /// frame's, memory 0 included where the registers held @p from's, and goes on at the label (polling first
    /// for a loop's) or returns.
    [[nodiscard]] Flow takeCatch(State& state,
                                 CatchRecord const& clause,
                                 SiteRecord const& site,
                                 ExnAddr exception,
                                 ModuleInstance const* from) noexcept
    {
        auto const& frame = _storage->frames.back();
        auto* slots = frame.fp + clause.resultSlot;
        if (binary::catchesByTag(clause.kind))
        {
            auto const& caught = _context.store.exception(exception);
            slots = storeValues(
                _context.store.type(_context.store.tag(caught.tag).typeId).params, caught.payload, slots);
        }
        if (binary::handsReference(clause.kind))
            storeReference(runtime::Ref { .kind = runtime::RefKind::Exn,
                                          .heap = { .kind = binary::AbstractHeapType::Exn },
                                          .address = exception },
                           std::span<Slot, 2> { slots, 2 });
        state.fp = frame.fp;
        _context.instance = frame.instance;
        _context.code = frame.function->code.data();
        enterMemory0(state, from);
        if (clause.continuation == CatchContinuation::Return)
            return returnFrom(state, clause.resultSlot);
        if (clause.poll == LoopPoll::Yes)
        {
            if (auto const polled = _context.gate.poll(PollSite::LoopBackEdge, state.stepsLeft); !polled)
                return leaveTrappedAt(state, site, OperandsLeft::Unknown, polled.error());
        }
        state.pc = _context.code + clause.target;
        return Flow::Continue;
    }

    // --- Exception roots ---

    /// The site the newest frame, which runs @p function, is at (_newestSite): before the call at its offset,
    /// or at its offset; one without operands where the frame trapped.
    [[nodiscard]] SiteRecord const& newestSiteOf(LoweredFunction const& function) const
    {
        static constexpr auto WithoutOperands = SiteRecord {};
        if (_newestSite.at == NewestFrameAt::Trapped)
            return WithoutOperands;
        return _newestSite.at == NewestFrameAt::CallBefore ? siteBefore(function, _newestSite.offset)
                                                           : siteAt(function, _newestSite.offset);
    }

    /// The site the frame @p index from the oldest is at: the newest where the invocation went away from its
    /// code (_newestSite: the throw being allocated, or the host function's call), every other at the call
    /// its callee returns after.
    [[nodiscard]] SiteRecord const& siteOf(std::size_t index) const
    {
        auto const& function = *_storage->frames.at(index).function;
        return index + 1 == _storage->frames.size()
                   ? newestSiteOf(function)
                   : siteBefore(function,
                                static_cast<std::size_t>(_storage->frames.at(index + 1).returnPc
                                                         - function.code.data()));
    }

    /// Calls @p visit with every frame, the oldest first, and the site it is at (siteOf()), up to the first
    /// that answers Stop.
    /// @return Stop once a visit answered Stop.
    template <typename Visit>
    [[nodiscard]] garbagecollection::RootWalk forEachFrameSite(Visit const& visit) const
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, _storage->frames.size()))
        {
            if (visit(_storage->frames.at(index), siteOf(index)) == garbagecollection::RootWalk::Stop)
                return garbagecollection::RootWalk::Stop;
        }
        return garbagecollection::RootWalk::Continue;
    }

    /// The module function @p frame runs, as its module declares it.
    [[nodiscard]] static binary::Function const& sourceOf(Frame const& frame)
    {
        return frame.instance->module->code[frame.function->codeIndex];
    }

    /// Visits the locals of @p frame, the params first (visitRoots()).
    /// @return Stop once a visit answered Stop.
    [[nodiscard]] static garbagecollection::RootWalk visitLocals(Frame const& frame,
                                                                 garbagecollection::RootVisitor& visitor)
    {
        auto const& source = sourceOf(frame);
        auto* slots = frame.fp;
        if (visitValues(frame.instance->module->funcType(source.typeIndex).params, slots, visitor)
            == garbagecollection::RootWalk::Stop)
            return garbagecollection::RootWalk::Stop;
        for (auto const& run: source.locals)
        {
            auto const width = slotWidth(slotClassOf(run.type));
            if (run.type.kind != binary::ValueKind::Ref)
            {
                // A run of numbers or vectors: counted whole, none read.
                if (visitor.visitOpaque(run.count) == garbagecollection::RootWalk::Stop)
                    return garbagecollection::RootWalk::Stop;
                slots += std::size_t { run.count } * width;
                continue;
            }
            for ([[maybe_unused]] auto const local: std::views::iota(uint32_t { 0 }, run.count))
            {
                if (visitor.visit(garbagecollection::RootEncoding::SlotPair, slots)
                    == garbagecollection::RootWalk::Stop)
                    return garbagecollection::RootWalk::Stop;
                slots += width;
            }
        }
        return garbagecollection::RootWalk::Continue;
    }

    /// Visits a value of @p type in @p slots: in its slots where it is a reference, counted where it is not.
    /// @return Stop once the visit answered Stop.
    [[nodiscard]] static garbagecollection::RootWalk visitValue(binary::ValueType type,
                                                                Slot* slots,
                                                                garbagecollection::RootVisitor& visitor)
    {
        return type.kind == binary::ValueKind::Ref
                   ? visitor.visit(garbagecollection::RootEncoding::SlotPair, slots)
                   : visitor.visitOpaque(1);
    }

    /// Visits the values of @p types in consecutive slots from @p slots, as visitValue() does each, and
    /// advances @p slots past the last visited.
    /// @return Stop once a visit answered Stop.
    [[nodiscard]] static garbagecollection::RootWalk visitValues(std::span<binary::ValueType const> types,
                                                                 Slot*& slots,
                                                                 garbagecollection::RootVisitor& visitor)
    {
        for (auto const& type: types)
        {
            if (visitValue(type, slots, visitor) == garbagecollection::RootWalk::Stop)
                return garbagecollection::RootWalk::Stop;
            slots += slotWidth(slotClassOf(type));
        }
        return garbagecollection::RootWalk::Continue;
    }

    /// Visits the operands of @p frame that @p site's operand tree names: a slot's value, a forwarded
    /// local's (its local's slots, visited again), a run of a function type's results or params, each in its
    /// slots; a constant, a number in the code, only counted.
    /// @return Stop once a visit answered Stop.
    [[nodiscard]] static garbagecollection::RootWalk visitOperands(Frame const& frame,
                                                                   SiteRecord const& site,
                                                                   garbagecollection::RootVisitor& visitor)
    {
        auto const& function = *frame.function;
        auto const& module = *frame.instance->module;
        auto index = site.operands;
        while (index != NoNode)
        {
            auto const& node = function.operands[index];
            auto const type =
                binary::ValueType { .kind = static_cast<binary::ValueKind>(node.typeOrSignature) };
            auto* slots = frame.fp + node.source;
            auto walk = garbagecollection::RootWalk::Continue;
            switch (node.kind)
            {
                case OperandNodeKind::Slot:
                case OperandNodeKind::Local: walk = visitValue(type, slots, visitor); break;
                case OperandNodeKind::Constant: walk = visitor.visitOpaque(1); break;
                case OperandNodeKind::Results:
                    walk = visitValues(
                        std::span { module.funcType(node.typeOrSignature).results }.first(node.count),
                        slots,
                        visitor);
                    break;
                case OperandNodeKind::Params:
                    walk = visitValues(
                        std::span { module.funcType(node.typeOrSignature).params }.first(node.count),
                        slots,
                        visitor);
                    break;
            }
            if (walk == garbagecollection::RootWalk::Stop)
                return garbagecollection::RootWalk::Stop;
            index = function.operands[index].parent;
        }
        return garbagecollection::RootWalk::Continue;
    }

    /// Stops before any code ran: commits the countdown, as every way out does, and ends with @p trap.
    [[nodiscard]] std::unexpected<Abrupt> stop(Trap trap) noexcept
    {
        _context.gate.commit(_stepsLeft);
        return std::unexpected { Abrupt { trap } };
    }

    /// The interpreter it runs on: one pointer to everything an invocation shares with the invocations
    /// before, after and around it, so that an entry stores one word for all of it, not a reference for each.
    Interpreter* _interpreter;
    /// The interpreter's spare storage, which the invocation took and runs in, and gives back when it ends;
    /// null for a nested one, the spare being in use by an invocation it is nested in.
    std::unique_ptr<InvocationStorage, InvocationStorageDeleter> _taken;
    /// What a nested invocation runs in instead, its own, made where it took no spare.
    std::optional<InvocationStorage> _nested;
    /// What the invocation runs in: the spare it took, or its own.
    InvocationStorage* _storage;
    Context _context;
    uint64_t _stepsLeft;
    /// The body set every frame of the invocation runs (bodySetOf()), selected once, at its entry: a resolved
    /// callee (calleeAt()) reads it, not the store's observer, on every call.
    BodySet _bodySet;
    /// Where the newest frame stood when the invocation last went away from its code: set on every throw and
    /// host call, and never cleared, since a collection reads it only while the invocation is away.
    NewestFrameSite _newestSite {};
    garbagecollection::RootSourceRegistration _rootsRegistration; ///< Last, so that it ends first.
};

Flow callFunction(State& state, CallSite const& site) noexcept
{
    return state.context->invocation.call(state, site);
}

Flow returnFromFunction(State& state, uint32_t resultSlot) noexcept
{
    return state.context->invocation.returnFrom(state, resultSlot);
}

Flow throwException(State& state, uint32_t payloadSlot, uint32_t tag) noexcept
{
    return state.context->invocation.throwFrom(state, payloadSlot, tag);
}

Flow throwReference(State& state, uint32_t referenceSlot) noexcept
{
    return state.context->invocation.throwReferenceFrom(state, referenceSlot);
}

std::expected<runtime::Ref, Trap> allocateObject(State& state, ObjectRequest const& request) noexcept
{
    return state.context->invocation.allocateFrom(state, request);
}

namespace
{
    Exit runDebugCode(State const& state, Runner code) noexcept
    {
        return state.context->invocation.runDebugged(state, code);
    }
} // namespace

Flow debugStop(State& state) noexcept
{
    return state.context->invocation.stopFrom(state);
}

Flow growMemory(State& state, uint32_t resultSlot, uint32_t deltaSlot, uint32_t memory) noexcept
{
    return state.context->invocation.grow(state, resultSlot, deltaSlot, memory);
}

Flow waitOnStore(State& state, uint32_t resultSlot, AtomicWaitRequest const& request) noexcept
{
    return state.context->invocation.waitFrom(state, resultSlot, request);
}

void dropDataSegment(Context& context, uint32_t segment) noexcept
{
    context.invocation.currentInstance().data[segment].reset();
}

void dropElementSegment(Context& context, uint32_t segment) noexcept
{
    context.invocation.currentInstance().elements[segment].reset();
}

Flow leaveTrapped(Context& context, uint64_t stepsLeft, Trap trap) noexcept
{
    return leaveAbruptly(context, stepsLeft, Abrupt { trap });
}

Exit leaveTrapFlow(Context& context, uint64_t stepsLeft, Flow flow) noexcept
{
    static_cast<void>(leaveTrapped(context, stepsLeft, Trap { trapCodeOf(flow) }));
    return Exit::Trapped;
}

Flow leaveAbruptly(Context& context, uint64_t stepsLeft, Abrupt abrupt) noexcept
{
    context.gate.commit(stepsLeft);
    context.abrupt = abrupt;
    return Flow::Trapped;
}

Flow leaveReturning(Context& context, uint64_t stepsLeft, Slot const* results) noexcept
{
    context.gate.commit(stepsLeft);
    context.results = results;
    return Flow::Returned;
}

Interpreter::Interpreter(Dispatch dispatch,
                         runtime::DebugCode debugCode,
                         std::pmr::memory_resource& slotMemory):
    _dispatch { dispatch },
    _codeKind { codeKindOf(dispatch, debugCode) },
    _runner { runnerOf(dispatch, debugCode) },
    _slotMemory { &slotMemory },
    _spare { new InvocationStorage {} }
{
}

runtime::ExecutionEngine Interpreter::engine() const noexcept
{
    return runtime::ExecutionEngine::Interpreter;
}

Dispatch Interpreter::dispatch() const noexcept
{
    return _dispatch;
}

uint64_t Interpreter::memoryRefreshes() const noexcept
{
    return _memoryRefreshes;
}

std::expected<void, Abrupt> Interpreter::invoke(Store& store,
                                                FuncAddr function,
                                                std::span<Value const> const& args,
                                                std::span<Value> const& results)
{
    // Float results are the spec's only in the default floating-point environment, which the
    // invocation's scope, or on a fiber the switch onto it, establishes (runtime::FloatEnvironmentScope), as
    // the scope reads it.
    assert(runtime::hostRoundingMode(runtime::libraryRoundingMode(), runtime::readFloatControl())
           == FE_TONEAREST);
    // The invocation's scope, its nesting limit and its step budget, is the entry's to open.
    Require(store.invocationDepth() > 0);
    auto const& type = store.functionType(function);
    // Its callers check the arguments' types and references (runtime::invokeChecked(); the start function
    // has none), once per entry: here, the shape the slots are written in.
    Require(args.size() == type.params.size());
    Require(results.size() == type.results.size());
    // Indeterminate, not erroneous, until its constructor ran: C++26 makes an automatic object's bytes
    // erroneous before it is initialized, which GCC 16 implements by zero-filling every one first, a 288-byte
    // memset per entry here; the constructor initializes every member the invocation reads.
    Invocation invocation ISOLINE_INTERPRETER_INDETERMINATE { store, *this };
    return invocation.run(function, type, args, results);
}

void Interpreter::prepareInstance(Store& store, uint32_t moduleInstance) noexcept
{
    auto* const hook = store.debugHook();
    if (hook == nullptr)
        return;
    auto& instance = store.moduleInstance(moduleInstance);
    instance.debug = hook->stateOf(instance, moduleInstance);
}

} // namespace isoline::interpreter
