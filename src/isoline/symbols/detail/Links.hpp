// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <utility>
#include <vector>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/TypedValue.hpp>

namespace isoline::symbols::detail
{

/// How many nodes one question may go through.
inline constexpr auto MostSteps = uint64_t { 1'000'000 };

/// How far below the root of a tree a node may be. A balanced one of 2^64 nodes is no deeper.
inline constexpr auto MostTreeDepth = std::size_t { 128 };

/// A pointer that every node of a container has at the same place.
class Link
{
  public:
    /// @param pointer The pointer of some node.
    /// @param offset How far behind the start of a node it is.
    Link(TypedValuePtr pointer, uint64_t offset) noexcept: _pointer { std::move(pointer) }, _offset { offset }
    {
    }

    /// Reads it.
    /// @param node The address of a node.
    /// @return Where it leads; nothing if it cannot be read.
    [[nodiscard]] std::optional<uint64_t> read(uint64_t node) const;

  private:
    TypedValuePtr _pointer; ///< Never null.
    uint64_t _offset;
};

/// A node of a container, and how to go on from there.
struct NodePosition
{
    uint64_t index = 0; ///< Which node it is, from 0.
    /// The way to the node, which is the last one: for a tree the nodes from the root on, for a list the one
    /// before, if there is one.
    std::vector<uint64_t> way {};
    uint64_t landmark = 0;      ///< For a list: a node met before. Meeting it again shows a circle.
    uint64_t sinceLandmark = 0; ///< How many nodes ago that was.
    uint64_t landmarkFor = 1;   ///< After how many nodes there is another one.

    /// The address of the node.
    [[nodiscard]] uint64_t node() const { return way.back(); }
};

/// The nodes of a container in their order. Nothing in the guest is trusted: a node is one only if it can be
/// read and, where nodes know the one they are reached from, says so.
class INodes
{
  public:
    INodes() = default;
    INodes(INodes const&) = delete;
    INodes& operator=(INodes const&) = delete;
    INodes(INodes&&) = delete;
    INodes& operator=(INodes&&) = delete;
    virtual ~INodes() = default;

    /// Where the container's own pointer leads.
    [[nodiscard]] virtual uint64_t head() const = 0;

    /// Goes to the first node.
    /// @return It; WalkEnd::Complete if there is none, or what is wrong.
    [[nodiscard]] virtual std::expected<NodePosition, WalkEnd> first() const = 0;

    /// Goes to the next node.
    /// @param position The node to leave; unchanged where there is no next one.
    /// @param steps How many nodes may still be read, of which it takes some.
    /// @return Nothing; WalkEnd::Complete behind the last one, or what is wrong.
    [[nodiscard]] virtual std::expected<void, WalkEnd> advance(NodePosition& position,
                                                               uint64_t& steps) const = 0;

    /// Whether a position is still what it was when the guest had not changed yet.
    /// @param position One from first() or advance(), of an object like this one.
    [[nodiscard]] virtual bool holds(NodePosition const& position) const = 0;

    /// How many nodes there are before the first one comes again.
    /// @param position The one from which advance() gave WalkEnd::Cycle.
    /// @param steps How many nodes may still be read.
    /// @return Their count; nothing if it cannot be told.
    [[nodiscard]] virtual std::optional<uint64_t> distinct(NodePosition const& position,
                                                           uint64_t steps) const = 0;
};

/// The nodes of a list.
class ListNodes final: public INodes
{
  public:
    /// Where a list begins and ends.
    struct Ends
    {
        uint64_t first = 0;             ///< Where the pointer to the first node leads.
        std::optional<uint64_t> end {}; ///< What stands behind the last node, instead of null.
    };

    /// @param ends Where it begins and ends.
    /// @param next The pointer to the next node.
    /// @param previous The pointer to the one before, which of the first node leads to the list's end.
    ListNodes(Ends const& ends, Link next, std::optional<Link> previous) noexcept:
        _ends { ends }, _next { std::move(next) }, _previous { std::move(previous) }
    {
    }

