// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/FormatterRules.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/symbols/detail/BuiltInRules.hpp>
#include <isoline/symbols/detail/RuleReader.hpp>
#include <isoline/symbols/detail/Rules.hpp>

namespace isoline::symbols
{

FormatterRules::FormatterRules():
    FormatterRules { std::make_shared<detail::RuleSet const>(std::vector<detail::Rule> {}) }
{
}

FormatterRules::FormatterRules(std::shared_ptr<detail::RuleSet const> rules) noexcept:
    _rules { std::move(rules) }
{
}

std::expected<FormatterRules, RuleError> FormatterRules::read(std::string_view json)
{
    return detail::readRules(json).transform([](std::vector<detail::Rule>&& rules) {
        return FormatterRules { std::make_shared<detail::RuleSet const>(std::move(rules)) };
    });
}

FormatterRules const& FormatterRules::builtIn()
{
    // FormatterRules_test.cpp reads them, too, so there is no error to report here.
    static auto const rules = read(detail::builtInRulesText()).value_or(FormatterRules {});
    return rules;
}

std::string_view FormatterRules::builtInText() noexcept
{
    return detail::builtInRulesText();
}

std::size_t FormatterRules::size() const noexcept
{
    return _rules->size();
}

} // namespace isoline::symbols
