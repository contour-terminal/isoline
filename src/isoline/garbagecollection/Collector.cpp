// SPDX-License-Identifier: Apache-2.0
#include <isoline/garbagecollection/Collector.hpp>

namespace isoline::garbagecollection
{

// Out of line, so that each interface's vtable has one home.

IExceptionSpace::~IExceptionSpace() = default;

ICollectionPoll::~ICollectionPoll() = default;

ICollector::~ICollector() = default;

} // namespace isoline::garbagecollection
