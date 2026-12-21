// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/sockets/ContextQuota.hpp>

namespace isoline::wasi::sockets
{

bool ContextQuota::enter(WasiContext const* context, uint32_t limit)
{
    auto const guard = std::scoped_lock { _mutex };
    auto& count = _held[context];
    if (count >= limit)
    {
        if (count == 0)
            _held.erase(context);
        return false;
    }
    ++count;
    return true;
}

void ContextQuota::leave(WasiContext const* context) noexcept
{
    auto const guard = std::scoped_lock { _mutex };
    auto const found = _held.find(context);
    if (found == _held.end())
        return;
    if (--found->second == 0)
        _held.erase(found);
}

std::unique_ptr<QuotaPlace> enterQuota(std::shared_ptr<ContextQuota> const& quota,
                                       WasiContext const* context,
                                       uint32_t limit)
{
    if (!quota->enter(context, limit))
        return nullptr;
    return std::make_unique<QuotaPlace>(quota, context);
}

} // namespace isoline::wasi::sockets
