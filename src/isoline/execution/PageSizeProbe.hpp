// SPDX-License-Identifier: Apache-2.0
#pragma once

// The system's page size (P8 D1): what a guard-page layout is rounded to (runtime::layoutOf()) and what the
// virtual memory reserves in (platform::SystemVirtualMemory), read through one injected seam, so that the
// engine and an embedder that never links it read the same value. The platform's half of HostPageSizeProbe is
// CMake-selected by the target operating system (cmake/IsolinePageSizeProbe.cmake): sysconf() on POSIX
// (HostPageSizeProbePosix.cpp), GetSystemInfo() on Windows (HostPageSizeProbeWindows.cpp).

#include <cstdint>

namespace isoline::execution
{

/// The system's page size: the DI seam for it.
class IPageSizeProbe
{
  public:
    virtual ~IPageSizeProbe() = default;

    /// The size of the system's pages, a power of two.
    /// @return The bytes of one page.
    [[nodiscard]] virtual uint64_t pageSize() const noexcept = 0;

  protected:
    IPageSizeProbe() = default;
    IPageSizeProbe(IPageSizeProbe const&) = default;
    IPageSizeProbe(IPageSizeProbe&&) = default;
    IPageSizeProbe& operator=(IPageSizeProbe const&) = default;
    IPageSizeProbe& operator=(IPageSizeProbe&&) = default;
};

/// The running system's page size: sysconf(_SC_PAGESIZE) on POSIX, GetSystemInfo() on Windows. Stateless.
class HostPageSizeProbe final: public IPageSizeProbe
{
  public:
    [[nodiscard]] uint64_t pageSize() const noexcept override;
};

} // namespace isoline::execution
