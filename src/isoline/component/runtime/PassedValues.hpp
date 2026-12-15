// SPDX-License-Identifier: Apache-2.0
#pragma once
// The values of a component call on their way from the side that gave them to the side that takes them, and
// who gets the owns among them back when they never arrive.

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::runtime
{

class ComponentStore;

/// Who passed owns that were not delivered: the host (the embedder's arguments, a host function's results),
/// or a guest whose table they were lifted from.
enum class OwnHolder : uint8_t
{
    Host,  ///< The embedder or a host function.
    Guest, ///< A guest's table.
};

/// Every own among @p values, in pre-order. A list of scalars holds none, so it is skipped whole.
/// @param values Lifted values.
/// @return The owns.
/// @throws std::bad_alloc When they cannot be stored.
[[nodiscard]] std::vector<canonical::ResourceValue> ownsOf(canonical::Values const& values);

/// The stream and future ends in @p values, in pre-order (P12 Task 7b): those of a host call's arguments,
/// which its callee settles once the call does (IHostFunctionPolicy::argumentEndsSettled()).
/// @param values The values.
/// @return The ends; or HostCallOutOfMemory when the host has no memory for their list.
[[nodiscard]] std::expected<std::vector<canonical::EndValue>, canonical::Trap> endsOf(
    canonical::Values const& values) noexcept;

/// Removes from @p ends those @p results return: the call's results hand them on, so the callee does not
/// settle them. One scan of the results' nodes, however many ends there are.
/// @param ends A call's argument ends (endsOf()), each once.
/// @param results The call's results.
void removeReturnedEnds(std::vector<canonical::EndValue>& ends, canonical::Values const& results) noexcept;

/// The arguments or the results of one component call in flight: the one owner of the owns among them from
/// the moment they left their holder (a guest's table, the host's) until the receiver has them. While it
/// lives, those owns are in no table; so whoever drops it undelivered, whatever failed and wherever (a callee
/// that never started, a lowering, a trap after the results were lifted), gives them back to their holder
/// (ComponentStore::undeliver()), each once. The receiver says it has them: delivered() once it lowered them
/// into its table, take() to own the values themselves.
///
/// Values of a type that holds no own cost nothing: there is nothing to give back.
class PassedValues
{
  public:
    /// Values the call owns, destroyed once delivered.
    /// @param store The store the call runs in; outlives this.
    /// @param values The values.
    /// @param handles The handles their types may hold: none but owns matter.
    /// @param holder Who passed them.
    PassedValues(ComponentStore& store,
                 canonical::Values values,
                 types::HandleContent handles,
                 OwnHolder holder) noexcept:
        _values { std::move(values) }, _store { storeFor(store, handles) }, _holder { holder }
    {
    }

    /// Values the embedder lends, which it keeps (R16): the owns among them still move to the callee.
    /// @param store The store the call runs in; outlives this.
    /// @param values The values; they outlive this.
    /// @param handles The handles their types may hold: none but owns matter.
    /// @param holder Who passed them.
    PassedValues(ComponentStore& store,
                 std::reference_wrapper<canonical::Values const> values,
                 types::HandleContent handles,
                 OwnHolder holder) noexcept:
        _values { values }, _store { storeFor(store, handles) }, _holder { holder }
    {
    }

    /// Values whose types hold no own, so that nothing goes back whatever becomes of them.
    /// @param values The values. Precondition (checked): they hold no own, which would be lost undelivered.
    /// @return Them, in flight.
    [[nodiscard]] static PassedValues withoutOwns(canonical::Values values) noexcept;

    PassedValues(PassedValues const&) = delete;
    PassedValues& operator=(PassedValues const&) = delete;
    /// Takes over @p other's values and what it owes; @p other owes nothing more.
    PassedValues(PassedValues&& other) noexcept:
        _values { std::move(other._values) },
        _store { std::exchange(other._store, nullptr) },
        _holder { other._holder }
    {
    }
    PassedValues& operator=(PassedValues&&) = delete;
    /// Gives the owns back to their holder when nobody took them. The host running out of memory for their
    /// list terminates the process, as everywhere in a call.
    ~PassedValues()
    {
        if (_store != nullptr) [[unlikely]]
            giveBack();
    }

    /// The values, owned or lent.
    /// @return Them, valid while this lives and is not moved.
    [[nodiscard]] canonical::Values const& values() const noexcept
    {
        if (auto const* owned = std::get_if<canonical::Values>(&_values))
            return *owned;
        // std::get, not a dereferenced get_if: GCC 14's release build reports the latter's pointer as a
        // potential null dereference (-Werror=null-dereference).
        return std::get<std::reference_wrapper<canonical::Values const>>(_values).get();
    }

    /// The receiver has the owns: they are in its table, or the host's.
    void delivered() noexcept { _store = nullptr; }

    /// Hands the values themselves to a receiver that has their owns from now on.
    /// Precondition (checked): the call owns them.
    /// @return The values.
    [[nodiscard]] canonical::Values take() noexcept;

    /// Hands values of its own to a receiver that has their owns from now on, and keeps them past the call:
    /// the values themselves, or a copy of lent ones.
    /// @param budget What a copy is charged to.
    /// @return The values; or LiveValueBytes, undelivered.
    /// @throws std::bad_alloc When the host cannot allocate what the budget allowed.
    [[nodiscard]] std::expected<canonical::Values, canonical::Trap> keep(
        std::shared_ptr<canonical::LiveBytesBudget> const& budget) &&;

  private:
    explicit PassedValues(canonical::Values values) noexcept: _values { std::move(values) } {}

    /// @p store when values holding @p handles may owe an own to their holder, else null.
    [[nodiscard]] static ComponentStore* storeFor(ComponentStore& store,
                                                  types::HandleContent handles) noexcept
    {
        return types::holds(handles, types::HandleContent::Own) ? &store : nullptr;
    }

    /// Gives the owns among the values back to their holder.
    void giveBack() noexcept;

    std::variant<canonical::Values, std::reference_wrapper<canonical::Values const>> _values;
    ComponentStore* _store = nullptr; ///< Where undelivered owns go back through; null when none are owed.
    OwnHolder _holder = OwnHolder::Guest; ///< Who gets them back.
};

} // namespace isoline::component::runtime
