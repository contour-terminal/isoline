// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/concurrency/Events.hpp>

#include <cstdint>
#include <expected>
#include <utility>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::concurrency
{

uint32_t pack(Packing packing, uint32_t code, uint32_t payload) noexcept
{
    ISOLINE_PRECONDITION(code <= packingRow(packing).mask
                         && payload <= (0xffff'ffffU >> packingRow(packing).shift));
    auto const& row = packingRow(packing);
    return code | (payload << row.shift);
}

Unpacked unpack(Packing packing, uint32_t packed) noexcept
{
    auto const& row = packingRow(packing);
    return Unpacked { .code = packed & row.mask, .payload = packed >> row.shift };
}

std::expected<std::pair<CallbackCode, uint32_t>, canonical::Trap> unpackCallbackResult(uint32_t packed)
{
    auto const [code, waitableSet] = unpack(Packing::CallbackResult, packed);
    if (code > static_cast<uint32_t>(LastCallbackCode))
        return std::unexpected { canonical::trapOf(canonical::TrapCode::UnsupportedCallbackCode, code) };
    return std::pair { static_cast<CallbackCode>(code), waitableSet };
}

} // namespace isoline::component::concurrency
