// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/SharedBulk.hpp>

#ifdef ISOLINE_HAS_SHARED_COPY_KERNEL
extern "C" void isolineSharedCopyKernel(std::byte* destination,
                                        std::byte const* source,
                                        uint64_t bytes) noexcept;
#endif

namespace isoline::runtime
{

void relaxedSharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept
{
    relaxedSharedCopyWith(RelaxedSharedSteps {}, destination, source, bytes);
}

void sharedCopyKernel(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept
{
#ifdef ISOLINE_HAS_SHARED_COPY_KERNEL
    isolineSharedCopyKernel(destination, source, bytes);
#else
    relaxedSharedCopy(destination, source, bytes);
#endif
}

void sharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept
{
    sharedCopyKernel(destination, source, bytes);
}

void sharedFill(std::byte* destination, uint8_t value, uint64_t bytes) noexcept
{
    relaxedSharedFillWith(RelaxedSharedSteps {}, destination, value, bytes);
}

void sharedWrite(std::byte* destination, std::span<std::byte const> source) noexcept
{
    relaxedSharedWriteWith(RelaxedSharedSteps {}, destination, source);
}

} // namespace isoline::runtime
