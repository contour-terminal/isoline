// SPDX-License-Identifier: Apache-2.0
// isoline_object_fuzzer: the object loader's target. The first byte of an input picks a mode
// (ObjectFuzzTargets.hpp's ObjectModes): 0 the rest verified as an object under a fixed key, before the MAC;
// 1 the rest as an envelope, spliced to the engine's identity, re-sealed and loaded; 2 the rest decoded as a
// payload and checked against a fixed module. A broken oracle is a finding; so is a crash, a sanitizer
// report, or growth past libFuzzer's -rss_limit_mb or -timeout. The mains are the component targets': a
// target there is a name and a function, and the component mains declare `thisTarget` in the component
// namespace, which is why this object target defines it there.
#include "ComponentFuzzTargets.hpp"
#include "ObjectFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_object_fuzzer",
    .run = &isoline::fuzz::objects::runObjectOnSharedFixture,
};
