// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/CallRecorder.hpp>

#include <array>
#include <cstddef>
#include <new>

namespace isoline::wasi
{

namespace
{
    /// The word of each direction in a line, by its value.
    constexpr auto DirectionWords = std::to_array<std::string_view>({ "import", "export" });
} // namespace

void CallLog::reached(component::api::typed::BoundFunction const& function) noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    try
    {
        _reached.emplace(function.path, function.direction);
    }
    catch (std::bad_alloc const&)
    {
        // A record lost to memory exhaustion only makes the coverage report stricter: never the call's
        // failure.
        return;
    }
}

std::string CallLog::lines() const
{
    auto const lock = std::scoped_lock { _mutex };
    auto text = std::string {};
    for (auto const& [path, direction]: _reached)
    {
        text += path;
        text += ' ';
        text += DirectionWords[static_cast<std::size_t>(direction)];
        text += '\n';
    }
    return text;
}

std::size_t CallLog::size() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _reached.size();
}

} // namespace isoline::wasi
