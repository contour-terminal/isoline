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

/// Whether a name was given with the parameters of a function.
enum class Parameters : uint8_t
{
    None,
    Given,
};

/// The name of a function as a person asks for it, taken apart.
class QualifiedName
{
  public:
    /// Takes a name apart at each `::` that is not within brackets, and its parameters off.
    /// @param name The name, `Point::length`, `twice<int>`, `::main` or `Point::length(int) const`.
    explicit QualifiedName(std::string_view name);

    /// The parts, from the outermost to the function itself, without blanks that mean nothing.
    /// @return Them; none for a text that is no name.
    [[nodiscard]] std::vector<std::string> const& parts() const noexcept { return _parts; }

    /// Whether the name began with `::`, so that its first part is in nothing.
    [[nodiscard]] bool isFromTheRoot() const noexcept { return _root == Root::Global; }

    /// Whether parameters were taken off, which fits() does not know of.
    /// @return Given if there were some, if only `()`.
    [[nodiscard]] Parameters parameters() const noexcept { return _parameters; }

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
    Parameters _parameters = Parameters::None;
};

} // namespace isoline::symbols::detail
