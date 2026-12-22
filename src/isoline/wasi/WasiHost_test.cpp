// SPDX-License-Identifier: Apache-2.0
#include <core/net/testing/TestLoop.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/CallRecorder.hpp>
#include <isoline/wasi/NativeWasiServices.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::WasiFixture;

namespace
{

/// An input that ends at once.
class NullInput final: public core::net::IInputStream
{
  public:
    [[nodiscard]] core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> read(
        std::size_t /*maxBytes*/) override
    {
        co_return core::net::StreamRead { .bytes = {}, .end = core::net::InputEnd::Reached };
    }
};

/// An output that drops what it is given.
class NullOutput final: public core::net::IOutputStream
{
  public:
    [[nodiscard]] core::async::Task<std::expected<std::size_t, core::net::NetError>> write(
        std::vector<std::byte> bytes) override
    {
        co_return bytes.size();
    }
};

/// A guard that remembers what it was shown and answers as told.
class SpyGuard final: public IPreopenGuard
{
  public:
    explicit SpyGuard(std::optional<GrantRefusal> refusal = std::nullopt): _refusal { refusal } {}

    [[nodiscard]] core::async::Task<std::expected<void, GrantRefusal>> check(
        core::fs::IDescriptor const* opened) const override
    {
        _seen.push_back(opened);
        if (_refusal)
            co_return std::unexpected { *_refusal };
        co_return std::expected<void, GrantRefusal> {};
    }

    [[nodiscard]] std::vector<core::fs::IDescriptor const*> const& seen() const noexcept { return _seen; }

  private:
    std::optional<GrantRefusal> _refusal;
    mutable std::vector<core::fs::IDescriptor const*> _seen;
};

[[nodiscard]] Grants grantsOf(std::vector<DirectoryGrant> directories)
{
    return Grants { .arguments = { "guest.wasm" },
                    .environment = {},
                    .directories = std::move(directories),
                    .initialWorkingDirectory = std::nullopt };
}

} // namespace

TEST_CASE("WasiContext.preopensOpenedWithRights")
{
    auto fixture = WasiFixture {};
    fixture.files().model().addDirectory("ro");
    fixture.files().model().addDirectory("rw");
    auto const grants = grantsOf(
        { DirectoryGrant { .hostDirectory = "/ro", .guestPath = "ro", .access = DirectoryAccess::ReadOnly },
          DirectoryGrant {
              .hostDirectory = "/rw", .guestPath = "rw", .access = DirectoryAccess::ReadWrite } });
    auto const context = fixture.run(WasiContext::create(fixture.services(), grants, WasiLimits {}, nullptr));
    REQUIRE(context.has_value());
    auto const& preopens = (*context)->preopens();
    REQUIRE(preopens.size() == 2);
    CHECK(preopens[0].guestPath == "ro");
    CHECK(preopens[0].descriptor->flags() == core::fs::DescriptorFlags::Read);
    CHECK(preopens[1].descriptor->flags()
          == (core::fs::DescriptorFlags::Read | core::fs::DescriptorFlags::MutateDirectory));
    CHECK((*context)->grants().arguments == std::vector<std::string> { "guest.wasm" });
}

TEST_CASE("WasiContext.guardSeesTheKeptDescriptor")
{
    auto fixture = WasiFixture {};
    fixture.files().model().addDirectory("a");
    fixture.files().model().addDirectory("b");
    auto const guard = SpyGuard {};
    auto const grants = grantsOf(
        { DirectoryGrant { .hostDirectory = "/a", .guestPath = "a", .access = DirectoryAccess::ReadOnly },
          DirectoryGrant { .hostDirectory = "/b", .guestPath = "b", .access = DirectoryAccess::ReadWrite } });
    auto const context = fixture.run(WasiContext::create(fixture.services(), grants, WasiLimits {}, &guard));
    REQUIRE(context.has_value());
    REQUIRE(guard.seen().size() == 2);
    CHECK(guard.seen()[0] == (*context)->preopens()[0].descriptor.get());
    CHECK(guard.seen()[1] == (*context)->preopens()[1].descriptor.get());
}

TEST_CASE("WasiContext.guardRefusalFails")
{
    auto fixture = WasiFixture {};
    fixture.files().model().addDirectory("keys");
    auto const guard = SpyGuard { GrantRefusal::ContainsKeyDirectory };
    auto const grants = grantsOf({ DirectoryGrant {
        .hostDirectory = "/keys", .guestPath = "k", .access = DirectoryAccess::ReadOnly } });
    auto const context = fixture.run(WasiContext::create(fixture.services(), grants, WasiLimits {}, &guard));
    REQUIRE_FALSE(context.has_value());
    CHECK(context.error().failure == WasiSetupFailure::GrantRefused);
    CHECK(context.error().refusal == GrantRefusal::ContainsKeyDirectory);
    CHECK(context.error().subject == "/keys");
}

TEST_CASE("WasiContext.missingDirectoryFails")
{
    auto fixture = WasiFixture {};
    auto const grants = grantsOf({ DirectoryGrant {
        .hostDirectory = "/nothing", .guestPath = "n", .access = DirectoryAccess::ReadOnly } });
    auto const context = fixture.run(WasiContext::create(fixture.services(), grants, WasiLimits {}, nullptr));
    REQUIRE_FALSE(context.has_value());
    CHECK(context.error().failure == WasiSetupFailure::PreopenFailed);
    CHECK(context.error().subject == "/nothing");
    REQUIRE(context.error().cause.has_value());
    CHECK(context.error().cause->code == core::fs::FsErrorCode::NoEntry);
}

