// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include <isoline/dap/Protocol.hpp>
#include <isoline/json/Value.hpp>

namespace isoline::dap::detail
{

/// Lines and columns between here, where the first is 1, and a client, who says at which number it begins.
class ClientPositions
{
  public:
    /// @param client What the client can do.
    explicit ClientPositions(ClientFeatures const& client) noexcept:
        _firstLine { firstOf(client, ClientFeature::LinesStartAt1) },
        _firstColumn { firstOf(client, ClientFeature::ColumnsStartAt1) }
    {
    }

    /// The client's number of a line, and of a column.
    [[nodiscard]] int64_t lineTo(uint32_t line) const noexcept { return int64_t { line } - 1 + _firstLine; }
    [[nodiscard]] int64_t columnTo(uint32_t column) const noexcept
    {
        // Column 0 is one that is not known: the line's first.
        return (column == 0 ? 0 : int64_t { column } - 1) + _firstColumn;
    }

    /// The line of a client's number. It may be none: 0, or less.
    [[nodiscard]] int64_t lineFrom(int64_t line) const noexcept
    {
        // The largest number is no line either way, and stays what it is.
        return line == std::numeric_limits<int64_t>::max() ? line : line + 1 - _firstLine;
    }

    /// The protocol's `Source` of a file.
    /// @param path Its path, as the client has it.
    [[nodiscard]] static json::Object sourceOf(std::string const& path)
    {
        // The file's name is what follows the last separator, of either system.
        return { { "name", path.substr(path.find_last_of("/\\") + 1) }, { "path", path } };
    }

  private:
    [[nodiscard]] static int64_t firstOf(ClientFeatures const& client, ClientFeature startsAt1) noexcept
    {
        return client[static_cast<std::size_t>(startsAt1)] == Support::Yes ? 1 : 0;
    }

    int64_t _firstLine;
    int64_t _firstColumn;
};

} // namespace isoline::dap::detail
