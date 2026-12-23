// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols::testing
{

/// A call stack that is a list of places, the newest first. Its frames have no guest to read.
class FakeStack final: public IStack
{
  public:
    /// @param places Where each frame stands; nothing for a host function's.
    explicit FakeStack(std::vector<std::optional<debug::CodeLocation>> places): _places { std::move(places) }
    {
    }

    [[nodiscard]] uint32_t count() const override { return static_cast<uint32_t>(_places.size()); }
    [[nodiscard]] std::optional<debug::CodeLocation> locationOf(uint32_t frame) const override
    {
        return frame < _places.size() ? _places[frame] : std::nullopt;
    }
    [[nodiscard]] IGuest& guest(uint32_t /*frame*/) override
    {
        throw std::logic_error { "a stack is made without reading the guest" };
    }

  private:
    std::vector<std::optional<debug::CodeLocation>> _places;
};

} // namespace isoline::symbols::testing
