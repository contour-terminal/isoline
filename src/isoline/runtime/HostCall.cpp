// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/HostCall.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>

#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::runtime
{

std::expected<void, Abrupt> callHostFunction(Store& store,
                                             ICodeExecutor& executor,
                                             FunctionInstance const& function,
                                             std::optional<uint32_t> caller,
                                             std::span<Value const> args,
                                             std::span<Value> results) noexcept
{
    ISOLINE_PRECONDITION(function.host != nullptr);
    auto const& type = store.type(function.typeId);
    ISOLINE_INVARIANT(args.size() == type.params.size());
    ISOLINE_INVARIANT(results.size() == type.results.size());
    auto const cost = hostFrameCost(type);
    if (auto const charged = store.chargeFrame(cost); !charged)
        return std::unexpected { Abrupt { charged.error() } };
    for (auto const& arg: args)
        store.markEscaped(arg);
    std::ranges::transform(type.results, results.begin(), [&store](binary::ValueType const& result) {
        return defaultValue(result, StoreKinds { &store });
    });
    auto const done = [&] {
        auto const scope = HostCallScope { store };
        auto context = HostContext { store, executor, caller };
        return checkHostOutcome(store, type, function.host->call(context, args, results), results);
    }();
    store.releaseFrame(cost);
    // A guest call the host made may have left a collection paused (D7): it completes before guest code
    // runs again, polling as a guest entry does.
    if (auto const completed = store.completePausedCollection(garbagecollection::PollMode::Polls); !completed)
        return std::unexpected { Abrupt { completed.error() } }; // uncovered(host-return-unpaused)
    if (auto const polled = store.poll(PollSite::HostReturn); !polled)
        return std::unexpected { Abrupt { polled.error() } };
    // A host's null result enters as its hierarchy's bottom, as every engine stores it: checked first, so
    // its heap is one checkValues() accepts.
    if (done)
        normalizeNulls(results, StoreKinds { &store });
    return done;
}

} // namespace isoline::runtime
