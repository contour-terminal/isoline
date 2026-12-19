# SPDX-License-Identifier: Apache-2.0

# Test support for the code that reaches files through core::fs: fixtures that drive its tasks to completion
# on the calling thread, over the in-memory model or the native file system, and a descriptor that injects
# the faults no file system produces on demand. Linked by test binaries alone.
add_library(isoline_file_testing STATIC
    FailingDescriptor.cpp
    FailingDescriptor.hpp
    FileSystemFixtures.cpp
    FileSystemFixtures.hpp)
target_include_directories(isoline_file_testing PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(isoline_file_testing PUBLIC core::async core::fs core::platform)
isoline_apply_target_policy(isoline_file_testing)
