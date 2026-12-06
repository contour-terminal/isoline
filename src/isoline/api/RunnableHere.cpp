// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/RunnableHere.hpp>

#include <expected>

#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace isoline::api
{

bool layoutFitsPages(runtime::MemoryLayout const& layout, uint64_t pageSize) noexcept
{
    return pageSize != 0 && runtime::isWellFormed(layout) && layout.guardBytes != 0
           && layout.guardBytes % pageSize == 0 && layout.reservationBytes % pageSize == 0;
}

std::expected<void, PrecompiledRefused> checkIdentityRunnableHere(EngineIdentity const& identity,
                                                                  HostFacts const& host) noexcept
{
    auto const refused = [](PrecompiledRefusal reason) {
        return std::unexpected { PrecompiledRefused { .reason = reason } };
    };
    if (identity.engine != ExecutionEngine::Compiled)
        return refused(PrecompiledRefusal::NotCompiledEngine);
    if (identity.target.architecture != host.host.architecture || identity.target.abi != host.host.abi)
        return refused(PrecompiledRefusal::WrongTarget);
    if (!identity.features.checkPrerequisites().has_value()
        || !host.compiledFeatures.includes(identity.features))
        return refused(PrecompiledRefusal::UnsupportedFeatures);
    if (identity.guardLayout && !layoutFitsPages(*identity.guardLayout, host.pageSize))
        return refused(PrecompiledRefusal::UnalignedGuard);
    if (auto const missing = identity.target.features.without(host.host.features);
        missing != compiler::machine::CpuFeatures {})
        return std::unexpected { PrecompiledRefused { .reason = PrecompiledRefusal::MissingCpuFeatures,
                                                      .missing = missing } };
    return {};
}

} // namespace isoline::api
