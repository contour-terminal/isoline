// SPDX-License-Identifier: Apache-2.0
//
// The installed debug server, isoline::dap, used through its headers (mode include-dap of
// ConsumerModes.cmake): the consumer asks find_package() for component dap alone, and the package loads core
// and json beneath it. Implements a transport and reads from it. Exits 0 if and only if each step gave what
// it should; otherwise it names the check that failed.

#include <array>
#include <cstddef>
#include <cstdio>
#include <expected>
#include <span>

#include <isoline/dap/ByteStream.hpp>

namespace
{

/// A transport whose client has gone.
class ClosedStream final: public isoline::dap::IByteStream
{
  public:
    [[nodiscard]] std::expected<std::size_t, isoline::dap::StreamError> read(
        std::span<std::byte> /*into*/) override
    {
        return std::unexpected { isoline::dap::StreamError::Closed };
    }

    [[nodiscard]] std::expected<void, isoline::dap::StreamError> write(
        std::span<std::byte const> /*from*/) override
    {
        return std::unexpected { isoline::dap::StreamError::Closed };
    }

    void close() noexcept override {}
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
    auto stream = ClosedStream {};
    auto buffer = std::array<std::byte, 16> {};
    if (stream.read(buffer) != std::unexpected { isoline::dap::StreamError::Closed })
        return fail("stream.read(buffer) == Closed");
    return 0;
}
