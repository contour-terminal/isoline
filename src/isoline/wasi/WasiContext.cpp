// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/WasiContext.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <utility>

namespace isoline::wasi
{

namespace
{
    /// The rights a preopen of @p access carries.
    [[nodiscard]] core::fs::DescriptorFlags rightsOf(DirectoryAccess access) noexcept
    {
        switch (access)
        {
            case DirectoryAccess::ReadOnly: return core::fs::DescriptorFlags::Read;
            case DirectoryAccess::ReadWrite:
                return core::fs::DescriptorFlags::Read | core::fs::DescriptorFlags::MutateDirectory;
        }
        return core::fs::DescriptorFlags::Read;
    }

    /// The size check of the grants: nothing, or the first limit they pass.
    [[nodiscard]] std::optional<WasiSetupError> checkSizes(Grants const& grants, WasiLimits const& limits)
    {
        if (grants.directories.size() > limits.maxPreopens)
            return WasiSetupError { .failure = WasiSetupFailure::TooManyPreopens,
                                    .subject = std::to_string(grants.directories.size()) };
        auto arguments = std::size_t { 0 };
        for (auto const& argument: grants.arguments)
            arguments += argument.size();
        if (arguments > limits.maxArgumentBytes)
            return WasiSetupError { .failure = WasiSetupFailure::ArgumentsTooLarge,
                                    .subject = std::to_string(arguments) };
        auto environment = std::size_t { 0 };
        for (auto const& variable: grants.environment)
            environment += variable.name.size() + variable.value.size();
        if (environment > limits.maxEnvironmentBytes)
            return WasiSetupError { .failure = WasiSetupFailure::EnvironmentTooLarge,
                                    .subject = std::to_string(environment) };
        return std::nullopt;
    }

    /// Two values of @p random.
    [[nodiscard]] InsecureSeed drawSeed(core::IRandom& random)
    {
        auto bytes = std::array<std::byte, 2 * sizeof(uint64_t)> {};
        random.fill(bytes);
        auto seed = InsecureSeed {};
        std::memcpy(&seed.first, bytes.data(), sizeof(uint64_t));
        std::memcpy(&seed.second, std::span { bytes }.subspan(sizeof(uint64_t)).data(), sizeof(uint64_t));
        return seed;
    }
} // namespace

core::async::Task<std::expected<std::unique_ptr<WasiContext>, WasiSetupError>> WasiContext::create(
    WasiServices services, Grants grants, WasiLimits limits, IPreopenGuard const* guard)
{
    if (auto refused = checkSizes(grants, limits))
        co_return std::unexpected { std::move(*refused) };
    auto preopens = std::vector<Preopen> {};
    preopens.reserve(grants.directories.size());
    for (auto const& grant: grants.directories)
    {
        auto opened = co_await services.fileSystem.openPreopen(grant.hostDirectory, rightsOf(grant.access));
        if (!opened)
            co_return std::unexpected { WasiSetupError { .failure = WasiSetupFailure::PreopenFailed,
                                                         .subject = grant.hostDirectory.generic_string(),
                                                         .cause = std::move(opened.error()) } };
        auto descriptor = std::shared_ptr<core::fs::IDescriptor> { std::move(*opened) };
        if (guard != nullptr)
            if (auto allowed = co_await guard->check(descriptor.get()); !allowed)
                co_return std::unexpected { WasiSetupError { .failure = WasiSetupFailure::GrantRefused,
                                                             .subject = grant.hostDirectory.generic_string(),
                                                             .refusal = allowed.error() } };
        preopens.push_back(Preopen {
            .descriptor = std::move(descriptor), .guestPath = grant.guestPath, .access = grant.access });
    }
    auto const seed = drawSeed(services.insecureRandom);
    co_return std::make_unique<WasiContext>(
        Made {}, services, std::move(grants), limits, std::move(preopens), seed);
}

StdinClaim StandardInputState::claim() noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    if (std::exchange(_isClaimed, true))
        return StdinClaim::Refused;
    return StdinClaim::Claimed;
}

void StandardInputState::release() noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    _isClaimed = false;
}

std::optional<StandardInputClaim> StandardInputClaim::take(std::shared_ptr<StandardInputState> state)
{
    if (state->claim() == StdinClaim::Refused)
        return std::nullopt;
    return StandardInputClaim { std::move(state) };
}

StandardInputClaim::~StandardInputClaim()
{
    if (_state != nullptr)
        _state->release();
}

std::vector<std::byte> StandardInputState::takeRemainder(std::size_t maxBytes)
{
    auto const lock = std::scoped_lock { _mutex };
    auto const count = std::min(maxBytes, _remainder.size());
    auto taken =
        std::vector<std::byte>(_remainder.begin(), _remainder.begin() + static_cast<std::ptrdiff_t>(count));
    _remainder.erase(_remainder.begin(), _remainder.begin() + static_cast<std::ptrdiff_t>(count));
    return taken;
}

bool StandardInputState::hasRemainder() const
{
    auto const lock = std::scoped_lock { _mutex };
    return !_remainder.empty();
}

void StandardInputState::giveBack(std::vector<std::byte> bytes)
{
    auto const lock = std::scoped_lock { _mutex };
    bytes.insert(bytes.end(), _remainder.begin(), _remainder.end());
    bytes.resize(std::min(bytes.size(), _maxRemainder));
    _remainder = std::move(bytes);
}

void WasiContext::requestExit(ExitRequest request) noexcept
{
    if (!_exitRequest)
        _exitRequest = request;
}

} // namespace isoline::wasi