    [[nodiscard]] uint64_t head() const override { return _ends.first; }
    [[nodiscard]] std::expected<NodePosition, WalkEnd> first() const override;
    [[nodiscard]] std::expected<void, WalkEnd> advance(NodePosition& position,
                                                       uint64_t& steps) const override;
    [[nodiscard]] bool holds(NodePosition const& position) const override;
    [[nodiscard]] std::optional<uint64_t> distinct(NodePosition const& position,
                                                   uint64_t steps) const override;

  private:
    /// Whether a pointer leads to a node.
    /// @param from The node it was read from; nothing for the list's own.
    [[nodiscard]] std::expected<void, WalkEnd> check(uint64_t node, std::optional<uint64_t> from) const;

    Ends _ends;
    Link _next;
    std::optional<Link> _previous;
};

/// The nodes of a tree, from the leftmost to the rightmost.
class TreeNodes final: public INodes
{
  public:
    /// The pointers of a node.
    struct Links
    {
        Link left;                     ///< To those before it.
        Link right;                    ///< To those behind it.
        std::optional<Link> parent {}; ///< To the one above.
    };

    /// @param root Where the pointer to the topmost node leads.
    /// @param header What the topmost node has as its parent; nothing if that is not known.
    /// @param links The pointers of a node.
    TreeNodes(uint64_t root, std::optional<uint64_t> header, Links links) noexcept:
        _root { root }, _header { header }, _links { std::move(links) }
    {
    }

    [[nodiscard]] uint64_t head() const override { return _root; }
    [[nodiscard]] std::expected<NodePosition, WalkEnd> first() const override;
    [[nodiscard]] std::expected<void, WalkEnd> advance(NodePosition& position,
                                                       uint64_t& steps) const override;
    [[nodiscard]] bool holds(NodePosition const& position) const override;
    [[nodiscard]] std::optional<uint64_t> distinct(NodePosition const& position,
                                                   uint64_t steps) const override;

  private:
    /// Goes to a node and from there to the left as far as it goes.
    [[nodiscard]] std::expected<void, WalkEnd> enter(std::vector<uint64_t>& way, uint64_t node) const;

    uint64_t _root;
    std::optional<uint64_t> _header;
    Links _links;
};

/// Positions kept from the pages given before, so that a page costs no walk from the first node. Each is
/// checked before it is used, as the guest may have been changed.
class Cursors
{
  public:
    /// Finds the position to walk to a node from.
    /// @param nodes The nodes.
    /// @param size How many the container says it has.
    /// @param index Which one is wanted.
    /// @return The last one kept that is not behind it; nothing if there is none.
    [[nodiscard]] std::optional<NodePosition> nearest(INodes const& nodes,
                                                      std::optional<uint64_t> size,
                                                      uint64_t index);

    /// Keeps a position.
    /// @param position One of the nodes nearest() was called with last.
    void keep(NodePosition const& position);

  private:
    /// How many are kept: for clients that look at several places of a container.
    static constexpr auto MostKept = std::size_t { 16 };

    std::vector<NodePosition> _kept; ///< The oldest first.
    uint64_t _head = 0;              ///< What the container was like.
    std::optional<uint64_t> _size;
};

/// Some nodes of a container.
struct NodePage
{
    std::vector<uint64_t> nodes {};  ///< Their addresses.
    WalkEnd end = WalkEnd::Complete; ///< Why there are no more of them.
};

/// Reads the addresses of some nodes.
/// @param nodes The nodes.
/// @param size How many the container says it has.
/// @param first The first one, from 0.
/// @param count How many at most.
/// @param cursors What the pages before have left.
/// @param steps How many nodes may be read. Where these do not suffice, another call goes on from there.
/// @return The nodes and why they end. One that comes again is given once, if the circle is noticed in time.
[[nodiscard]] NodePage pageOf(INodes const& nodes,
                              std::optional<uint64_t> size,
                              uint64_t first,
                              uint32_t count,
                              Cursors& cursors,
                              uint64_t steps = MostSteps);

} // namespace isoline::symbols::detail
