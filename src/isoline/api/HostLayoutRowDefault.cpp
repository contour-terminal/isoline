// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/EngineChoice.hpp>

namespace isoline::api
{

runtime::LayoutRow hostLayoutRow() noexcept
{
    return runtime::LayoutRow::WasmtimeParity;
}

} // namespace isoline::api
