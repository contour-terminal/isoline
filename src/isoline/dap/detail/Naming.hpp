// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/FrameNames.hpp>
#include <isoline/dap/detail/References.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

/// The expressions that lead to what is in a scope or a value: a variable's `evaluateName`, which a person
/// adds to the watches.
///
/// It gives one only where the expression, evaluated now, leads to the same place as the child without a
/// doubt. A shadowed variable, the second of two children of one name, and what no expression can say have
/// none. That the expression of the container leads to it is proven once; of each child only the step.
class Naming
{
  public:
    /// Of what has no expression itself: nothing in it has one.
    Naming() = default;

    /// Of a scope: each variable is looked up by its name alone.
    /// @param views The views of the frame (IStoppedFrames::views()).
    /// @param limits Limits::evaluateNameBytes, namedChildren and namedElements.
    /// @param isGivenUp Whether nobody waits for the names any more: then there are none.
    [[nodiscard]] static Naming ofScope(std::vector<FrameView> views,
                                        Limits const& limits,
                                        std::function<bool()> isGivenUp);

    /// Of a value.
    /// @param views As for ofScope().
    /// @param limits As for ofScope().
    /// @param text The expression that led to it before.
    /// @param value What is there now.
    /// @param proof Whether it does so still.
    /// @param isGivenUp As for ofScope().
    /// @return With nothing to give where the expression leads elsewhere now.
    [[nodiscard]] static Naming ofValue(std::vector<FrameView> views,
                                        Limits const& limits,
                                        std::string_view text,
                                        symbols::Value const& value,
                                        Proof proof,
                                        std::function<bool()> isGivenUp);

    /// Of what a pointer leads to: its members are `pointer->member`.
    /// @param views As for ofScope().
    /// @param limits As for ofScope().
    /// @param text The expression of the pointer.
    /// @param pointer The pointer.
    /// @param proof As for ofValue().
    /// @param isGivenUp As for ofScope().
    /// @return As ofValue().
    [[nodiscard]] static Naming ofTarget(std::vector<FrameView> views,
                                         Limits const& limits,
                                         std::string_view text,
                                         symbols::Value const& pointer,
                                         Proof proof,
                                         std::function<bool()> isGivenUp);

    /// The expression of a child.
    /// @param index Its number in the container.
    /// @param own The name its source gave it, whole.
    /// @param child The child.
    /// @return It; nothing where none is certain.
    [[nodiscard]] std::optional<std::string> nameOf(uint64_t index,
                                                    std::string_view own,
                                                    symbols::Value const& child) const;

  private:
    /// How a member follows the container's expression.
    enum class Step : uint8_t
    {
        None,  ///< Not at all: there is no expression.
        Alone, ///< It has none: the name stands alone.
        Dot,
        Arrow,
    };

    Naming(Step step, std::vector<FrameView> views, Limits const& limits, std::function<bool()> isGivenUp):
        _step { step }, _views { std::move(views) }, _limits { limits }, _isGivenUp { std::move(isGivenUp) }
    {
    }

    /// Names it by an expression, if that leads to the value.
    [[nodiscard]] static Naming proven(Step step,
                                       std::vector<FrameView> views,
                                       Limits const& limits,
                                       std::string_view text,
                                       symbols::Value const& value,
                                       Proof proof,
                                       std::function<bool()> isGivenUp);

    /// The expression of a child, of @p text for the container.
    [[nodiscard]] std::string stepFrom(std::string_view text, std::string_view own) const;

    /// Whether an expression leads to a value for sure.
    /// @param lookup What a name in it means.
    [[nodiscard]] static bool leadsTo(symbols::Value const& value,
                                      std::string_view text,
                                      symbols::NameLookup const& lookup,
                                      std::vector<FrameView> const& views,
                                      std::function<bool()> const& isGivenUp);

    Step _step = Step::None;
    std::vector<FrameView> _views {};
    Limits _limits {};
    std::function<bool()> _isGivenUp {};    ///< Whether nobody waits for the names any more.
    std::string _text {};                   ///< The expression that steps are made from.
    std::optional<symbols::Value> _base {}; ///< What that leads to; nothing for a scope.
};

} // namespace isoline::dap::detail
