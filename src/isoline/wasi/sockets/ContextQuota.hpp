// SPDX-License-Identifier: Apache-2.0
#pragma once
// A per-context count with a cap (P14b Tasks 6, 7): a context's lookups pending, or its sockets open. One
// WasiHost's, shared with every holder of a place, each of which may outlive the host's call.

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

namespace isoline::wasi
{
class WasiContext;
} // namespace isoline::wasi

namespace isoline::wasi::sockets
{

/// What each context holds now, of one kind.
class ContextQuota
{
  public:
    /// Counts one of @p context's in, unless @p context holds @p limit already.
    /// @return Whether it was counted.
    [[nodiscard]] bool enter(WasiContext const* context, uint32_t limit);

    /// Counts one of @p context's out.
    void leave(WasiContext const* context) noexcept;

  private:
    std::mutex _mutex;
    std::map<WasiContext const*, uint32_t> _held; ///< Only contexts that hold one have an entry.
};

/// One place a context holds in a quota, given back when destroyed.
class QuotaPlace
{
  public:
    /// Takes the place ContextQuota::enter() counted in.
    QuotaPlace(std::shared_ptr<ContextQuota> quota, WasiContext const* context) noexcept:
        _quota { std::move(quota) }, _context { context }
    {
    }
    QuotaPlace(QuotaPlace const&) = delete;
    QuotaPlace& operator=(QuotaPlace const&) = delete;
    QuotaPlace(QuotaPlace&&) = delete;
    QuotaPlace& operator=(QuotaPlace&&) = delete;
    ~QuotaPlace() { _quota->leave(_context); }

  private:
    std::shared_ptr<ContextQuota> _quota;
    WasiContext const* _context;
};

/// Counts one of @p context's into @p quota.
/// @return Its place; or null when @p context holds @p limit already.
[[nodiscard]] std::unique_ptr<QuotaPlace> enterQuota(std::shared_ptr<ContextQuota> const& quota,
                                                     WasiContext const* context,
                                                     uint32_t limit);

} // namespace isoline::wasi::sockets