TEST_CASE("WasiContext.limitsChecked")
{
    auto fixture = WasiFixture {};
    auto const limits = WasiLimits {};
    auto many = std::vector<DirectoryGrant>(
        limits.maxPreopens + 1,
        DirectoryGrant { .hostDirectory = "/", .guestPath = "/", .access = DirectoryAccess::ReadOnly });
    auto const tooMany =
        fixture.run(WasiContext::create(fixture.services(), grantsOf(std::move(many)), limits, nullptr));
    REQUIRE_FALSE(tooMany.has_value());
    CHECK(tooMany.error().failure == WasiSetupFailure::TooManyPreopens);

    auto large = grantsOf({});
    large.environment.push_back(
        EnvironmentVariable { .name = "X", .value = std::string(limits.maxEnvironmentBytes, 'v') });
    auto const tooLarge = fixture.run(WasiContext::create(fixture.services(), large, limits, nullptr));
    REQUIRE_FALSE(tooLarge.has_value());
    CHECK(tooLarge.error().failure == WasiSetupFailure::EnvironmentTooLarge);
    large.environment.back().value.pop_back();
    auto const fits = fixture.run(WasiContext::create(fixture.services(), large, limits, nullptr));
    REQUIRE(fits.has_value());
    CHECK((*fits)->limits().maxEnvironmentBytes == limits.maxEnvironmentBytes);

    auto arguments = grantsOf({});
    arguments.arguments.emplace_back(limits.maxArgumentBytes, 'a');
    auto const longArguments =
        fixture.run(WasiContext::create(fixture.services(), arguments, limits, nullptr));
    REQUIRE_FALSE(longArguments.has_value());
    CHECK(longArguments.error().failure == WasiSetupFailure::ArgumentsTooLarge);
}

TEST_CASE("WasiContext.firstExitRequestStands")
{
    auto fixture = WasiFixture {};
    auto context = fixture.run(WasiContext::create(fixture.services(), grantsOf({}), WasiLimits {}, nullptr));
    REQUIRE(context.has_value());
    CHECK_FALSE((*context)->exitRequest().has_value());
    (*context)->requestExit(ExitRequest { .code = 3 });
    (*context)->requestExit(ExitRequest { .code = 4 });
    REQUIRE((*context)->exitRequest().has_value());
    CHECK((*context)->exitRequest()->code == 3);
}

TEST_CASE("NativeWasiServices.builds")
{
    auto clock = core::platform::ManualClock {};
    auto loop = core::net::testing::TestLoop { clock };
    auto blocking = core::async::testing::ManualExecutor {};
    auto native = makeNativeWasiServices(loop, blocking);
    REQUIRE(native.has_value());
    auto const services = (*native)->services();
    CHECK(&services.loop == &loop);
    CHECK(&services.blocking == &blocking);
    CHECK(services.recorder == nullptr);
}

TEST_CASE("NativeWasiServices.buildsOverGivenStreams")
{
    auto clock = core::platform::ManualClock {};
    auto loop = core::net::testing::TestLoop { clock };
    auto blocking = core::async::testing::ManualExecutor {};
    auto streams = core::net::StandardStreams {};
    streams.input = std::make_unique<NullInput>();
    streams.output = std::make_unique<NullOutput>();
    streams.error = std::make_unique<NullOutput>();
    auto const* const output = streams.output.get();
    auto native = makeNativeWasiServices(
        loop, blocking, std::move(streams), TerminalPresence { .output = Terminal::Present });
    REQUIRE(native.has_value());
    auto const services = (*native)->services();
    CHECK(&services.standardOutput == output);
    CHECK(services.terminals.output == Terminal::Present);
    CHECK(services.terminals.input == Terminal::Absent);
}

TEST_CASE("CallRecorder.recordsReachedFunctions")
{
    namespace typed = isoline::component::api::typed;
    auto log = CallLog {};
    auto const call = typed::BoundFunction { .path = "wasi:random/random@0.3.2#get-random-u64",
                                             .direction = typed::BindingDirection::Import,
                                             .asyncness = typed::BindingAsyncness::Sync };
    log.reached(call);
    log.reached(call);
    log.reached(typed::BoundFunction { .path = "wasi:cli/run@0.3.2#run",
                                       .direction = typed::BindingDirection::Export,
                                       .asyncness = typed::BindingAsyncness::Async });
    CHECK(log.lines() == "wasi:cli/run@0.3.2#run export\nwasi:random/random@0.3.2#get-random-u64 import\n");
}

TEST_CASE("WasiHost.definesOnALinker")
{
    auto fixture = WasiFixture {};
    auto const host = WasiHost { fixture.services(), WasiLimits {} };
    auto linker = isoline::component::api::Linker { isoline::component::api::ComponentConfig {} };
    CHECK(host.define(linker).has_value());
}

TEST_CASE("WasiContext.standardInputClaimReleasesWhenItGoes")
{
    // A claim nothing took over is released with it: a stream made after it may claim the input again.
    auto const state = std::make_shared<StandardInputState>(16);
    {
        auto const claim = StandardInputClaim::take(state);
        REQUIRE(claim.has_value());
        CHECK_FALSE(StandardInputClaim::take(state).has_value());
    }
    auto moved = StandardInputClaim::take(state);
    REQUIRE(moved.has_value());
    // A claim that moved on is released once, by whichever holds it last.
    {
        auto const holder = std::move(*moved);
        moved.reset();
        CHECK_FALSE(StandardInputClaim::take(state).has_value());
    }
    CHECK(StandardInputClaim::take(state).has_value());
}
