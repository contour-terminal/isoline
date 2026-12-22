// SPDX-License-Identifier: Apache-2.0
#include <isoline/interpreter/Code.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/interpreter/Backends.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/DebugCode.hpp>

namespace isoline::interpreter
{

namespace
{
    /// Whether every container of @p function allocates from @p arena.
    [[nodiscard]] bool allocatesFrom(LoweredFunction const& function,
                                     std::pmr::memory_resource const* arena) noexcept
    {
        auto const resources = std::array {
            function.code.get_allocator().resource(),     function.localInit.get_allocator().resource(),
            function.operands.get_allocator().resource(), function.sites.get_allocator().resource(),
            function.handlers.get_allocator().resource(), function.catches.get_allocator().resource(),
        };
        return std::ranges::count(resources, arena) == std::ssize(resources);
    }

    /// Whether @p functions and every container of each allocate from @p arena.
    [[nodiscard]] bool allocateFrom(std::pmr::memory_resource const* arena,
                                    LoweringVector<LoweredFunction> const& functions) noexcept
    {
        return functions.get_allocator().resource() == arena
               && std::ranges::all_of(functions, [arena](LoweredFunction const& function) {
                      return allocatesFrom(function, arena);
                  });
    }

    /// Whether @p bodies' containers, and every container of each body, allocate from @p arena.
    [[nodiscard]] bool allocateFrom(std::pmr::memory_resource const* arena,
                                    LoweredBodies const& bodies) noexcept
    {
        return allocateFrom(arena, bodies.functions) && allocateFrom(arena, bodies.observed)
               && bodies.productionSet.get_allocator().resource() == arena
               && bodies.observedSet.get_allocator().resource() == arena
               && bodies.debugStops.get_allocator().resource() == arena;
    }

    /// One header word of a dispatch that publishes its own (Threaded, TailCall) and its operation: what
    /// operationOfHeader() looks those up in.
    struct HeaderOperation
    {
        Word header;           ///< A threaded label's biased offset, or a tail-call handler's address.
        OperationId operation; ///< Its operation.
    };

    /// The published header words of every available dispatch with their operations, sorted by word.
    [[nodiscard]] std::span<HeaderOperation const> publishedHeaderOperations()
    {
        static auto const sorted = [] {
            auto entries = std::vector<HeaderOperation> {};
            for (auto const words:
                 { threadedHeaderWords(), threadedDebugHeaderWords(), tailCallHeaderWords() })
                for (auto const index: std::views::iota(std::size_t { 0 }, words.size()))
                    // 0 is no header word: the production threaded function has no label for the debug stop.
                    if (words[index] != 0)
                        entries.push_back(
                            { .header = words[index], .operation = static_cast<OperationId>(index) });
            std::ranges::sort(entries, {}, &HeaderOperation::header);
            // Distinct handlers at one address (identical code folding), or a threaded offset that is a
            // handler's address, would name two operations alike.
            Require(std::ranges::adjacent_find(entries, {}, &HeaderOperation::header) == entries.end());
            return entries;
        }();
        return sorted;
    }

    /// The header word of @p operation among a dispatch's published @p words.
    /// Precondition (checked): the dispatch is available, so that it published every operation's word.
    [[nodiscard]] Word publishedHeaderWord(std::span<Word const> words, OperationId operation)
    {
        Require(words.size() == OperationCount);
        return words[std::to_underlying(operation)];
    }
} // namespace

Word headerWord(Dispatch dispatch, OperationId operation, runtime::DebugCode debugCode)
{
    Require(operation != OperationId::DebugStop || debugCode == runtime::DebugCode::Emitted);
    switch (dispatch)
    {
        case Dispatch::Switch: return Word { std::to_underlying(operation) };
        case Dispatch::Threaded:
            return publishedHeaderWord(debugCode == runtime::DebugCode::Emitted ? threadedDebugHeaderWords()
                                                                                : threadedHeaderWords(),
                                       operation);
        case Dispatch::TailCall: break;
    }
    return publishedHeaderWord(tailCallHeaderWords(), operation);
}

OperationId operationOfHeader(Word header)
{
    if (header < OperationCount)
        return static_cast<OperationId>(header);
    auto const entries = publishedHeaderOperations();
    auto const found = std::ranges::lower_bound(entries, header, {}, &HeaderOperation::header);
    Require(found != entries.end() && found->header == header);
    return found->operation;
}

std::size_t operationExtent(OperationId operation, std::span<Word const> code)
{
    auto const& row = operationRow(operation);
    Require(row.words <= code.size());
    if (row.form != OperationForm::BranchTable)
        return row.words;
    // Its last immediate is the number of labels before the default, whose record follows theirs.
    auto const records = (code[row.words - 1] + 1) * BranchTableEntryWords;
    Require(records <= code.size() - row.words);
    return row.words + records;
}

void indexBodies(LoweredBodies& bodies)
{
    Require(bodies.productionSet.empty() && bodies.observedSet.empty());
    bodies.productionSet.reserve(bodies.functions.size());
    for (auto const& function: bodies.functions)
        bodies.productionSet.push_back(&function);
    if (bodies.observed.empty())
        return;
    bodies.observedSet.reserve(bodies.functions.size());
    // Both in code order: one merge.
    auto observed = bodies.observed.cbegin();
    for (auto& function: bodies.functions)
    {
        if (observed != bodies.observed.cend() && observed->codeIndex == function.codeIndex)
            function.observedBody = &*observed++;
        bodies.observedSet.push_back(function.observedBody != nullptr ? function.observedBody : &function);
    }
    Require(observed == bodies.observed.cend());
}

LoweredModule::LoweredModule(std::shared_ptr<std::pmr::memory_resource> arena,
                             LoweredBodies bodies,
                             Dispatch dispatch,
                             runtime::DebugCode debugCode,
                             runtime::ExecutionMode mode,
                             uint64_t loweredBytes,
                             LoweringStats stats):
    runtime::ModuleCode { runtime::ExecutionEngine::Interpreter },
    _arena { std::move(arena) },
    _bodies { std::move(bodies) },
    _sets { _bodies.productionSet.data(),
            (_bodies.observedSet.empty() ? _bodies.productionSet : _bodies.observedSet).data() },
    _dispatch { dispatch },
    _debugCode { debugCode },
    _kind { codeKindOf(dispatch, debugCode) },
    _mode { mode },
    _loweredBytes { loweredBytes },
    _stats { stats }
{
    Require(allocateFrom(_arena.get(), _bodies));
    Require(_bodies.productionSet.size() == _bodies.functions.size());
}

runtime::ExecutionMode LoweredModule::mode() const noexcept
{
    return _mode;
}

std::span<uint64_t const> LoweredModule::debugStops() const noexcept
{
    return _bodies.debugStops;
}

uint64_t LoweredModule::loweredBytes() const noexcept
{
    return _loweredBytes;
}

LoweringStats const& LoweredModule::stats() const noexcept
{
    return _stats;
}

} // namespace isoline::interpreter
