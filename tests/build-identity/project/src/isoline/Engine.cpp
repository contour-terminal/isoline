// SPDX-License-Identifier: Apache-2.0
// The fixture engine: each include below but the first two and <vector> is one the lint must report.
#include "Engine.hpp"

#include <vector>

#include <isoline/Listed.hpp>
#include <isoline/Unlisted.hpp>
#include <isoline/testing/Helper.hpp>
#include <isoline/text/Private.hpp>
#include <nonexistent_library/api.h>

#define ISOLINE_FIXTURE_HEADER(name) <isoline/name.hpp>
#include ISOLINE_FIXTURE_HEADER(Engine)

int engine()
{
    return 1;
}
