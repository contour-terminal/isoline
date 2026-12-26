// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/Limits.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

/// What a reference leads to, by the way that led there, so that it can be read again.
struct Origin
{
    /// The kind of way.
    enum class Kind : uint8_t
    {
        Scope,  ///< A scope of a frame.
        Child,  ///< A child of a scope or a value.
        Raw,    ///< A value as its language has it, without the formatter that shows it.
        More,   ///< No value: the children of a scope or a value from one on.
        Result, ///< What an expression leads to in a frame.
    };

    Kind kind = Kind::Scope; ///< Which kind it is.
    int64_t parent = 0;      ///< The reference it begins at; for isRoot() the frame's place in the stack.
    uint64_t index = 0; ///< The number of the scope, child or expression, or of the first child; 0 for Raw.

    /// Whether the way begins with it, in a frame.
    [[nodiscard]] bool isRoot() const noexcept { return kind == Kind::Scope || kind == Kind::Result; }

    /// Orders ways: only to look for one.
    [[nodiscard]] auto operator<=>(Origin const&) const = default;
};

/// Whether an expression has to be evaluated to know that it leads to a value.
enum class Proof : uint8_t
{
    Given,  ///< No: it was, and nothing was written since.
    Needed, ///< Yes.
};

/// Why there is no such reference.
enum class ReferenceError : uint8_t
{
    Unknown,       ///< It was never given.
    Stale,         ///< It was given at an earlier stop.
    StopIsFull,    ///< The stop has as many as it may have (Limits::referencesOfStop).
    SessionIsFull, ///< The session has used all numbers there are (Limits::references).
};

/// A child that a client was shown.
struct SentChild
{
    uint64_t index = 0; ///< Its number in its container.
    /// The name its source gave it, as a person is shown it. Another child may have the same.
    std::string own {};
    std::size_t whole = 0;                       ///< A hash of the name before it was cut.
    std::optional<symbols::ValuePlace> place {}; ///< Where it was when the client was shown it last.

    /// Whether a child that is there now can be it.
    /// @param name The name the source gives that one.
    [[nodiscard]] bool isNamed(std::string_view name) const noexcept { return hashOf(name) == whole; }

    /// The hash of a name.
    [[nodiscard]] static std::size_t hashOf(std::string_view name) noexcept
    {
        return std::hash<std::string_view> {}(name);
    }
};

/// The references of one stop, which a client opens scopes and values by.
///
/// Their numbers rise over the whole session and are never used again, so one of an earlier stop is known as
/// such and leads nowhere. What they lead to is a way from a scope of a frame, and the value that was read
/// there: after a write to the guest the values are dropped, and read again by the way.
class References
{
  public:
    /// @param limits How many there may be: Limits::referencesOfStop of one stop, the names of children
    ///               included, and Limits::references of all. A name is cut to Limits::nameBytes.
    explicit References(Limits const& limits) noexcept:
        _mostOfStop { limits.referencesOfStop }, _most { limits.references }, _nameBytes { limits.nameBytes }
    {
    }

    /// The reference for a way: the one it has, or a new one.
    /// @param origin The way, whose parent is a live reference or a frame.
    /// @param value What is there now; nothing for what is no value.
    /// @return Its number, at least 1; StopIsFull or SessionIsFull.
    [[nodiscard]] std::expected<int64_t, ReferenceError> add(Origin const& origin,
                                                             std::optional<symbols::Value> value);

    /// The way to what a reference leads to.
    /// @param reference Any number: a client sends it.
    /// @return It; Unknown or Stale.
    [[nodiscard]] std::expected<Origin, ReferenceError> find(int64_t reference) const;

    /// The value that was read for a reference.
    ///
    /// Precondition (checked): find() gives something for it.
    /// @param reference The reference.
    /// @return It; nothing where there is none, or it was dropped.
    [[nodiscard]] std::optional<symbols::Value> const& valueOf(int64_t reference) const;

