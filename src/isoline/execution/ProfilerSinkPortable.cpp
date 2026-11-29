// SPDX-License-Identifier: Apache-2.0
// The host profiler system of every host but Linux: perf's files are Linux's, so profiler output is refused
// here (execution/CMakeLists.txt selects this row).
#include <expected>
#include <memory>

#include <isoline/execution/ProfilerFiles.hpp>

namespace isoline::execution
{

std::expected<std::unique_ptr<IProfilerSystem>, ProfilerError> hostProfilerSystem()
{
    return std::unexpected { ProfilerError::Unsupported };
}

} // namespace isoline::execution
