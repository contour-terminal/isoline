// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/PassedValues.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <ranges>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

std::vector<canonical::ResourceValue> ownsOf(canonical::Values const& values)
{
    auto owns = std::vector<canonical::ResourceValue> {};
    auto pending = std::vector<canonical::ValueView> {};
    for (auto const root: std::views::iota(std::size_t { 0 }, values.rootCount()))
        pending.push_back(values.root(root));
    while (!pending.empty())
    {
        auto const view = pending.back();
        pending.pop_back();
        if (view.kind() == types::ValueKind::Own)
            owns.push_back(view.resource());
        else if (view.kind() != types::ValueKind::Borrow && view.childCount() != 0
                 && view.packedElementBytes().empty())
            for (auto const child: view.children())
                pending.push_back(child);
    }
    return owns;
}

PassedValues PassedValues::withoutOwns(canonical::Values values) noexcept
{
    ISOLINE_PRECONDITION(ownsOf(values).empty());
    return PassedValues { std::move(values) };
}

canonical::Values PassedValues::take() noexcept
{
    auto* const owned = std::get_if<canonical::Values>(&_values);
    ISOLINE_PRECONDITION(owned != nullptr);
    _store = nullptr;
    return std::move(*owned);
}

std::expected<canonical::Values, canonical::Trap> PassedValues::keep(
    std::shared_ptr<canonical::LiveBytesBudget> const& budget) &&
{
    if (std::holds_alternative<canonical::Values>(_values))
        return take();
    auto copied = values().copyTo(budget);
    if (!copied)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::LiveValueBytes,
                                                   copied.error().limit) };
    delivered();
    return std::move(*copied);
}

void PassedValues::giveBack() noexcept
{
    std::exchange(_store, nullptr)->undeliver(ownsOf(values()), _holder);
}

} // namespace isoline::component::runtime
