// SPDX-License-Identifier: Apache-2.0
// HostPageSizeProbe on POSIX: sysconf(_SC_PAGESIZE).

#include <bit>
#include <cstdint>

#include <unistd.h>

#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

uint64_t HostPageSizeProbe::pageSize() const noexcept
{
    // sysconf() answers -1 where the system has no page size to give, which no POSIX system does: what the
    // interface promises, a power of two, is checked rather than assumed.
    auto const size = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    ISOLINE_INVARIANT(std::has_single_bit(size));
    return size;
}

} // namespace isoline::execution
