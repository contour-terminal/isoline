// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::symbols::detail
{

/// The types a rule is for: a type's name in which `*` stands for any one template argument, and `**` at the
/// end of the arguments for any number of further ones, also none. `X[N]` counts as a name with the arguments
/// X and N, so that `char[*]` is an array of any size and `*[]` an array without one.
class TypePattern
{
  public:
    /// How exactly a pattern describes a type: the lesser one is the more exact.
    struct Vagueness
    {
        uint32_t rests = 0; ///< How many `**` it has.
        uint32_t anys = 0;  ///< How many `*` it has.

        /// By `**`, then by `*`.
        [[nodiscard]] auto operator<=>(Vagueness const&) const = default;
    };

    /// Reads a pattern.
    /// @param text The pattern, however it is spaced.
    /// @return It; or what is wrong with it, for a person.
    [[nodiscard]] static std::expected<TypePattern, std::string> parse(std::string_view text);

    /// Compares it with a type.
    /// @param name The type's name, as ITypedValue::plainTypeName() gives it.
    /// @return What each `*` stands for, in their order; nothing for a type it does not describe.
    [[nodiscard]] std::optional<std::vector<std::string>> match(std::string_view name) const;

    /// How exact it is.
    [[nodiscard]] Vagueness vagueness() const noexcept { return _vagueness; }

    /// What keyOf() gives for every type it describes.
    /// @return It; empty for the pattern `*`, which describes any type.
    [[nodiscard]] std::string const& key() const noexcept { return _root.text; }

    /// What to look patterns up by.
    /// @param name The name of a type.
    /// @return The name without its template arguments, `[]` for an array.
    [[nodiscard]] static std::string keyOf(std::string_view name);

  private:
    /// What a part of a pattern is.
    enum class Part : uint8_t
    {
        Any,   ///< `*`.
        Rest,  ///< `**`.
        Exact, ///< A name to compare as a whole.
        Split, ///< A name with arguments to compare one by one.
    };

    /// A part of a pattern.
    struct Node
    {
        Part part = Part::Exact;
        std::string text {};            ///< The name, for a Split one without its arguments.
        std::vector<Node> arguments {}; ///< Of a Split one.
    };

    /// How deeply arguments may be nested.
    static constexpr auto MostDepth = uint32_t { 32 };

    TypePattern() = default;

    [[nodiscard]] std::expected<Node, std::string> parse(std::string_view text, uint32_t depth);
    [[nodiscard]] static bool matches(Node const& node,
                                      std::string_view name,
                                      std::vector<std::string>& found);

    Node _root;
    Vagueness _vagueness;
};

} // namespace isoline::symbols::detail
