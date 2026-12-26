// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ValueWriter.hpp>

#include <cstdint>
#include <expected>
#include <string_view>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Scalar.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

std::expected<void, SymbolError> writeScalar(Types const& types,
                                             IGuest& guest,
                                             Place const& place,
                                             Type const& type,
                                             uint32_t count,
                                             std::string_view text)
{
    auto const refused = [](std::string_view why) {
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable,
                                               .detail = std::string { why } } };
    };
    auto const notWritable = [&refused](Missing) {
        return refused("the program holds it where nothing can change it").error();
    };
    // That nothing is there is the better answer to a text that is wrong, too.
    if (!isScalar(type.kind))
        return refused("it is made of parts, which are changed one by one");
    if (auto const there = place.read(guest, count); !there.has_value())
    {
        // Of what an optimiser put there the text says less than the explanation.
        auto const why = explanationOf(there.error());
        return refused(why.empty() ? textOf(there.error()) : why);
    }
    if (!place.isKept(count))
        return refused("the program does not keep it: it is computed, or a constant");
    auto const value = parseScalar(types, type, count, text);
    if (!value.has_value())
        return std::unexpected { value.error() };

    auto const extended = [&](Wide const& bits, uint32_t whole) {
        return bits.extended(count, type.signedness).lowest(whole);
    };
    if (auto const whole = place.wasmBits(guest); whole.has_value() && *whole > count)
    {
        auto const all = place.read(guest, *whole);
        if (all.has_value() && *all == extended(*all, *whole))
            return place.write(guest, *whole, extended(*value, *whole)).transform_error(notWritable);
    }
    return place.write(guest, count, *value).transform_error(notWritable);
}

} // namespace isoline::symbols::detail
