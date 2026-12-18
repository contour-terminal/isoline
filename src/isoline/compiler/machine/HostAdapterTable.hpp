// SPDX-License-Identifier: Apache-2.0
#pragma once

// A module's typed leaf host adapters (docs/design/typed-host-functions.md): one per signature its host-call
// paths reach a typed leaf host function by, kept once, in first-use order, and emitted after the module's
// typed entries (ITarget::emitHostAdapter()). Each has a label of the module's code buffer, which a host-call
// path reaches it by (a bl, a call): so the adapter's code is the module's once, however many calls take it.

#include <algorithm>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <vector>

#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>

namespace isoline::compiler::machine
{

/// What a typed leaf host adapter returns to the host-call path that called it (arm64's x17, x86-64's r11).
enum class HostAdapterStatus : uint8_t
{
    Done,    ///< The call was made: its results are in their places, or in the host scratch's cells.
    Generic, ///< Nothing was done: the generic host-call path makes the call (a poll or a limit is due).
    Pending, ///< The call ended abruptly, or its HostReturn poll did: pending, for the pending exit.
    /// A context callable threw an exception that a Wasm frame catches: ExecutionState::resume says where,
    /// for the resume sequence (StubStatus::Resume's).
    Resumed,
};

/// The typed leaf host adapters of one module's code buffer.
class HostAdapterTable
{
  public:
    /// One adapter: its signature and its label.
    struct Entry
    {
        std::pmr::vector<intermediate::Type> parameters; ///< Its parameters' types.
        std::pmr::vector<intermediate::Type> results;    ///< Its results' types.
        CodeLabel label {};                              ///< Where it starts.
    };

    /// A table for the adapters of @p buffer's module, its labels @p buffer's.
    /// @param buffer The module's code buffer; must outlive the table.
    /// @param memory What the table's lists allocate from.
    HostAdapterTable(CodeBuffer& buffer, std::pmr::memory_resource& memory):
        _buffer { &buffer }, _memory { &memory }, _entries { &memory }
    {
    }

    /// The label of the adapter of @p parameters to @p results: the first use's, which every later use
    /// shares.
    /// @param parameters Its parameters' types.
    /// @param results Its results' types.
    /// @return Its label, bound where the compiler emits it.
    [[nodiscard]] CodeLabel labelOf(std::span<intermediate::Type const> parameters,
                                    std::span<intermediate::Type const> results)
    {
        auto const found = std::ranges::find_if(_entries, [&](Entry const& entry) {
            return std::ranges::equal(entry.parameters, parameters)
                   && std::ranges::equal(entry.results, results);
        });
        if (found != _entries.end())
            return found->label;
        auto& added =
            _entries.emplace_back(Entry { .parameters = { parameters.begin(), parameters.end(), _memory },
                                          .results = { results.begin(), results.end(), _memory },
                                          .label = _buffer->createLabel() });
        return added.label;
    }

    /// Every adapter asked for, in first-use order.
    [[nodiscard]] std::span<Entry const> entries() const noexcept { return _entries; }

  private:
    CodeBuffer* _buffer;
    std::pmr::memory_resource* _memory;
    std::pmr::vector<Entry> _entries;
};

} // namespace isoline::compiler::machine
