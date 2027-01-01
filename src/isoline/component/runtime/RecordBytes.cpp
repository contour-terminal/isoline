// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/RecordBytes.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/api/Extern.hpp>
#include <isoline/component/runtime/Builtins.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>

namespace isoline::component::runtime
{

namespace
{
    /// What one record of the kind @p count counts takes at most.
    [[nodiscard]] consteval uint64_t bytesOf(uint64_t ComponentRecords::* count)
    {
        auto one = ComponentRecords {};
        one.*count = 1;
        return componentRecordBytes(one);
    }

    /// What an entry of a std::deque takes beside itself: its block's header and its place in the map, which
    /// grows by copying.
    constexpr auto DequeEntryBytes = uint64_t { 40 };

    /// A node of a std::map beside its entry.
    constexpr auto MapNodeBytes = uint64_t { 48 };
} // namespace

static_assert(sizeof(Frame) + sizeof(ComponentInstanceState) + sizeof(ResourceBindings)
                  + (4 * sizeof(InstanceRef)) + (3 * DequeEntryBytes)
              <= bytesOf(&ComponentRecords::instances));
static_assert(sizeof(SlotValue) <= bytesOf(&ComponentRecords::slots));
static_assert(sizeof(std::pair<std::string_view, isoline::api::Extern>)
              <= bytesOf(&ComponentRecords::coreExports));
static_assert(sizeof(NamedValue) <= bytesOf(&ComponentRecords::namedValues));
static_assert(sizeof(LiftedFunction) + DequeEntryBytes <= bytesOf(&ComponentRecords::lifted));
static_assert(sizeof(LoweredFunction) + (4 * sizeof(void*)) <= bytesOf(&ComponentRecords::lowered));
static_assert(sizeof(BuiltinBinding) + (4 * sizeof(void*)) <= bytesOf(&ComponentRecords::builtins));
static_assert((3 * sizeof(ResourceImplementor)) + (2 * sizeof(void*)) + MapNodeBytes
              <= bytesOf(&ComponentRecords::resourceTypes));
static_assert(sizeof(std::pair<types::ResourceTypeId const, ResourceTypeIndex>) + MapNodeBytes
              <= bytesOf(&ComponentRecords::bindings));
static_assert(sizeof(std::string) + DequeEntryBytes <= bytesOf(&ComponentRecords::hostNames));
static_assert(sizeof(ComponentCode) + DequeEntryBytes + (3 * sizeof(void*)) + MapNodeBytes
              <= bytesOf(&ComponentRecords::codes));

} // namespace isoline::component::runtime