    /// Keeps the value that was read for a reference, once more.
    ///
    /// Precondition (checked): find() gives something for it.
    void keep(int64_t reference, symbols::Value value);

    /// Notes the expression that leads to what a way leads to, for the names of what is in it.
    /// @param origin The way. One without a reference has nothing in it: then nothing is noted.
    /// @param expression The expression; empty for none.
    void setExpression(Origin const& origin, std::string expression);

    /// The expression noted last for a reference. The program may have changed since.
    ///
    /// Precondition (checked): find() gives something for it.
    [[nodiscard]] std::string const& expressionOf(int64_t reference) const
    {
        return _entries[placeOf(reference)].expression;
    }

    /// Whether the guest may have been written to since that expression was noted.
    ///
    /// Precondition (checked): find() gives something for it.
    [[nodiscard]] Proof proofOf(int64_t reference) const { return _entries[placeOf(reference)].proof; }

    /// The name a client is shown a child by. It is the child's own, cut if it is long, or if another child
    /// of its container is shown by that already, `name (2)`, `name (3)` and so on. It stays the same as long
    /// as the child's own does.
    /// @param container The scope or value the child is in.
    /// @param index The child's number there.
    /// @param own Its own name.
    /// @param place Where it is now, which childNamed() gives until it is shown again.
    /// @return The name; StopIsFull.
    [[nodiscard]] std::expected<std::string, ReferenceError> nameOf(
        int64_t container,
        uint64_t index,
        std::string_view own,
        std::optional<symbols::ValuePlace> const& place = std::nullopt);

    /// The child that a client was shown by a name.
    /// @param container The scope or value it is in.
    /// @param shown What nameOf() gave.
    /// @return It; nothing where no child has the name.
    [[nodiscard]] std::optional<SentChild> childNamed(int64_t container, std::string_view shown) const;

    /// Drops every value, after a write to the guest: none may be used any more. The references stay.
    void dropValues() noexcept;

    /// Forgets all of them, as the stop is over.
    void clear() noexcept;

  private:
    /// A reference that was given.
    struct Entry
    {
        Origin origin;                       ///< The way to it.
        std::optional<symbols::Value> value; ///< What was read there.
        std::string expression {};           ///< expressionOf().
        Proof proof = Proof::Needed;         ///< proofOf().
    };

    /// A child as a client was shown it, beside the name it was shown by.
    struct Child
    {
        uint64_t index = 0;                          ///< SentChild::index.
        std::size_t ownSize = 0;                     ///< How much of the name shown is SentChild::own.
        std::size_t whole = 0;                       ///< SentChild::whole.
        std::optional<symbols::ValuePlace> place {}; ///< SentChild::place.
        uint64_t lastRepetition = 1;                 ///< The last number given to another child of this name.
    };

    /// The children by the names shown.
    using Children = std::map<std::string, Child, std::less<>>;

    /// The children of a container as a client was shown them.
    struct Names
    {
        Children children {};                              ///< Each has its name here alone.
        std::map<uint64_t, Children::iterator> byIndex {}; ///< The same by their numbers.
    };

    /// Whether the stop may have one more reference or name.
    [[nodiscard]] bool hasRoom() const noexcept { return _entries.size() + _named < _mostOfStop; }

    /// The entry of a reference that is live.
    [[nodiscard]] std::size_t placeOf(int64_t reference) const noexcept;

    std::size_t _mostOfStop;               ///< Limits::referencesOfStop.
    std::size_t _most;                     ///< Limits::references.
    std::size_t _nameBytes;                ///< Limits::nameBytes.
    int64_t _first = 1;                    ///< The first number of this stop.
    std::vector<Entry> _entries {};        ///< Those of this stop, by their numbers from there on.
    std::map<Origin, int64_t> _numbers {}; ///< The numbers of the ways.
    std::map<int64_t, Names> _names {};    ///< The names of children, by their containers.
    std::size_t _named = 0;                ///< How many there are.
};

} // namespace isoline::dap::detail
