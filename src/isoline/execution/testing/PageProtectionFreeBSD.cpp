// SPDX-License-Identifier: Apache-2.0
// The page protection of an address on FreeBSD: its entry of the process's VM map (sysctl KERN_PROC_VMMAP),
// which needs no /proc (FreeBSD mounts none by default, and its linprocfs maps is Linux's emulation).

#include <sys/param.h> // first, by name: it includes sys/types.h, which the headers after it need
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include <unistd.h>

#include <isoline/execution/testing/PageProtection.hpp>

namespace isoline::execution::testing
{

std::optional<std::string> protectionOf(void const* address)
{
    auto const at = std::bit_cast<std::uintptr_t>(address);
    auto name = std::array<int, 4> { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, static_cast<int>(getpid()) };
    auto bytes = std::size_t { 0 };
    if (sysctl(name.data(), name.size(), nullptr, &bytes, nullptr, 0) != 0)
        return std::nullopt;
    // The map may grow between the two calls: room for a few more entries.
    bytes += bytes / 4;
    auto buffer = std::vector<std::byte>(bytes);
    if (sysctl(name.data(), name.size(), buffer.data(), &bytes, nullptr, 0) != 0)
        return std::nullopt;
    // Packed records, each kve_structsize bytes long; copied out, since the buffer holds them unaligned.
    auto offset = std::size_t { 0 };
    while (offset + sizeof(int) <= bytes)
    {
        auto entry = kinfo_vmentry {};
        auto const remaining = bytes - offset;
        std::memcpy(&entry, buffer.data() + offset, remaining < sizeof(entry) ? remaining : sizeof(entry));
        if (entry.kve_structsize <= 0)
            break;
        offset += static_cast<std::size_t>(entry.kve_structsize);
        if (at < entry.kve_start || at >= entry.kve_end)
            continue;
        // kve_protection is the entry's current protection (kve_max_protection is not reported here).
        auto text = std::string { "---" };
        if ((entry.kve_protection & KVME_PROT_READ) != 0)
            text[0] = 'r';
        if ((entry.kve_protection & KVME_PROT_WRITE) != 0)
            text[1] = 'w';
        if ((entry.kve_protection & KVME_PROT_EXEC) != 0)
            text[2] = 'x';
        return text;
    }
    return std::nullopt;
}

} // namespace isoline::execution::testing
