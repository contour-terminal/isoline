// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Rules.hpp>
#include <isoline/symbols/detail/TypedValue.hpp>

namespace isoline::symbols::detail
{

/// The text of a value whose rule fits its type, but not what the guest has there now.
inline constexpr auto DamagedText = std::string_view { "damaged, or not constructed" };

/// The text for values that are nested too deeply, or are too many, for one text.
inline constexpr auto OmittedText = std::string_view { "\u2026" };

/// Why a value is not available whose Wasm local has the value of another variable by now, for a person.
inline constexpr auto OverwrittenText =
    std::string_view { "it was overwritten: the optimiser has put another value where this one was; code "
                       "compiled with -O0 keeps it" };

/// Why one is not available whose Wasm local was written since the debug information began to name it.
inline constexpr auto MaybeOverwrittenText = std::string_view {
    "it may have been overwritten: the optimiser has written to the place where this one was, and the debug "
    "information does not say what; code compiled with -O0 keeps it"
};

/// Why one is not available where nobody can tell whether that has happened.
inline constexpr auto UnjudgedText =
    std::string_view { "it may have been overwritten: the optimiser uses a place for several values, and the "
                       "function is too large to "
                       "find out "
                       "within SymbolOptions::memoryBudget" };

/// What the formatted values of one stop share: the rules, and the node types that were found.
class FormatContext
{
  public:
    /// @param formatters The rules of the user and of the embedder.
    explicit FormatContext(Formatters formatters): _formatters { std::move(formatters) } {}

    /// A rule and where it is from.
    struct Choice
    {
        RuleSet::Match match {};
        std::string origin {}; ///< Whose rules, for a person.
    };

    /// Finds the rule for a type.
    /// @param typeName The type's name, as ITypedValue::plainTypeName() gives it.
    /// @return It, as long as this object lives; nothing if there is none.
    [[nodiscard]] std::optional<Choice> ruleFor(std::string_view typeName) const;

    /// An object of a type that a rule names, to make others of by ITypedValue::at().
    /// @param holder The container.
    /// @param name The name of the wanted type.
    /// @return One at address 0; null if there is no such type, or if it cannot be told which.
    [[nodiscard]] TypedValuePtr prototype(ITypedValue& holder, std::string const& name);

    /// Whether the program names a type that a condition asks for.
    /// @param holder The value that the condition is about.
    /// @param condition The condition, a rule's own.
    /// @param pattern Its pattern, with the arguments in it.
    [[nodiscard]] bool exists(ITypedValue& holder, Condition const& condition, std::string const& pattern);

  private:
    /// How many types are kept.
    static constexpr auto MostPrototypes = std::size_t { 256 };

    Formatters _formatters;
    /// By the holder's type and the name: finding a type goes through all of a unit.
    std::map<std::pair<uint64_t, std::string>, TypedValuePtr> _prototypes;
    /// By the holder's type and the condition: the answer goes through the names of all instances.
    std::map<std::pair<uint64_t, Condition const*>, bool> _exists;
};

/// A value as the rules show it, and its children alike. One without a rule, or whose rule does not fit its
/// type, is shown as the language has it.
/// @param context The rules.
/// @param value The value; not null.
/// @return It.
[[nodiscard]] Value formatted(std::shared_ptr<FormatContext> context, TypedValuePtr value);

} // namespace isoline::symbols::detail
