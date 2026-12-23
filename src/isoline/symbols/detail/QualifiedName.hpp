// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::symbols::detail
{

/// What stands in a name for a namespace that has none.
inline constexpr auto AnonymousNamespace = std::string_view { "(anonymous namespace)" };

/// A name without its template arguments, `twice` of `twice<int>`. An operator's own angle brackets are none:
/// `operator<`, `operator->` and `operator<=>` stay as they are.
/// @param part One part of a name, without what it is in.
/// @return A view into it; all of it if it has none.
[[nodiscard]] std::string_view withoutArguments(std::string_view part) noexcept;

/// The name of a function as a person asks for it, taken apart.
class QualifiedName
{
  public:
    /// Takes a name apart at each `::` that is not within brackets.
    /// @param name The name, `Point::length`, `twice<int>` or `::main`.
    explicit QualifiedName(std::string_view name);

    /// The parts, from the outermost to the function itself, without blanks that mean nothing.
    /// @return Them; none for a text that is no name.
    [[nodiscard]] std::vector<std::string> const& parts() const noexcept { return _parts; }

    /// Whether a function is meant.
    ///
    /// The name may leave out what the function is in, from the outermost on, a namespace without a name
    /// anywhere, and the template arguments of any part. One that begins with `::` leaves out nothing but
    /// the last two.
    /// @param function The function's whole name, taken apart.
    /// @return true if it is.
    [[nodiscard]] bool fits(QualifiedName const& function) const;

  private:
    /// Where the outermost part is to be found.
    enum class Root : uint8_t
    {
        Anywhere, ///< In any namespace or type.
        Global,   ///< In none: the name began with `::`.
    };

    std::vector<std::string> _parts;
    Root _root = Root::Anywhere;
};

} // namespace isoline::symbols::detail
