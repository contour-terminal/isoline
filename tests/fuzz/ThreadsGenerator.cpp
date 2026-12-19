// SPDX-License-Identifier: Apache-2.0
#include "ThreadsGenerator.hpp"

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Entropy.hpp"
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::fuzz
{

namespace
{

    // ---------------------------------------------------------------------------------------------------------------
    // The memory's layout: every agent of every shape agrees on it

    constexpr auto PageBytes = uint32_t { 65'536 };
    /// 64 i64 cells, then 128 i32 cells: what the read-modify-writes work on. Under RaceFree each cell takes
    /// one RmwClass, its index modulo RmwClasses, so whatever order the agents' operations land in, it ends
    /// the same.
    constexpr auto I64Cells = uint32_t { 0 };
    constexpr auto I64CellCount = uint32_t { 64 };
    constexpr auto I32Cells = I64Cells + (I64CellCount * 8);
    constexpr auto I32CellCount = uint32_t { 128 };
    /// One i32 counter per barrier.
    constexpr auto Barriers = I32Cells + (I32CellCount * 4);
    constexpr auto MaxBarriers = uint32_t { 16 };
    /// What Interleaved's waits and notifies meet on, besides the cells.
    constexpr auto WaitCells = Barriers + (MaxBarriers * 4);
    constexpr auto WaitCellBytes = uint32_t { 128 };
    /// Each agent's own region, by its index.
    constexpr auto PrivateRegions = uint32_t { 4'096 };
    constexpr auto PrivateBytes = uint32_t { 4'096 };
    constexpr auto MaxAgents = uint32_t { 8 };
    static_assert(WaitCells + WaitCellBytes <= PrivateRegions);
    static_assert(PrivateRegions + (MaxAgents * PrivateBytes) <= PageBytes);

    /// The multiplier each result digest folds a value in with: FNV-1a's 64-bit prime.
    constexpr auto DigestPrime = uint64_t { 0x100'0000'01B3 };

    // ---------------------------------------------------------------------------------------------------------------
    // What a statement may be, and how often each shape writes it

    enum class Statement : uint8_t
    {
        PlainStore,
        PlainLoad,
        AtomicRmw,
        AtomicCmpxchg,
        AtomicLoad,
        AtomicStore,
        Wait,
        Notify,
        Grow,
        Size,
        Fence,
        Loop,
    };
    constexpr auto StatementCount = std::size_t { std::to_underlying(Statement::Loop) + 1 };

    /// Where the module's memory comes from.
    enum class MemoryOrigin : uint8_t
    {
        Imported, ///< env.mem, which the host shares among the agents' stores.
        Defined,  ///< Its own, exported as mem: one agent, and Wasmtime's command line runs it.
    };

    /// What a schedule-dependent value may reach.
    enum class ValueFlow : uint8_t
    {
        Anywhere, ///< Its digest, and now and then the plain values, a store or a branch.
        Dropped,  ///< Nothing: RaceFree.
    };

    /// Where an agent's accesses may land, and how its agents meet.
    enum class AccessDiscipline : uint8_t
    {
        Unrestricted, ///< Any address, any read-modify-write, waits and notifies anywhere.
        Partitioned,  ///< Each agent's plain and atomic accesses in its own region, its read-modify-writes on
                      ///< shared cells of a commutative class, and its meetings top-level barriers, with one
                      ///< grow among them: RaceFree.
    };

    /// One ThreadsShape: its agents, its memory, what its values may reach, where its accesses land, and its
    /// statements' weights.
    struct ShapeRow
    {
        ThreadsShape shape;
        uint32_t minAgents;
        uint32_t maxAgents;
        MemoryOrigin memory;
        ValueFlow scheduleDependent; ///< What an RMW's old value, a notify's count and a grow's result reach.
        AccessDiscipline access;     ///< Where its accesses land.
        uint32_t maxStatements;      ///< The most statements of the agent's body, nested ones counted.
        /// One program in this many declares its memory unshared, so that its atomics run the unshared
        /// kernels and its waits trap; 0, never. Only a Defined memory may be: no other store imports an
        /// unshared one.
        uint32_t unsharedOneIn;
        std::array<uint8_t, StatementCount> weights; ///< By Statement.
    };

    // clang-format off
    constexpr auto ShapeRows = std::to_array<ShapeRow>({
        //                                                                    PS  PL  RMW CX  AL  AS  W   N   G   Sz  F   Loop
        { .shape = ThreadsShape::Interleaved, .minAgents = 2, .maxAgents = 4, .memory = MemoryOrigin::Imported,
          .scheduleDependent = ValueFlow::Anywhere, .access = AccessDiscipline::Unrestricted, .maxStatements = 64,
          .unsharedOneIn = 0, .weights = { 4, 4, 6, 3, 3, 3, 3, 3, 1, 1, 1, 3 } },
        { .shape = ThreadsShape::RaceFree, .minAgents = 2, .maxAgents = 3, .memory = MemoryOrigin::Imported,
          .scheduleDependent = ValueFlow::Dropped, .access = AccessDiscipline::Partitioned, .maxStatements = 64,
          .unsharedOneIn = 0, .weights = { 4, 4, 6, 0, 3, 3, 0, 0, 0, 0, 1, 3 } },
        { .shape = ThreadsShape::SingleAgent, .minAgents = 1, .maxAgents = 1, .memory = MemoryOrigin::Defined,
          .scheduleDependent = ValueFlow::Anywhere, .access = AccessDiscipline::Unrestricted, .maxStatements = 64,
          .unsharedOneIn = 4, .weights = { 4, 4, 6, 3, 3, 3, 2, 2, 1, 1, 1, 3 } },
        { .shape = ThreadsShape::GrowWhileParked, .minAgents = 2, .maxAgents = 3, .memory = MemoryOrigin::Imported,
          .scheduleDependent = ValueFlow::Anywhere, .access = AccessDiscipline::Unrestricted, .maxStatements = 64,
          .unsharedOneIn = 0, .weights = { 4, 6, 3, 1, 2, 2, 1, 1, 4, 2, 0, 6 } },
    });
    // clang-format on

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: ShapeRows)
                if (static_cast<std::size_t>(row.shape) != index++)
                    return false;
            return index == std::to_underlying(LastThreadsShape) + 1;
        }(),
        "ShapeRows holds one row per ThreadsShape, at the index of its enumerator");

    static_assert(
        std::ranges::all_of(ShapeRows,
                            [](ShapeRow const& row) {
                                return row.access == AccessDiscipline::Unrestricted
                                       || row.scheduleDependent == ValueFlow::Dropped;
                            }),
        "a Partitioned shape drops its schedule-dependent values: what lands in an agent's own region "
        "is race-free only while no such value reaches it");

    static_assert(std::ranges::all_of(ShapeRows,
                                      [](ShapeRow const& row) {
                                          return row.memory == MemoryOrigin::Defined
                                                 || row.unsharedOneIn == 0;
                                      }),
                  "only a Defined memory may be unshared: no other store imports an unshared one");

    /// The operations a read-modify-write takes. Under RaceFree a cell's index picks its class, and only the
    /// operations of that class touch it: each class commutes with itself.
    enum class RmwClass : uint8_t
    {
        AddSub,
        And,
        Or,
        Xor,
        Exchange, ///< Not commutative: never under RaceFree.
    };
    constexpr auto CommutativeRmwClasses = uint32_t { 4 };

    struct RmwRow
    {
        std::string_view name;
        RmwClass rmwClass;
    };

    constexpr auto RmwRows = std::to_array<RmwRow>({
        { .name = "add", .rmwClass = RmwClass::AddSub },
        { .name = "sub", .rmwClass = RmwClass::AddSub },
        { .name = "and", .rmwClass = RmwClass::And },
        { .name = "or", .rmwClass = RmwClass::Or },
        { .name = "xor", .rmwClass = RmwClass::Xor },
        { .name = "xchg", .rmwClass = RmwClass::Exchange },
    });

    /// Whether an access is its type's whole width, or a narrower one zero-extended.
    enum class AccessWidth : uint8_t
    {
        Narrow,
        Full,
    };

    /// Whether an atomic access may be unaligned now and then (and trap UnalignedAtomic), or a plain one,
    /// which never traps for it, is aligned all the same.
    enum class Alignment : uint8_t
    {
        Aligned,
        MayMisalign,
    };

    /// An integer type and an access width of an atomic or plain access.
    struct AccessRow
    {
        std::string_view type; ///< "i32" or "i64".
        uint32_t bytes;        ///< 1, 2, 4 or 8.
        AccessWidth width;     ///< Whether it is the type's whole width.
    };

    constexpr auto AccessRows = std::to_array<AccessRow>({
        { .type = "i32", .bytes = 1, .width = AccessWidth::Narrow },
        { .type = "i32", .bytes = 2, .width = AccessWidth::Narrow },
        { .type = "i32", .bytes = 4, .width = AccessWidth::Full },
        { .type = "i64", .bytes = 1, .width = AccessWidth::Narrow },
        { .type = "i64", .bytes = 2, .width = AccessWidth::Narrow },
        { .type = "i64", .bytes = 4, .width = AccessWidth::Narrow },
        { .type = "i64", .bytes = 8, .width = AccessWidth::Full },
    });

    /// The timeouts an Interleaved wait takes, in nanoseconds: on the scheduler's virtual clock.
    constexpr auto VirtualTimeouts = std::to_array<int64_t>({ 0, 1'000, 1'000'000, 50'000'000 });
    /// The timeouts a SingleAgent wait takes: on the wall clock, so short.
    constexpr auto WallTimeouts = std::to_array<int64_t>({ 0, 1'000, 20'000 });
    /// What a barrier's wait takes: forever (D10).
    constexpr auto InfiniteTimeout = int64_t { -1 };

    constexpr auto MaxNesting = uint32_t { 3 };
    constexpr auto MaxLoopIterations = uint32_t { 6 };

    /// The local each AgentResult's digest is kept in.
    constexpr auto ResultLocals =
        std::to_array<std::string_view>({ "$plain", "$atomic", "$wait", "$notify", "$grow" });
    static_assert(ResultLocals.size() == AgentResultCount);

    // ---------------------------------------------------------------------------------------------------------------
    // The writer

    /// What ProgramWriter::write() makes.
    struct WrittenProgram
    {
        std::string text;        ///< The module's text.
        binary::Sharing sharing; ///< Whether its memory is declared shared.
    };

    /// Writes one agent body, one instruction a line, each statement leaving the stack as it found it.
    class ProgramWriter
    {
      public:
        ProgramWriter(Entropy& entropy, ShapeRow const& row, uint32_t agents):
            _entropy { entropy }, _row { row }, _agents { agents }
        {
        }

        /// The module's text, and whether its memory is shared.
        [[nodiscard]] WrittenProgram write()
        {
            body();
            // Drawn after the body, so that a saved input still builds the body it always built. An exhausted
            // entropy reads zeros, which would make every short input unshared: it keeps the memory shared.
            auto const memorySharing =
                _row.unsharedOneIn != 0 && !_entropy.isExhausted() && _entropy.isOneIn(_row.unsharedOneIn)
                    ? binary::Sharing::Unshared
                    : binary::Sharing::Shared;
            auto const sharing = memorySharing == binary::Sharing::Shared ? std::string_view { " shared" }
                                                                          : std::string_view {};
            auto text = std::string { "(module\n" };
            if (_row.memory == MemoryOrigin::Imported)
                text += std::format("  (import \"{}\" \"{}\" (memory 1 {}{}))\n",
                                    ThreadsMemoryModule,
                                    ThreadsMemoryName,
                                    ThreadsMaximumPages,
                                    sharing);
            else
                text += std::format(
                    "  (memory (export \"{}\") 1 {}{})\n", ThreadsMemoryName, ThreadsMaximumPages, sharing);
            text += std::format("  (func (export \"{}\") (param $id i32) (result", ThreadsAgentExport);
            for ([[maybe_unused]] auto const& local: ResultLocals)
                text += " i64";
            text += ")\n";
            for (auto const& local: ResultLocals)
                text += std::format("    (local {} i64)\n", local);
            text += "    (local $xi32 i32) (local $xi64 i64) (local $seen i32)\n";
            for (auto const depth: std::views::iota(0U, MaxNesting))
                text += std::format("    (local $c{} i32)\n", depth);
            text += _body;
            for (auto const& local: ResultLocals)
                text += std::format("    local.get {}\n", local);
            text += "  )\n)\n";
            return WrittenProgram { .text = std::move(text), .sharing = memorySharing };
        }

      private:
        void line(std::string_view instruction)
        {
            _body += "    ";
            _body.append(std::size_t { 2 } * _depth, ' ');
            _body += instruction;
            _body += '\n';
        }

        [[nodiscard]] bool isPartitioned() const noexcept
        {
            return _row.access == AccessDiscipline::Partitioned;
        }

        void body()
        {
            auto grew = false;
            while (!_entropy.isExhausted() && _statements < _row.maxStatements)
            {
                // RaceFree's barriers and its one grow are top-level statements, which every agent reaches
                // exactly once.
                if (isPartitioned() && _barriers < MaxBarriers && _entropy.isOneIn(8))
                {
                    barrier();
                    continue;
                }
                if (isPartitioned() && !grew && _entropy.isOneIn(16))
                {
                    grew = true;
                    line("i32.const 1");
                    line("memory.grow");
                    line("drop");
                    continue;
                }
                statement();
            }
        }

        void statement()
        {
            ++_statements;
            auto total = uint32_t { 0 };
            for (auto const weight: _row.weights)
                total += weight;
            auto pick = _entropy.below(total);
            auto kind = Statement::Fence;
            for (auto const index: std::views::iota(std::size_t { 0 }, StatementCount))
            {
                if (pick < _row.weights[index])
                {
                    kind = static_cast<Statement>(index);
                    break;
                }
                pick -= _row.weights[index];
            }
            switch (kind)
            {
                case Statement::PlainStore: plainStore(); return;
                case Statement::PlainLoad: plainLoad(); return;
                case Statement::AtomicRmw: atomicRmw(); return;
                case Statement::AtomicCmpxchg: atomicCmpxchg(); return;
                case Statement::AtomicLoad: atomicLoad(); return;
                case Statement::AtomicStore: atomicStore(); return;
                case Statement::Wait: wait(); return;
                case Statement::Notify: notify(); return;
                case Statement::Grow: grow(); return;
                case Statement::Size:
                    line("memory.size");
                    fold(AgentResult::GrowResults, "i32");
                    return;
                case Statement::Fence: line("atomic.fence"); return;
                case Statement::Loop: loop(); return;
            }
        }

        // The values

        /// Folds the value of type @p type on the stack into @p result's digest.
        void fold(AgentResult result, std::string_view type)
        {
            if (type == "i32")
                line("i64.extend_i32_u");
            line(std::format("local.get {}", ResultLocals[std::to_underlying(result)]));
            line(std::format("i64.const {}", DigestPrime));
            line("i64.mul");
            line("i64.add");
            line(std::format("local.set {}", ResultLocals[std::to_underlying(result)]));
        }

        /// What becomes of a schedule-dependent value of type @p type on the stack, kept in @p result.
        void scheduleDependent(AgentResult result, std::string_view type)
        {
            if (_row.scheduleDependent == ValueFlow::Dropped)
            {
                line("drop");
                return;
            }
            if (_row.scheduleDependent == ValueFlow::Anywhere && _entropy.isOneIn(4))
            {
                // It reaches the plain values too, and through them every store and branch that reads them.
                line(std::format("local.tee ${}", type == "i32" ? "xi32" : "xi64"));
                fold(AgentResult::Plain, type);
                line(std::format("local.get ${}", type == "i32" ? "xi32" : "xi64"));
            }
            fold(result, type);
        }

        /// Pushes an operand of @p type.
        void operand(std::string_view type)
        {
            switch (_entropy.below(5))
            {
                case 0: line(std::format("{}.const {}", type, _entropy.below(8))); return;
                case 1:
                    line("local.get $id");
                    if (type == "i64")
                        line("i64.extend_i32_u");
                    return;
                case 2:
                    line("local.get $plain");
                    if (type == "i32")
                        line("i32.wrap_i64");
                    return;
                default:
                    line(std::format("{}.const {}",
                                     type,
                                     type == "i32"
                                         ? static_cast<int64_t>(static_cast<int32_t>(_entropy.bits()))
                                         : static_cast<int64_t>(_entropy.bits())));
                    return;
            }
        }

        // The addresses

        /// Pushes the address of an access of @p bytes in this agent's own region.
        void ownAddress(uint32_t bytes)
        {
            auto const offset = _entropy.below(PrivateBytes / bytes) * bytes;
            line("local.get $id");
            line(std::format("i32.const {}", PrivateBytes));
            line("i32.mul");
            line(std::format("i32.const {}", PrivateRegions + offset));
            line("i32.add");
        }

        /// Pushes the address of an access of @p bytes anywhere an unrestricted agent reaches: the cells, any
        /// agent's region, the pages a grow adds, now and then past the memory's maximum, aligned to @p bytes
        /// unless @p alignment lets it miss now and then.
        void anyAddress(uint32_t bytes, Alignment alignment)
        {
            auto address = uint32_t { 0 };
            switch (_entropy.below(8))
            {
                case 0:
                case 1: address = I64Cells + (_entropy.below(I64CellCount) * 8); break;
                case 2: address = I32Cells + (_entropy.below(I32CellCount) * 4); break;
                case 3: address = WaitCells + (_entropy.below(WaitCellBytes / 8) * 8); break;
                case 4: ownAddress(bytes); return;
                case 5: address = PrivateRegions + (_entropy.below(_agents * PrivateBytes / 8) * 8); break;
                case 6:
                    address = (PageBytes * (1 + _entropy.below(ThreadsMaximumPages - 1)))
                              + (_entropy.below(64) * 8);
                    break;
                default:
                    address = _entropy.isOneIn(8)
                                  ? (PageBytes * ThreadsMaximumPages) + (_entropy.below(64) * 8)
                                  : PageBytes + (_entropy.below(64) * 8);
                    break;
            }
            address &= ~(bytes - 1);
            if (alignment == Alignment::MayMisalign && bytes > 1 && _entropy.isOneIn(16))
                address += 1;
            line(std::format("i32.const {}", address));
        }

        /// Pushes the address of an access of @p bytes: its own region under RaceFree, anywhere otherwise.
        void address(uint32_t bytes, Alignment alignment)
        {
            if (isPartitioned())
                ownAddress(bytes);
            else
                anyAddress(bytes, alignment);
        }

        /// An access's type and width.
        [[nodiscard]] AccessRow const& access() { return _entropy.pick(std::span { AccessRows }); }

        // The statements

        void plainStore()
        {
            auto const& row = access();
            address(row.bytes, Alignment::Aligned);
            operand(row.type);
            line(row.width == AccessWidth::Full ? std::format("{}.store", row.type)
                                                : std::format("{}.store{}", row.type, row.bytes * 8));
        }

        void plainLoad()
        {
            auto const& row = access();
            address(row.bytes, Alignment::Aligned);
            line(row.width == AccessWidth::Full ? std::format("{}.load", row.type)
                                                : std::format("{}.load{}_u", row.type, row.bytes * 8));
            fold(AgentResult::Plain, row.type);
        }

        void atomicRmw()
        {
            if (isPartitioned())
            {
                // A cell of a class, and an operation of it: the cell's final value is the same in any order.
                auto const rmwClass = _entropy.below(CommutativeRmwClasses);
                auto const isWide = _entropy.isOneIn(2);
                auto const cells = isWide ? I64CellCount : I32CellCount;
                auto const cell =
                    (_entropy.below(cells / CommutativeRmwClasses) * CommutativeRmwClasses) + rmwClass;
                auto const type = std::string_view { isWide ? "i64" : "i32" };
                line(std::format("i32.const {}", isWide ? I64Cells + (cell * 8) : I32Cells + (cell * 4)));
                operand(type);
                // One of the class's operations: add or sub for AddSub, the one operation of every other.
                auto operations = RmwRows | std::views::filter([rmwClass](RmwRow const& rmw) {
                                      return std::to_underlying(rmw.rmwClass) == rmwClass;
                                  });
                auto const choices = std::ranges::distance(operations);
                auto const& rmw =
                    *std::ranges::next(operations.begin(), _entropy.below(static_cast<uint64_t>(choices)));
                line(std::format("{}.atomic.rmw.{}", type, rmw.name));
                line("drop");
                return;
            }
            auto const& row = access();
            auto const& rmw = _entropy.pick(std::span { RmwRows });
            anyAddress(row.bytes, Alignment::MayMisalign);
            operand(row.type);
            line(row.width == AccessWidth::Full
                     ? std::format("{}.atomic.rmw.{}", row.type, rmw.name)
                     : std::format("{}.atomic.rmw{}.{}_u", row.type, row.bytes * 8, rmw.name));
            scheduleDependent(AgentResult::AtomicValues, row.type);
        }

        void atomicCmpxchg()
        {
            auto const& row = access();
            anyAddress(row.bytes, Alignment::MayMisalign);
            operand(row.type);
            operand(row.type);
            line(row.width == AccessWidth::Full
                     ? std::format("{}.atomic.rmw.cmpxchg", row.type)
                     : std::format("{}.atomic.rmw{}.cmpxchg_u", row.type, row.bytes * 8));
            scheduleDependent(AgentResult::AtomicValues, row.type);
        }

        void atomicLoad()
        {
            auto const& row = access();
            address(row.bytes, Alignment::MayMisalign);
            line(row.width == AccessWidth::Full ? std::format("{}.atomic.load", row.type)
                                                : std::format("{}.atomic.load{}_u", row.type, row.bytes * 8));
            if (isPartitioned())
                fold(AgentResult::Plain, row.type); // its own region: no other agent writes there
            else
                scheduleDependent(AgentResult::AtomicValues, row.type);
        }

        void atomicStore()
        {
            auto const& row = access();
            address(row.bytes, Alignment::MayMisalign);
            operand(row.type);
            line(row.width == AccessWidth::Full ? std::format("{}.atomic.store", row.type)
                                                : std::format("{}.atomic.store{}", row.type, row.bytes * 8));
        }

        void wait()
        {
            auto const isWide = _entropy.isOneIn(2);
            auto const type = std::string_view { isWide ? "i64" : "i32" };
            anyAddress(isWide ? 8 : 4, Alignment::MayMisalign);
            // Mostly the value a cell starts with, so that the wait parks rather than finding it changed.
            if (_entropy.isOneIn(2))
                line(std::format("{}.const 0", type));
            else
                operand(type);
            auto const timeouts = _row.memory == MemoryOrigin::Defined
                                      ? std::span<int64_t const> { WallTimeouts }
                                      : std::span<int64_t const> { VirtualTimeouts };
            line(std::format("i64.const {}", _entropy.pick(timeouts)));
            line(isWide ? "memory.atomic.wait64" : "memory.atomic.wait32");
            // A wait's result reaches its own digest alone, so a divergence in it is the wait result's.
            fold(AgentResult::WaitResults, "i32");
        }

        void notify()
        {
            anyAddress(4, Alignment::MayMisalign);
            line(std::format("i32.const {}", std::to_array<int32_t>({ 0, 1, 2, -1 })[_entropy.below(4)]));
            line("memory.atomic.notify");
            scheduleDependent(AgentResult::NotifyCounts, "i32");
        }

        void grow()
        {
            line(std::format("i32.const {}", _entropy.below(3)));
            line("memory.grow");
            scheduleDependent(AgentResult::GrowResults, "i32");
        }

        void loop()
        {
            if (_depth >= MaxNesting)
            {
                line("atomic.fence");
                return;
            }
            auto const counter = std::format("$c{}", _depth);
            line(std::format("i32.const {}", 1 + _entropy.below(MaxLoopIterations)));
            line(std::format("local.set {}", counter));
            line("block");
            line("loop");
            ++_depth;
            line(std::format("local.get {}", counter));
            line("i32.eqz");
            line("br_if 1");
            line(std::format("local.get {}", counter));
            line("i32.const 1");
            line("i32.sub");
            line(std::format("local.set {}", counter));
            auto const statements = 1 + _entropy.below(4);
            for ([[maybe_unused]] auto const index: std::views::iota(0U, statements))
                if (_statements < _row.maxStatements)
                    statement();
            line("br 0");
            --_depth;
            line("end");
            line("end");
        }

        /// A barrier every agent reaches once: it counts itself in, wakes the ones waiting, and waits,
        /// forever, until every agent has counted itself in.
        void barrier()
        {
            auto const cell = Barriers + (_barriers++ * 4);
            line(std::format("i32.const {}", cell));
            line("i32.const 1");
            line("i32.atomic.rmw.add");
            line("drop");
            line(std::format("i32.const {}", cell));
            line("i32.const -1");
            line("memory.atomic.notify");
            line("drop");
            line("block");
            line("loop");
            ++_depth;
            line(std::format("i32.const {}", cell));
            line("i32.atomic.load");
            line("local.tee $seen");
            line(std::format("i32.const {}", _agents));
            line("i32.ge_u");
            line("br_if 1");
            line(std::format("i32.const {}", cell));
            line("local.get $seen");
            line(std::format("i64.const {}", InfiniteTimeout));
            line("memory.atomic.wait32");
            line("drop");
            line("br 0");
            --_depth;
            line("end");
            line("end");
        }

        Entropy& _entropy;
        ShapeRow const& _row;
        uint32_t _agents;
        std::string _body;
        uint32_t _depth = 0;
        uint32_t _statements = 0;
        uint32_t _barriers = 0;
    };

} // namespace

ThreadsModule generateThreadsModule(std::span<std::byte const> entropy, ThreadsShape shape)
{
    auto const& row = ShapeRows[std::to_underlying(shape)];
    auto reader = Entropy { entropy };
    auto const agents = row.minAgents + reader.below(row.maxAgents - row.minAgents + 1);
    auto written = ProgramWriter { reader, row, agents }.write();
    auto bytes = compileThreadsText(written.text);
    return ThreadsModule { .shape = shape,
                           .agents = agents,
                           .text = std::move(written.text),
                           .bytes = std::move(bytes),
                           .sharing = written.sharing };
}

std::vector<std::byte> compileThreadsText(std::string_view text)
{
    auto compiled = text::compileText(text, text::TextLimits {});
    Require(compiled.has_value());
    return std::move(*compiled);
}

} // namespace isoline::fuzz
