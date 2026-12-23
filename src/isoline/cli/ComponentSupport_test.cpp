// SPDX-License-Identifier: Apache-2.0
// What `run` and `serve` share for a component: here, serve's call log, written as it grows.
#include <core/async/Task.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <expected>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>

using isoline::cli::WrittenCallLog;
using isoline::cli::testing::MemoryFiles;
namespace typed = isoline::component::api::typed;

namespace
{
constexpr auto Send = typed::BoundFunction { .path = "wasi:http/client#send",
                                             .direction = typed::BindingDirection::Import,
                                             .asyncness = typed::BindingAsyncness::Async };
constexpr auto Handle = typed::BoundFunction { .path = "wasi:http/handler#handle",
                                               .direction = typed::BindingDirection::Export,
                                               .asyncness = typed::BindingAsyncness::Async };

/// Files whose every write throws std::bad_alloc, as a host out of memory would.
class ExhaustedFiles final: public isoline::cli::IFileAccess
{
  public:
    [[nodiscard]] core::async::Task<std::expected<std::vector<std::byte>, isoline::cli::FileError>> read(
        std::string /*path*/, std::size_t /*maxBytes*/) override
    {
        throw std::bad_alloc {};
    }

    [[nodiscard]] std::expected<void, isoline::cli::FileError> write(
        std::string_view /*path*/, std::span<std::byte const> /*bytes*/) override
    {
        throw std::bad_alloc {};
    }

    [[nodiscard]] bool isTerminal(std::string_view /*path*/) const override { return false; }

    [[nodiscard]] bool isSameFile(std::string_view /*first*/, std::string_view /*second*/) const override
    {
        return false;
    }
};
} // namespace

TEST_CASE("WrittenCallLog.onDiskBeforeTheServeEnds")
{
    // A serve the wasi-testsuite runner ends with TerminateProcess never writes a log at its end: each
    // function must be on disk once it is reached.
    auto files = MemoryFiles {};
    auto log = WrittenCallLog { files, "calls.log" };
    CHECK(!files.files.contains("calls.log"));
    log.reached(Handle);
    CHECK(files.text("calls.log") == "wasi:http/handler#handle export\n");
    log.reached(Send);
    log.reached(Send);
    CHECK(files.text("calls.log") == "wasi:http/client#send import\nwasi:http/handler#handle export\n");
    CHECK(log.log().lines() == files.text("calls.log"));
}

TEST_CASE("WrittenCallLog.unwritableIsNotTheCallsFailure")
{
    // A write that fails leaves the record: the final writeCallLog() reports it.
    auto files = MemoryFiles {};
    files.unwritable.emplace("calls.log");
    auto log = WrittenCallLog { files, "calls.log" };
    log.reached(Send);
    CHECK(!files.files.contains("calls.log"));
    CHECK(log.log().lines() == "wasi:http/client#send import\n");
}

TEST_CASE("WrittenCallLog.exhaustedHostIsNotTheCallsFailure")
{
    // A write the host's memory refuses leaves the record, and never ends the call.
    auto files = ExhaustedFiles {};
    auto log = WrittenCallLog { files, "calls.log" };
    log.reached(Handle);
    CHECK(log.log().lines() == "wasi:http/handler#handle export\n");
}
