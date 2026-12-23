// SPDX-License-Identifier: Apache-2.0
// isoline_wit_reader_fuzzer: reads each input as one WIT file, one package, and resolves it
// (WitFuzzTargets.hpp's runReader()). A refusal that names another file or a position past the input is a
// finding, and so is a world or interface its qualified name does not find; so is a crash, a sanitizer
// report, or growth past libFuzzer's -rss_limit_mb or -timeout, since the reader holds what WitLimits allows.
#include "ComponentFuzzTargets.hpp"
#include "WitFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_wit_reader_fuzzer",
    .run = &isoline::fuzz::wit::runReader,
};
