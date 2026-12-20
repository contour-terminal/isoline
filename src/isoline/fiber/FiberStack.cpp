// SPDX-License-Identifier: Apache-2.0
#include <isoline/fiber/FiberStack.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <tuple>
#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::fiber
{

FiberStack::FiberStack(platform::IVirtualMemory& memory,
                       IShadowStackAllocator& shadowStacks,
                       platform::Region reservation,
                       uint64_t usableBytes,
                       std::optional<ShadowStackRegion> shadowStack) noexcept:
    _memory { &memory },
    _shadowStacks { &shadowStacks },
    _reservation { reservation },
    _usableBytes { usableBytes },
    _shadowStack { shadowStack },
    _placement { StackPlacement::Isoline }
{
    ISOLINE_PRECONDITION(reservation.base != nullptr && FiberGuardBytes + usableBytes <= reservation.bytes);
}

FiberStack::FiberStack(uint64_t usableBytes) noexcept:
    _memory { nullptr },
    _shadowStacks { nullptr },
    _reservation {},
    _usableBytes { usableBytes },
    _shadowStack { std::nullopt },
    _placement { StackPlacement::System }
{
}

FiberStack FiberStack::systemPlaced(uint64_t usableBytes) noexcept
{
    return FiberStack { usableBytes };
}

FiberStack::FiberStack(FiberStack&& other) noexcept:
    _memory { std::exchange(other._memory, nullptr) },
    _shadowStacks { std::exchange(other._shadowStacks, nullptr) },
    _reservation { std::exchange(other._reservation, {}) },
    _usableBytes { std::exchange(other._usableBytes, 0) },
    _shadowStack { std::exchange(other._shadowStack, std::nullopt) },
    _placement { other._placement },
    _shadowStackToken { std::exchange(other._shadowStackToken, ShadowStackToken::Fresh) }
{
}

FiberStack& FiberStack::operator=(FiberStack&& other) noexcept
{
    if (this != &other)
    {
        releaseOwned();
        _memory = std::exchange(other._memory, nullptr);
        _shadowStacks = std::exchange(other._shadowStacks, nullptr);
        _reservation = std::exchange(other._reservation, {});
        _usableBytes = std::exchange(other._usableBytes, 0);
        _shadowStack = std::exchange(other._shadowStack, std::nullopt);
        _placement = other._placement;
        _shadowStackToken = std::exchange(other._shadowStackToken, ShadowStackToken::Fresh);
    }
    return *this;
}

FiberStack::~FiberStack()
{
    releaseOwned();
}

void FiberStack::releaseOwned() noexcept
{
    if (_shadowStack && _shadowStacks != nullptr)
        _shadowStacks->unmap(*_shadowStack);
    _shadowStack.reset();
    if (_reservation.base != nullptr && _memory != nullptr)
        std::ignore = _memory->release(_reservation);
    _reservation = {};
}

platform::Region FiberStack::usableRegion() const noexcept
{
    ISOLINE_PRECONDITION(_placement == StackPlacement::Isoline && _reservation.base != nullptr);
    return platform::Region { .base = _reservation.base + FiberGuardBytes, .bytes = _usableBytes };
}

std::span<std::byte> FiberStack::usable() const noexcept
{
    auto const region = usableRegion();
    return { region.base, static_cast<std::size_t>(region.bytes) };
}

std::uintptr_t FiberStack::lowest() const noexcept
{
    return reinterpret_cast<std::uintptr_t>(usableRegion().base);
}

std::uintptr_t FiberStack::top() const noexcept
{
    auto const region = usableRegion();
    return reinterpret_cast<std::uintptr_t>(region.base) + region.bytes;
}

bool FiberStack::fits(FiberStackConfig config) const noexcept
{
    if (_memory == nullptr)
        return config.usableBytes == _usableBytes;
    auto const page = _memory->pageSize();
    return (config.usableBytes + page - 1) / page * page == _usableBytes;
}

void FiberStack::markShadowStackEntered() noexcept
{
    if (_shadowStack)
        _shadowStackToken = ShadowStackToken::Spent;
}

std::expected<void, FiberError> FiberStack::renewShadowStack() noexcept
{
    if (!_shadowStack && _shadowStackToken == ShadowStackToken::Fresh)
        return {};
    // Without one, an earlier renewal was refused: the usable size is what its allocator maps (D5).
    auto const bytes = _shadowStack ? _shadowStack->bytes : _usableBytes;
    if (_shadowStack)
        _shadowStacks->unmap(*std::exchange(_shadowStack, std::nullopt));
    _shadowStackToken = ShadowStackToken::Spent;
    auto fresh = _shadowStacks->map(bytes);
    if (!fresh)
        return std::unexpected { FiberError::ShadowStackUnavailable };
    _shadowStack = *fresh;
    _shadowStackToken = ShadowStackToken::Fresh;
    return {};
}

std::expected<void, FiberError> FiberStack::decommit() noexcept
{
    auto const region = usableRegion();
    return _memory->protect(region, platform::Protection::None)
        .and_then([&] { return _memory->protect(region, platform::Protection::ReadWrite); })
        .transform_error([](platform::VirtualMemoryFailure) { return FiberError::CommitRefused; });
}

} // namespace isoline::fiber
