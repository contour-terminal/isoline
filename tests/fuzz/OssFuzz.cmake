# SPDX-License-Identifier: Apache-2.0

# What scripts/oss-fuzz-build.sh builds (ISOLINE_OSS_FUZZ; docs/fuzzing.md, "OSS-Fuzz"): every fuzz target of the
# table that this build has, and what writes the generated seeds: isoline-fuzz-seeds and isoline-object-seeds, which
# scripts/oss-fuzz.py runs (its SEED_WRITERS), and the component text seeds, which the build writes.
add_custom_target(isoline_oss_fuzz)
foreach(target IN LISTS isolineFuzzBuilt)
    # A sanitizer's build has no guard-page target (isoline_fuzz_target()).
    if(TARGET ${target})
        add_dependencies(isoline_oss_fuzz ${target})
    endif()
endforeach()
add_dependencies(isoline_oss_fuzz isoline-fuzz-seeds isoline-object-seeds isoline_component_text_seeds)
