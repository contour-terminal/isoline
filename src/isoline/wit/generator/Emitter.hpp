// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace isoline::wit::generator
{

/// Writes generated C++ line by line, indenting by four spaces per open block. Deterministic: the text is
/// exactly what was written, LF line ends.
class Emitter
{
  public:
    /// Writes @p text as one line at the current indentation; an empty one as an empty line.
    void line(std::string_view text);

    /// Writes @p head, then `{`, and indents what follows.
    void open(std::string_view head);

    /// Ends the innermost block with @p tail.
    void close(std::string_view tail = "}");

    /// The text written, which the emitter no longer holds.
    [[nodiscard]] std::string take();

  private:
    std::string _text;
    std::size_t _depth = 0;
};

} // namespace isoline::wit::generator
