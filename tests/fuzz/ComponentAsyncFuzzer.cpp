// SPDX-License-Identifier: Apache-2.0
// isoline_component_async_fuzzer: runs one of the component model's asynchronous scenarios on every engine,
// under the seed each input gives the store's ticks (ComponentFuzzTargets.hpp's runAsync()). The engines'
// disagreement is a finding, and so is a store that keeps a live byte past its end; so is a crash, a
// sanitizer report, or growth past libFuzzer's -rss_limit_mb or -timeout, since each scenario's threads,
// rounds and copies are capped.
#include "ComponentFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_component_async_fuzzer",
    .run = &isoline::fuzz::component::runAsync,
};
