// SPDX-License-Identifier: Apache-2.0
//
// The installed debug server, isoline::dap, used through its headers (mode include-dap of
// ConsumerModes.cmake): the consumer asks find_package() for component dap alone, and the package loads what it
// needs beneath it. Implements a transport, writes a message to it and reads it back. Exits 0 if and only if
// each step gave what it should; otherwise it names the check that failed.

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <expected>
#include <span>
#include <vector>

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Framing.hpp>
#include <isoline/dap/Limits.hpp>

namespace
{

/// A transport that gives back what is written to it, and then ends.
class LoopbackStream final: public isoline::dap::IByteStream
{
  public:
    [[nodiscard]] std::expected<std::size_t, isoline::dap::StreamError> read(
        std::span<std::byte> into) override
    {
        if (_bytes.empty())
            return std::unexpected { isoline::dap::StreamError::Closed };
        auto const count = std::min(into.size(), _bytes.size());
        std::copy_n(_bytes.begin(), count, into.begin());
        _bytes.erase(_bytes.begin(), _bytes.begin() + static_cast<std::ptrdiff_t>(count));
        return count;
    }

    [[nodiscard]] std::expected<void, isoline::dap::StreamError> write(
        std::span<std::byte const> from) override
    {
        _bytes.insert(_bytes.end(), from.begin(), from.end());
        return {};
    }

    void close() noexcept override {}

  private:
    std::vector<std::byte> _bytes; ///< Written and not read yet.
};

/// Reports the failed @p check on stderr.
/// @param check The check, as the source spells it.
/// @return The exit status of a failed run.
int fail(char const* check)
{
    std::fputs("dap-consumer: check failed: ", stderr);
    std::fputs(check, stderr);
    std::fputs("\n", stderr);
    return 1;
}

} // namespace

int main()
{
    auto stream = LoopbackStream {};
    if (!isoline::dap::MessageWriter { stream }.write({ { "type", "event" } }).has_value())
        return fail("write(...).has_value()");
    auto reader = isoline::dap::MessageReader { stream, isoline::dap::Limits {} };
    if (reader.next() != R"({"type":"event","seq":1})")
        return fail("reader.next() == the message");
    if (reader.next() != std::unexpected { isoline::dap::FramingError::Closed })
        return fail("reader.next() == Closed");
    return 0;
}
