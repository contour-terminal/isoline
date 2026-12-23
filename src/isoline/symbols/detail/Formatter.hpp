// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <functional>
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

/// What the formatted values of one stop share: the rules, and the node types that were found.
class FormatContext
{
  public:
    /// @param formatters The rules of the user and of the embedder.
    explicit FormatContext(Formatters formatters): _formatters { std::move(formatters) } {}

    /// Finds the rule for a type.
    /// @param typeName The type's name, as ITypedValue::plainTypeName() gives it.
    /// @return It, as long as this object lives; nothing if there is none.
    [[nodiscard]] std::optional<RuleSet::Match> ruleFor(std::string_view typeName) const;

    /// An object of a type that a rule names, to make others of by ITypedValue::at().
    /// @param holder The container.
    /// @param holderType The name of its type.
    /// @param name The name of the wanted type.
    /// @return One at address 0; null if there is no such type.
    [[nodiscard]] TypedValuePtr prototype(ITypedValue& holder,
                                          std::string_view holderType,
                                          std::string const& name);

  private:
    /// How many types are kept.
    static constexpr auto MostPrototypes = std::size_t { 256 };

    Formatters _formatters;
    /// By the name of the holder's type and its own: finding a type goes through all of a unit.
    std::map<std::string, TypedValuePtr, std::less<>> _prototypes;
};

/// A value as the rules show it, and its children alike. One without a rule, or whose rule does not fit its
/// type, is shown as the language has it.
/// @param context The rules.
/// @param value The value; not null.
/// @return It.
[[nodiscard]] Value formatted(std::shared_ptr<FormatContext> context, TypedValuePtr value);

} // namespace isoline::symbols::detail
