// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/wasi/WasiServices.hpp>

namespace isoline::wasi
{

/// An ICallRecorder that keeps each (path, direction) a run reached once (`--wasi-call-log`, D11).
class CallLog final: public ICallRecorder
{
  public:
    /// Records @p function. Any thread.
    void reached(component::api::typed::BoundFunction const& function) noexcept override;

    /// What was reached, one `<path> import` or `<path> export` line each, sorted.
    [[nodiscard]] std::string lines() const;

    /// How many (path, direction) pairs were reached.
    [[nodiscard]] std::size_t size() const;

  private:
    mutable std::mutex _mutex;
    std::set<std::pair<std::string_view, component::api::typed::BindingDirection>> _reached;
};

} // namespace isoline::wasi
