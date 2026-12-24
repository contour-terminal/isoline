// SPDX-License-Identifier: Apache-2.0
#include "OutcomeLog.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "SpecCheck.hpp"
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::spectest
{

namespace
{
    /// The hash of @p bytes, the same all through one process.
    [[nodiscard]] std::size_t hashOf(std::span<std::byte const> bytes)
    {
        // A string_view of any bytes: char may alias them.
        return std::hash<std::string_view> {}({ reinterpret_cast<char const*>(bytes.data()), bytes.size() });
    }

    /// @p values as text, an object or an exception by its kind: its place is the collector's to choose.
    [[nodiscard]] std::string textOf(std::span<runtime::Value const> values)
    {
        auto placeless = std::vector<runtime::Value> { values.begin(), values.end() };
        for (auto& value: placeless)
            if (auto* const reference = std::get_if<runtime::Ref>(&value);
                reference != nullptr
                && (reference->kind == runtime::RefKind::Struct || reference->kind == runtime::RefKind::Array
                    || reference->kind == runtime::RefKind::Exn))
                reference->address = 0;
        return describeAll(placeless);
    }

    /// @p value likewise.
    [[nodiscard]] std::string textOf(runtime::Value const& value)
    {
        return textOf(std::span { &value, 1 });
    }
} // namespace

void OutcomeLog::acted(std::optional<std::size_t> thread,
                       runtime::Store const& store,
                       std::expected<std::span<runtime::Value const>, Failure> const& outcome)
{
    auto const isRacing = _agents == Agents::Several;
    auto const text = [&]() -> std::string {
        if (!outcome)
            return outcome.error().message;
        return isRacing ? std::format("{} results", outcome->size()) : textOf(*outcome);
    }();
    add(thread, isRacing ? text : std::format("{} after {} steps", text, store.used(runtime::Limit::Steps)));
}

void OutcomeLog::agentFinished(std::optional<std::size_t> thread, runtime::Store const& store)
{
    for (auto const index: std::views::iota(std::size_t { 0 }, store.memoryCount()))
    {
        auto const& memory = store.memory(static_cast<runtime::MemAddr>(index));
        if (memory.type.sharing == binary::Sharing::Shared)
        {
            // Other agents may still write a thread's. The script's own agent ends last.
            if (_agents == Agents::Several)
                continue;
            auto const& shared = *memory.shared();
            add(thread,
                std::format("shared memory {}: {} bytes, hash {:x}",
                            index,
                            shared.sizeBytes(),
                            hashOf({ shared.base(), shared.sizeBytes() })));
            continue;
        }
        add(thread,
            std::format("memory {}: {} bytes, hash {:x}", index, memory.sizeBytes(), hashOf(memory.bytes())));
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, store.moduleInstanceCount()))
    {
        auto const& instance = store.moduleInstance(static_cast<uint32_t>(index));
        for (auto const global: instance.globals)
        {
            auto const value = store.global(global).value();
            add(thread, std::format("instance {}, a global: {}", index, textOf(value)));
        }
        for (auto const table: instance.tables)
        {
            auto elements = std::string {};
            for (auto const& slot: store.table(table).slots() | std::views::take(64))
                elements += std::format(" {}", textOf(runtime::Value { slot.ref() }));
            add(thread,
                std::format("instance {}, a table of {}:{}", index, store.table(table).size(), elements));
        }
    }
}

std::size_t OutcomeLog::size() const
{
    auto const lock = std::scoped_lock { _mutex };
    auto count = std::size_t { 0 };
    for (auto const& [thread, lines]: _lines)
        count += lines.size();
    return count;
}

std::optional<std::string> OutcomeLog::firstDifference(OutcomeLog const& other) const
{
    auto const lock = std::scoped_lock { _mutex, other._mutex };
    if (_lines.size() != other._lines.size())
        return std::format("{} agents, and {}", _lines.size(), other._lines.size());
    for (auto const& [thread, lines]: _lines)
    {
        auto const name = thread ? std::format("the thread of command {}", *thread) : "the script";
        auto const found = other._lines.find(thread);
        if (found == other._lines.end())
            return std::format("{} ran in one alone", name);
        auto const [left, right] = std::ranges::mismatch(lines, found->second);
        if (left == lines.end() && right == found->second.end())
            continue;
        return std::format("{}, line {}: '{}', and '{}'",
                           name,
                           std::ranges::distance(lines.begin(), left),
                           left == lines.end() ? "nothing" : *left,
                           right == found->second.end() ? "nothing" : *right);
    }
    return std::nullopt;
}

void OutcomeLog::add(std::optional<std::size_t> thread, std::string line)
{
    auto const lock = std::scoped_lock { _mutex };
    _lines[thread].push_back(std::move(line));
}

} // namespace isoline::spectest
