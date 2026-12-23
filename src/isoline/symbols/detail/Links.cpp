// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Links.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/TypedValue.hpp>

namespace isoline::symbols::detail
{

std::optional<uint64_t> Link::read(uint64_t node) const
{
    // Behind the last address there is nothing.
    if (node > std::numeric_limits<uint64_t>::max() - _offset)
        return std::nullopt;
    return _pointer->at(node + _offset)->asUnsigned();
}

std::expected<void, WalkEnd> ListNodes::check(uint64_t node, std::optional<uint64_t> from) const
{
    if (node == _ends.end.value_or(0))
        return std::unexpected { WalkEnd::Complete };
    // A list with an end of its own has no null in it.
    if (node == 0)
        return std::unexpected { WalkEnd::Damaged };
    auto const back = _previous.has_value() ? _previous->read(node) : _next.read(node);
    if (!back.has_value())
        return std::unexpected { WalkEnd::OutsideMemory };
    auto const expected = from.has_value() ? from : _ends.end;
    if (_previous.has_value() && expected.has_value() && back != expected)
        return std::unexpected { WalkEnd::Damaged };
    return {};
}

std::expected<NodePosition, WalkEnd> ListNodes::first() const
{
    return check(_ends.first, std::nullopt).transform([this] {
        return NodePosition { .way = { _ends.first }, .landmark = _ends.first };
    });
}

std::expected<void, WalkEnd> ListNodes::advance(NodePosition& position, uint64_t& steps) const
{
    if (steps == 0)
        return std::unexpected { WalkEnd::StepLimit };
    --steps;
    auto const node = position.node();
    auto const next = _next.read(node);
    if (!next.has_value())
        return std::unexpected { WalkEnd::OutsideMemory };
    if (auto const checked = check(*next, node); !checked.has_value())
        return checked;
    // Brent's way to notice a circle: the landmark moves after 1, 2, 4… nodes, and so is in the circle and
    // stays long enough at some time.
    if (*next == position.landmark)
        return std::unexpected { WalkEnd::Cycle };
    ++position.index;
    position.way.assign({ node, *next });
    if (++position.sinceLandmark == position.landmarkFor)
    {
        position.landmark = *next;
        position.sinceLandmark = 0;
        position.landmarkFor *= 2;
    }
    return {};
}

bool ListNodes::holds(NodePosition const& position) const
{
    if (position.way.size() < 2)
        return position.node() == _ends.first;
    return _next.read(position.way.front()) == position.node();
}

std::optional<uint64_t> ListNodes::distinct(NodePosition const& position, uint64_t steps) const
{
    // The circle has as many nodes as there were since the landmark. Two walks that far from each other meet
    // where it begins.
    auto const length = position.sinceLandmark + 1;
    auto ahead = std::optional { _ends.first };
    auto behind = std::optional { _ends.first };
    if (length > steps)
        return std::nullopt;
    for ([[maybe_unused]] auto const step: std::views::iota(uint64_t { 0 }, length))
        if (ahead.has_value())
            ahead = _next.read(*ahead);
    for (auto const before: std::views::iota(uint64_t { 0 }, steps - length))
    {
        if (!ahead.has_value() || !behind.has_value())
            return std::nullopt;
        if (*ahead == *behind)
            return before + length;
        ahead = _next.read(*ahead);
        behind = _next.read(*behind);
    }
    return std::nullopt;
}

std::expected<void, WalkEnd> TreeNodes::enter(std::vector<uint64_t>& way, uint64_t node) const
{
    auto next = std::optional { node };
    while (next != uint64_t { 0 })
    {
        if (!next.has_value())
            return std::unexpected { WalkEnd::OutsideMemory };
        // No tree that is in order is so deep.
        if (way.size() == MostTreeDepth || std::ranges::contains(way, *next))
            return std::unexpected { WalkEnd::Cycle };
        if (_links.parent.has_value())
        {
            auto const parent = _links.parent->read(*next);
            if (!parent.has_value())
                return std::unexpected { WalkEnd::OutsideMemory };
            auto const expected = way.empty() ? _header : std::optional { way.back() };
            if (expected.has_value() && parent != expected)
                return std::unexpected { WalkEnd::Damaged };
        }
        way.push_back(*next);
        next = _links.left.read(*next);
    }
    return {};
}

std::expected<NodePosition, WalkEnd> TreeNodes::first() const
{
    if (_root == 0)
        return std::unexpected { WalkEnd::Complete };
    auto position = NodePosition {};
    return enter(position.way, _root).transform([&] { return std::move(position); });
}

std::expected<void, WalkEnd> TreeNodes::advance(NodePosition& position, uint64_t& steps) const
{
    if (steps == 0)
        return std::unexpected { WalkEnd::StepLimit };
    auto way = position.way;
    auto const right = _links.right.read(way.back());
    if (!right.has_value())
        return std::unexpected { WalkEnd::OutsideMemory };
    if (*right != 0)
    {
        if (auto const entered = enter(way, *right); !entered.has_value())
            return entered;
    }
    else
    {
        // Up to the first node that this one is to the left of.
        auto child = way.back();
        way.pop_back();
        while (!way.empty() && _links.right.read(way.back()) == child)
        {
            child = way.back();
            way.pop_back();
        }
        if (way.empty())
            return std::unexpected { WalkEnd::Complete };
    }
    auto const [shorter, longer] = std::ranges::minmax({ way.size(), position.way.size() });
    steps -= std::min<uint64_t>(steps, std::max<uint64_t>(1, longer - shorter));
    position.way = std::move(way);
    ++position.index;
    return {};
}

bool TreeNodes::holds(NodePosition const& position) const
{
    return position.way.front() == _root
           && std::ranges::adjacent_find(position.way, [this](uint64_t above, uint64_t node) {
                  return _links.left.read(above) != node && _links.right.read(above) != node;
              }) == position.way.end();
}

std::optional<uint64_t> TreeNodes::distinct(NodePosition const& /*position*/, uint64_t /*steps*/) const
{
    return std::nullopt;
}

std::optional<NodePosition> Cursors::nearest(INodes const& nodes,
                                             std::optional<uint64_t> size,
                                             uint64_t index)
{
    if (nodes.head() != _head || size != _size)
        _kept.clear();
    _head = nodes.head();
    _size = size;
    std::erase_if(_kept, [&](NodePosition const& each) { return each.index <= index && !nodes.holds(each); });
    auto candidates =
        _kept | std::views::filter([&](NodePosition const& each) { return each.index <= index; });
    auto const best = std::ranges::max_element(candidates, {}, &NodePosition::index);
    return best != candidates.end() ? std::optional { *best } : std::nullopt;
}

void Cursors::keep(NodePosition const& position)
{
    std::erase_if(_kept, [&](NodePosition const& each) { return each.index == position.index; });
    if (_kept.size() == MostKept)
        _kept.erase(_kept.begin());
    _kept.push_back(position);
}

NodePage pageOf(INodes const& nodes,
                std::optional<uint64_t> size,
                uint64_t first,
                uint32_t count,
                Cursors& cursors,
                uint64_t steps)
{
    auto page = NodePage {};
    if (size.has_value() && first >= *size)
        return page;
    if (count == 0)
        return { .end = WalkEnd::PageFull };
    auto start = cursors.nearest(nodes, size, first);
    if (!start.has_value())
    {
        auto beginning = nodes.first();
        if (!beginning.has_value())
        {
            auto const isShort = beginning.error() == WalkEnd::Complete && size.has_value();
            return { .end = isShort ? WalkEnd::Damaged : beginning.error() };
        }
        start = *std::move(beginning);
    }
    auto position = *std::move(start);
    while (true)
    {
        if (position.index == first)
            cursors.keep(position);
        if (position.index >= first)
            page.nodes.push_back(position.node());
        auto const isFull = page.nodes.size() == count;
        if (auto const moved = nodes.advance(position, steps); !moved.has_value())
        {
            page.end = moved.error();
            if (page.end == WalkEnd::StepLimit)
            {
                cursors.keep(position);
                page.end = isFull ? WalkEnd::PageFull : WalkEnd::StepLimit;
            }
            else if (page.end == WalkEnd::Complete && size.has_value() && position.index + 1 != *size)
                page.end = WalkEnd::Damaged;
            else if (page.end == WalkEnd::Cycle)
            {
                // The circle may have been noticed after some of its nodes had come again.
                auto const distinct = nodes.distinct(position, steps);
                if (distinct.has_value() && *distinct < first + page.nodes.size())
                    page.nodes.resize(static_cast<std::size_t>(*distinct - std::min(*distinct, first)));
            }
            return page;
        }
        if (position.index == size)
        {
            page.end = WalkEnd::SizeReached;
            return page;
        }
        if (isFull)
        {
            cursors.keep(position);
            page.end = WalkEnd::PageFull;
            return page;
        }
    }
}

} // namespace isoline::symbols::detail
