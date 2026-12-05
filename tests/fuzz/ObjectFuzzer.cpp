// SPDX-License-Identifier: Apache-2.0
// isoline_object_fuzzer: the object loader's target. The first byte of an input picks a mode
// (ObjectFuzzTargets.hpp's ObjectModes): the rest verified as an object under a fixed key, before the MAC, or
// decoded as a payload and checked against a fixed module. A broken oracle is a finding; so is a crash, a
// sanitizer report, or growth past libFuzzer's -rss_limit_mb or -timeout. The mains are the component
// targets': a target there is a name and a function.
#include "ComponentFuzzTargets.hpp"
#include "ObjectFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_object_fuzzer",
    .run = &isoline::fuzz::objects::runObjectOnSharedFixture,
};
