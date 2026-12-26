# SPDX-License-Identifier: Apache-2.0
#
# The core-cpp release Isoline builds against: the one place that names it. An installed core-cpp must be this
# version or a later patch of it; without one, cmake/IsolineCoreCpp.cmake fetches this release's archive.
#
# To move to another release, change both lines. The digest is the archive's in the release's SHA256SUMS.

set(ISOLINE_CORE_CPP_VERSION 0.28.0)
set(ISOLINE_CORE_CPP_SHA256 562010c3ce40f989b48e5548c1c09fc5d161d598501fc479784e46206a2dbeaa)
