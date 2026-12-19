// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/FaultHandlerProvider.hpp>

#include <mutex>

namespace isoline::cli
{

FaultHandlerProvider::FaultHandlerProvider(execution::FaultHandlerConfig config,
                                           platform::IFaultInterception& interception):
    _config { config }, _interception { interception }
{
}

api::FaultHandlerResult FaultHandlerProvider::handler()
{
    auto const guard = std::scoped_lock { _lock };
    if (!_installed)
        _installed = execution::FaultHandler::install(_config, _interception);
    return *_installed;
}

} // namespace isoline::cli
