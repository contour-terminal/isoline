#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The website's gate: everything a page shows is built and run, as a reader would, and then the site is built. CI runs
# this script too (.github/workflows/pages.yml), so what passes here passes there.
#
# Usage: scripts/site-gate.sh [--jobs <n>] [--build-dir <directory>] [--lint-clang <clang++>] [--pages-only]
#
#   --jobs <n>               compile with n jobs; default: CMAKE_BUILD_PARALLEL_LEVEL, else every processor (our
#                            runner sets 6 to stay inside its memory cap)
#   --build-dir <directory>  where its trees are kept between runs, and where the site goes (<directory>/site);
#                            default $ISOLINE_SITE_GATE_DIR, else ~/.cache/isoline-site-gate
#   --lint-clang <clang++>   the export lint's pinned Clang (scripts/fetch-tools.py --tool llvm-lint), with which
#                            ctest -L docs also holds the API reference's surface to the header set
#   --pages-only             only the pages and the site, no C++: for work on the text
#
# 1. The pages hold no code of their own (scripts/check-site-pages.py).
# 2. The toolchain: every package of scripts/site-requirements.txt pinned and hashed, installed into a venv.
# 3. "Get started": its build commands run as they stand, in a directory whose `isoline` is this checkout.
# 4. The example programs and the terminal transcripts: ctest -L docs-examples, in that same tree; then the docs
#    checks, ctest -L docs, with that venv's Python as ISOLINE_DOCS_PYTHON.
# 5. "Add Isoline to your project": its CMakeLists.txt and the first program, as a project of their own that fetches
#    this checkout.
# 6. The site, by MkDocs at the versions scripts/site-requirements.txt pins; a missing region, file or link fails.
#    Then the API reference, by the pinned Doxygen over the public surface (scripts/docs-doxygen.py), and the built
#    site's links, fragments and pages (scripts/check-site.py).
#
# Exit 0: all of it holds. Needs CMake, Ninja, a C++23 compiler (CC and CXX name another than the default) and Python 3
# with venv; the network for the first run. To read the site: python3 -m http.server -d <directory>/site

set -eu

buildDirectory="${ISOLINE_SITE_GATE_DIR:-$HOME/.cache/isoline-site-gate}"
jobs="${CMAKE_BUILD_PARALLEL_LEVEL:-$(getconf _NPROCESSORS_ONLN)}"
pagesOnly=no
lintClang=""
while [ $# -gt 0 ]; do
    case "$1" in
        --jobs) [ $# -ge 2 ] || { echo "site-gate: --jobs needs a number" >&2; exit 2; }
                jobs="$2"; shift 2 ;;
        --build-dir) [ $# -ge 2 ] || { echo "site-gate: --build-dir needs a directory" >&2; exit 2; }
                     buildDirectory="$2"; shift 2 ;;
        --lint-clang) [ $# -ge 2 ] || { echo "site-gate: --lint-clang needs a compiler" >&2; exit 2; }
                      lintClang="$2"; shift 2 ;;
        --pages-only) pagesOnly=yes; shift ;;
        -h|--help) sed -n '3,28p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "site-gate: unknown argument $1" >&2; exit 2 ;;
    esac
done

source="$(cd "$(dirname "$0")/.." && pwd -P)"
mkdir -p "$buildDirectory"
buildDirectory="$(cd "$buildDirectory" && pwd -P)"
examples="$source/examples/website"
export CMAKE_BUILD_PARALLEL_LEVEL="$jobs"

step() { echo "site-gate: $1"; }

step "the pages"
python3 -I "$source/scripts/check-site-pages.py" "$source"

step "the toolchain"
doxygen="$(python3 -I "$source/scripts/fetch-tools.py" --tool doxygen)"
pinned="$source/scripts/site-requirements.txt"
python3 -I "$source/scripts/check-requirements-hashed.py" "$pinned"
venv="$buildDirectory/venv"
if ! cmp -s "$pinned" "$venv/installed.txt"; then
    rm -rf "$venv"
    python3 -m venv "$venv"
    "$venv/bin/pip" install --quiet --disable-pip-version-check --require-hashes --no-deps -r "$pinned"
    cp "$pinned" "$venv/installed.txt"
fi

if [ "$pagesOnly" = no ]; then
    step "the commands of Get started"
    mkdir -p "$buildDirectory/start"
    ln -sfn "$source" "$buildDirectory/start/isoline"
    (cd "$buildDirectory/start" && sh "$examples/commands/build.sh")

    step "the example programs and the terminal transcripts"
    tree="$buildDirectory/start/isoline-build"
    cmake -S "$source" -B "$tree" -DISOLINE_TESTING=ON -DISOLINE_BUILD_EXAMPLES=ON -DISOLINE_FETCH_DEPS=ON \
          -DISOLINE_CORE_CPP=fetch \
          -DISOLINE_DOCS_PYTHON="$venv/bin/python" -DISOLINE_DOXYGEN="$doxygen" \
          -DISOLINE_MODULE_LINT_CLANG="$lintClang"
    cmake --build "$tree" --target docs_examples isoline
    ctest --test-dir "$tree" -L '^docs-examples$' --no-tests=error --output-on-failure
    step "the docs checks"
    ctest --test-dir "$tree" -L '^docs$' --no-tests=error --output-on-failure
    # The next run starts as a reader does, without the tests.
    cmake -S "$source" -B "$tree" -DISOLINE_TESTING=OFF > "$buildDirectory/reconfigure.log"

    step "a project of its own"
    project="$buildDirectory/project"
    mkdir -p "$project"
    cp "$examples/project/CMakeLists.txt" "$project/CMakeLists.txt"
    cp "$examples/first_call.cpp" "$project/main.cpp"
    cmake -S "$project" -B "$project/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
          -DFETCHCONTENT_SOURCE_DIR_ISOLINE="$source"
    cmake --build "$project/build" --target my_app
    "$project/build/my_app" | diff "$examples/first_call.expected.txt" -
fi

step "the site"
(cd "$source" && NO_MKDOCS_2_WARNING=1 "$venv/bin/mkdocs" build --strict --quiet --site-dir "$buildDirectory/site")
# The API reference reads headers a configured tree generates: the gate's own, or, for the pages alone, one
# configured for nothing else.
if [ "$pagesOnly" = yes ]; then
    tree="$buildDirectory/docs-tree"
    cmake -S "$source" -B "$tree" -DISOLINE_TESTING=OFF -DISOLINE_FETCH_DEPS=ON -DISOLINE_CORE_CPP=fetch \
          > "$buildDirectory/docs-tree.log"
fi
python3 -I "$source/scripts/docs-doxygen.py" --doxygen "$doxygen" --build-dir "$tree" --site "$buildDirectory/site"
python3 -I "$source/scripts/check-site.py" --allow "$source/scripts/site-unreachable.txt" "$buildDirectory/site"

step "passed; the site is in $buildDirectory/site"
