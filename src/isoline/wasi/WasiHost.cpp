// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/WasiHost.hpp>

#include <utility>

namespace isoline::wasi
{

WasiHost::WasiHost(WasiServices services, WasiLimits limits):
    _services { services },
    _limits { limits },
    _types { std::make_shared<generated::ResourceTypes const>(generated::ResourceTypes::create()) }
{
}

std::expected<void, component::api::LinkerError> WasiHost::define(component::api::Linker& linker) const
{
    static_cast<void>(linker);
    return {};
}

} // namespace isoline::wasi
