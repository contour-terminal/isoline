// SPDX-License-Identifier: Apache-2.0
// isoline_component_lift_fuzzer: lifts a fixed signature from the core values and memory each input gives,
// lowers it again and lifts it back (ComponentFuzzTargets.hpp's runLift()). A broken oracle is a finding; so
// is a crash, a sanitizer report, or growth past libFuzzer's -rss_limit_mb or -timeout, since the target
// holds what its caps allow.
#include "ComponentFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_component_lift_fuzzer",
    .run = &isoline::fuzz::component::runLift,
};
