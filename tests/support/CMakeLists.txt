# SPDX-License-Identifier: Apache-2.0

# docs_env_printer: where the tool would keep its key and cache in the environment it runs in, by the tool's own rows.
# The documentation's transcripts run it as they run the tool and require both inside their scratch directory
# (examples/website/check-transcript.py), so it is built with the docs examples.
add_executable(docs_env_printer EnvPrinter.cpp)
target_link_libraries(docs_env_printer PRIVATE isoline::cli core::base)
isoline_apply_target_policy(docs_env_printer)
add_dependencies(docs_examples docs_env_printer)
# The generators of the documentation's generated blocks (scripts/generated-blocks.txt), which
# generated-blocks-current runs: the docs examples' build builds them too.
add_dependencies(docs_examples isoline_cli_reference)
